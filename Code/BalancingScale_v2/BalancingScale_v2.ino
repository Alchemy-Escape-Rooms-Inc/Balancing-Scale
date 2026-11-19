// =====================================================================
//  BalancingScale v2.0.1  -  A68 "real tipping balance"
//  Board: classic ESP32 (ESP32-D0WD-V3, CP210x).  FQBN esp32:esp32:esp32
//
//  WHAT IT DOES (plain words)
//  The beam really tips. Players put a spice pouch in one pan and coins in
//  the other. An angle sensor at the pivot (AS5600) tells us when the beam
//  hangs level; two load-cell bars under the post (one HX711) weigh both
//  pans together. When the beam is level and steady for 2 s, each pan holds
//  half the total, so spice grams = total / 2. That number tells us which
//  spice was balanced. Every message M3 and WatchTower use is unchanged
//  from v1.5.1 (SOLVED on /status, per-spice topics, SuccessCount...).
//
//  PINS (proven on the board by A68_PinFinder, 2026-11-16 20:39)
//    HX711  DT = GPIO13, SCK = GPIO12   (both bars in parallel)
//    AS5600 SDA = GPIO21, SCL = GPIO22  (addr 0x36, magnet OK)
//    Needle servo = GPIO14
//
//  ALCHEMY PROTOCOL (Alchemy-Grimoire mqtt-protocol.md)
//    /command: PING->PONG, STATUS, RESET, PUZZLE_RESET, SOLVE (+ scale cmds)
//    /status : ONLINE retained, LWT OFFLINE retained, SOLVED not retained,
//              HEARTBEAT every 5 min, STATUS line with IP
//    /log    : boot line with IP and reset reason
//    OTA     : hostname BalancingScale, port 3232, password = Wi-Fi pw
//    Watchdog 30 s; non-blocking reconnect every 5 s; reboot after 2 min
//    offline; no retained commands; solve needs a fresh event.
//
//  SCALE COMMANDS (on /command, never retained)
//    TARE                 zero with both pans empty
//    CAL:<grams>          equal known weights in both pans (total <grams),
//                         beam level -> sets counts per gram
//    LEVEL_ZERO           beam held level by hand/spirit level -> store angle
//    LEARN:<Spice>        that spice + its correct coins in the pans, level ->
//                         store its real weight as the target
//    TARGETS              list the five targets
//    SCALE_DEBUG:<sec>    angle + grams on /message/debug every 200 ms
//    SERVO_TEST:<deg>, SERVO_US:<us>   needle tuning (as v1)
//  All calibration is kept in flash (Preferences), so a power cut keeps it.
// =====================================================================

#include <WiFi.h>
#include <PubSubClient.h>
#include <ESP32Servo.h>
#include <ArduinoOTA.h>
#include <Wire.h>
#include <Preferences.h>
#include <esp_task_wdt.h>

#define VERSION   "2.0.4"
#define PROP_NAME "BalancingScale"

#define MQTT_TOPIC          "MermaidsTale/BalancingScale"
#define MQTT_TOPIC_COMMAND  "MermaidsTale/BalancingScale/command"
#define MQTT_TOPIC_STATUS   "MermaidsTale/BalancingScale/status"
#define MQTT_TOPIC_LOG      "MermaidsTale/BalancingScale/log"
#define MQTT_TOPIC_MESSAGE  "MermaidsTale/BalancingScale/message"
#define MQTT_TOPIC_SYSTEM   "MermaidsTale/BalancingScale/system"

// ---------------- pins ----------------
#define HX_DT      13
#define HX_SCK     12
#define I2C_SDA    21
#define I2C_SCL    22
#define SERVO_PIN  14
#define AS5600_ADDR 0x36

// ---------------- network ----------------
const char* WIFI_SSID    = "AlchemyGuest";
const char* WIFI_PASS    = "VoodooVacation5601";
const char* OTA_PASSWORD = WIFI_PASS;          // protocol: OTA pw = Wi-Fi pw
#define OTA_HOSTNAME PROP_NAME
#define OTA_PORT     3232
const char* MQTT_SERVER = "10.1.10.115";
const int   MQTT_PORT   = 1883;

const unsigned long WIFI_JOIN_TIMEOUT_MS   = 20000;
const unsigned long RECONNECT_EVERY_MS     = 5000;
const unsigned long OFFLINE_REBOOT_MS      = 120000;   // 2 min offline -> reboot
const uint32_t      LOOP_WDT_TIMEOUT_MS    = 30000;
const unsigned long HEARTBEAT_MS           = 300000UL;

// ---------------- puzzle tuning ----------------
#define NUM_SPICES 5
// Index order is v1's (M3 depends on it): Yeast, SugarCane, Vanilla, Molasses, Cloves
const char* SPICE_NAMES[NUM_SPICES] = { "Yeast", "SugarCane", "Vanilla", "Molasses", "Cloves" };
// Default target grams of ONE spice pouch (= its coin set). 60 g per point
// (15 g per quarter) from the A68 proposal. Replace with LEARN:<Spice> once
// the real pouches are weighed on the scale. Stored in flash.
const float DEFAULT_TARGET_G[NUM_SPICES] = { 150, 135, 105, 165, 90 };

const float MATCH_TOL_G     = 6.0;    // |spice grams - target| allowed
const float LEVEL_TOL_DEG   = 1.0;    // |tilt| that counts as level
const float STEADY_SPREAD_G = 6.0;    // weight spread allowed in the window
const float EMPTY_BELOW_G   = 40.0;   // total under this = pans empty
const unsigned long STEADY_MS  = 2000;   // must be level + steady this long
const unsigned long SAMPLE_MS  = 100;    // sensor read period
const unsigned long FAULT_MS   = 5000;   // sensor missing this long = fault

// ---------------- needle (same as v1.5.1) ----------------
Servo mServo;
int SERVO_MID_US = 1566;
#define SERVO_YAY_DEG 155
#define SERVO_NAY_DEG 30
int servoState = 0;    // 0 mid, 1 yay, -1 nay

// ---------------- state ----------------
WiFiClient   espClient;
PubSubClient mqttClient(espClient);
Preferences  prefs;

float targetG[NUM_SPICES];
bool  success[NUM_SPICES] = { false, false, false, false, false };
bool  puzzleSolved = false;

// calibration (flash)
long  tareCounts   = 0;
float countsPerG   = 0;      // 0 = not calibrated
int   levelRaw     = -1;     // -1 = level not set

// live readings
long  lastCounts    = 0;
bool  hxOk          = false;
unsigned long hxLastOkMs = 0;
int   angleRaw      = -1;
uint8_t magnetStatus = 0;    // AS5600 STATUS reg
uint8_t magnetAgc = 0;       // AS5600 AGC reg 0x1A: 0-128 at 3.3 V; near 128 = magnet too far, aim ~64
bool  asOk          = false;
unsigned long asLastOkMs = 0;
float tiltDeg       = 0;
float totalG        = 0;

// steady window
unsigned long steadySince = 0;
float winMinG = 0, winMaxG = 0;

// fresh-transition gate: after boot / PUZZLE_RESET a match only counts after
// the scale has been seen empty or unsettled once (incident I2 lesson)
bool armed = false;
int  lastAccepted = -1;        // spice index accepted in this level spell (-2 = logged no-match)
bool faultLogged = false;

unsigned long lastSampleMs = 0, lastHbMs = 0, lastReconnectMs = 0;
unsigned long offlineSince = 0, wifiLostAt = 0;
unsigned long zeroTrackSince = 0;
unsigned long debugUntil = 0, lastDebugMs = 0;
unsigned long lastWeightPubMs = 0;

// ---------------- helpers ----------------
void mqttLogf(const char* fmt, ...) {
  char buf[256];
  va_list a; va_start(a, fmt); vsnprintf(buf, sizeof(buf), fmt, a); va_end(a);
  Serial.println(buf);
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_LOG, buf);
}
void pubSub(const char* base, const char* sub, const char* payload, bool retain = false) {
  char t[128]; snprintf(t, sizeof(t), "%s/%s", base, sub);
  if (mqttClient.connected()) mqttClient.publish(t, payload, retain);
}

const char* resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_SW:       return "SOFTWARE";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_EXT:      return "EXTERNAL";
    default:               return "UNKNOWN";
  }
}

void setupLoopWatchdog() {
  esp_task_wdt_config_t cfg = { .timeout_ms = LOOP_WDT_TIMEOUT_MS, .idle_core_mask = 0, .trigger_panic = true };
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
  esp_task_wdt_add(NULL);
}

// ---------------- needle ----------------
void servoMid() {
  pubSub(MQTT_TOPIC_SYSTEM, "servo", "center");
  mServo.write(110);            // v1.4.5 slack fix: approach from the yay side
  delay(300);
  mServo.writeMicroseconds(SERVO_MID_US);
  servoState = 0;
}
void updateServo(bool yay) {
  int target = yay ? 1 : -1;
  if (target == servoState) return;
  pubSub(MQTT_TOPIC_MESSAGE, "servo", yay ? "yay" : "nay");
  mServo.write(yay ? SERVO_YAY_DEG : SERVO_NAY_DEG);
  servoState = target;
  pubSub(MQTT_TOPIC_MESSAGE, "ServoState", yay ? "true" : "false");
}
void needleMidIfNot() { if (servoState != 0) servoMid(); }

// ---------------- HX711 (bit-banged, proven by pin finder) ----------------
bool hxReady() { return digitalRead(HX_DT) == LOW; }
long hxReadRaw() {
  long v = 0;
  noInterrupts();
  for (int i = 0; i < 24; i++) {
    digitalWrite(HX_SCK, HIGH); delayMicroseconds(1);
    v = (v << 1) | digitalRead(HX_DT);
    digitalWrite(HX_SCK, LOW);  delayMicroseconds(1);
  }
  digitalWrite(HX_SCK, HIGH); delayMicroseconds(1);   // 25th pulse: channel A, gain 128
  digitalWrite(HX_SCK, LOW);
  interrupts();
  if (v & 0x800000) v |= 0xFF000000;
  return v;
}
// average n fresh readings (blocking); false on timeout.
// Timeout scales with n: a stock HX711 board (RATE pin to GND) gives 10 readings/s,
// so CAL's 20 readings need ~2 s. v2.0.0-2.0.2 used a flat 1.5 s and would refuse CAL.
// Spike guard: readings pinned at the 24-bit rails (a clock glitch or a dropped bit)
// are discarded, then the highest and lowest 20% are trimmed before averaging, so one
// corrupted read cannot shift a tare or a calibration.
bool hxAverage(int n, long &out) {
  const int MAXN = 32;
  if (n > MAXN) n = MAXN;
  long buf[MAXN]; int got = 0;
  unsigned long t0 = millis();
  unsigned long limitMs = 300UL + 150UL * (unsigned long)n;
  while (got < n && millis() - t0 < limitMs) {
    esp_task_wdt_reset();
    if (hxReady()) {
      long v = hxReadRaw();
      if (v != 0x7FFFFF && v != -0x800000) buf[got++] = v;   // -1 / 0 can be genuine near-zero reads
    }
    else delay(2);
  }
  if (got < n) return false;
  for (int i = 1; i < got; i++) {          // insertion sort, n <= 32
    long k = buf[i]; int j = i - 1;
    while (j >= 0 && buf[j] > k) { buf[j + 1] = buf[j]; j--; }
    buf[j + 1] = k;
  }
  int trim = got / 5;
  long long sum = 0;
  for (int i = trim; i < got - trim; i++) sum += buf[i];
  out = (long)(sum / (got - 2 * trim));
  return true;
}

// ---------------- AS5600 ----------------
bool asRead() {
  Wire.beginTransmission(AS5600_ADDR); Wire.write(0x0B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)AS5600_ADDR, (uint8_t)1) != 1) return false;
  magnetStatus = Wire.read();
  Wire.beginTransmission(AS5600_ADDR); Wire.write(0x0C);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)AS5600_ADDR, (uint8_t)2) != 2) return false;
  int hi = Wire.read(), lo = Wire.read();
  angleRaw = ((hi & 0x0F) << 8) | lo;
  // AGC (0x1A): how hard the chip is amplifying the field. Diagnostic only, never a fault.
  Wire.beginTransmission(AS5600_ADDR); Wire.write(0x1A);
  if (Wire.endTransmission(false) == 0 && Wire.requestFrom((uint8_t)AS5600_ADDR, (uint8_t)1) == 1)
    magnetAgc = Wire.read();
  return true;
}
const char* magnetName() {
  if (!asOk) return "NO_SENSOR";
  if (magnetStatus & 0x08) return "STRONG";
  if (magnetStatus & 0x10) return "WEAK";
  if (magnetStatus & 0x20) return "OK";
  return "NONE";
}
// MD (0x20) = magnet detected: the angle is valid. ML (0x10, weak) is only a warning
// (shown as Magnet=WEAK in STATUS); MH (0x08, too strong / saturated) is a fault.
// v2.0.0 faulted on MD+ML, which the live scale reports at rest (11-16 21:03).
bool magnetGood() { return asOk && (magnetStatus & 0x20) && !(magnetStatus & 0x08); }
float wrapTilt(int raw, int zero) {
  int d = raw - zero;
  if (d > 2048) d -= 4096;
  if (d < -2048) d += 4096;
  return d * 360.0f / 4096.0f;
}

// ---------------- flash storage ----------------
void loadPrefs() {
  prefs.begin("scale", true);
  tareCounts = prefs.getLong("tare", 0);
  countsPerG = prefs.getFloat("cpg", 0);
  levelRaw   = prefs.getInt("level", -1);
  for (int i = 0; i < NUM_SPICES; i++) {
    char k[8]; snprintf(k, sizeof(k), "t%d", i);
    targetG[i] = prefs.getFloat(k, DEFAULT_TARGET_G[i]);
  }
  prefs.end();
}
void saveTare()  { prefs.begin("scale", false); prefs.putLong("tare", tareCounts); prefs.end(); }
void saveCal()   { prefs.begin("scale", false); prefs.putFloat("cpg", countsPerG); prefs.end(); }
void saveLevel() { prefs.begin("scale", false); prefs.putInt("level", levelRaw); prefs.end(); }
void saveTarget(int i) {
  prefs.begin("scale", false);
  char k[8]; snprintf(k, sizeof(k), "t%d", i);
  prefs.putFloat(k, targetG[i]); prefs.end();
}

bool calibrated() { return countsPerG != 0 && levelRaw >= 0; }
int  matchedCount() { int c = 0; for (int i = 0; i < NUM_SPICES; i++) if (success[i]) c++; return c; }
bool isLevelSteady() {
  return steadySince != 0 && millis() - steadySince >= STEADY_MS && (winMaxG - winMinG) <= STEADY_SPREAD_G;
}

// tare only when the reading is steady (proposal rule)
bool doTare(const char* why) {
  long a, b;
  // TARE command = the operator says the pans are empty. It averages 2 x 20 reads and
  // does NOT apply the gram steadiness test: that test divides by countsPerG, and a bad
  // stored CAL (11-18 10:46, 15.1 counts/g vs ~3 real) made it refuse every TARE
  // (11-18 20:23). Automatic tares keep the test so a moving pan is never zeroed.
  bool forced = strcmp(why, "TARE command") == 0;
  int n = forced ? 20 : 10;
  if (!hxAverage(n, a)) { mqttLogf("tare skipped (%s): HX711 not answering", why); return false; }
  delay(300);
  if (!hxAverage(n, b)) { mqttLogf("tare skipped (%s): HX711 not answering", why); return false; }
  if (!forced && countsPerG != 0 && fabs((float)(a - b) / countsPerG) > STEADY_SPREAD_G) {
    mqttLogf("tare skipped (%s): scale not empty/steady", why); return false;
  }
  if (forced) mqttLogf("tare spread between the two averages: %ld counts", labs(a - b));
  // automatic tares (boot, PUZZLE_RESET) must not zero out a pouch left in a pan:
  // only a small drift from the stored zero is accepted; TARE command forces it
  if (!forced && countsPerG != 0 && tareCounts != 0 &&
      fabs((float)((a + b) / 2 - tareCounts) / countsPerG) > 30.0f) {
    mqttLogf("tare skipped (%s): %.0f g on the pans - empty them, or send TARE",
             why, (float)((a + b) / 2 - tareCounts) / countsPerG);
    return false;
  }
  tareCounts = (a + b) / 2;
  saveTare();
  mqttLogf("tare done (%s): %ld counts", why, tareCounts);
  return true;
}

// ---------------- game messages (identical to v1.5.1) ----------------
void publishSolved() {
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, "SOLVED");   // NOT retained
  mqttLogf("PUZZLE SOLVED");
}
void printSuccessToMQTT(int i) {
  char t[96]; snprintf(t, sizeof(t), "%s/%s", MQTT_TOPIC, SPICE_NAMES[i]);
  if (mqttClient.connected()) mqttClient.publish(t, "true");
}
void acceptSpice(int i) {
  updateServo(true);
  if (!success[i]) {
    success[i] = true;
    printSuccessToMQTT(i);
    pubSub(MQTT_TOPIC_MESSAGE, "Spice", SPICE_NAMES[i]);
    char c[4]; snprintf(c, sizeof(c), "%d", matchedCount());
    pubSub(MQTT_TOPIC_MESSAGE, "SuccessCount", c);
    mqttLogf("matched %s (%.0f g per pan)", SPICE_NAMES[i], totalG / 2);
  }
  if (matchedCount() >= NUM_SPICES && !puzzleSolved) {
    puzzleSolved = true;
    publishSolved();
  }
}

void publishDiagnostics() {
  char d[384];
  snprintf(d, sizeof(d),
    "%s v%s | State=%s | Tilt=%.1f | W=%.0f | Magnet=%s(st=0x%02X agc=%u) | HX711=%s | Cal=%s | Level=%s | Matched=%d/5 | IP:%s | OTA:%d | RSSI=%d | UP%lus",
    PROP_NAME, VERSION, puzzleSolved ? "SOLVED" : "ONLINE",
    tiltDeg, totalG, magnetName(), magnetStatus, magnetAgc, hxOk ? "OK" : "NOT_READY",
    countsPerG != 0 ? "OK" : "NONE", levelRaw >= 0 ? "OK" : "NONE",
    matchedCount(), WiFi.localIP().toString().c_str(), OTA_PORT, WiFi.RSSI(), millis() / 1000UL);
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, d);
}

void republishAll() {
  mqttClient.publish(MQTT_TOPIC_STATUS, "ONLINE", true);
  if (puzzleSolved) mqttClient.publish(MQTT_TOPIC_STATUS, "SOLVED");
  publishDiagnostics();
}

void puzzleReset() {
  puzzleSolved = false;
  for (int i = 0; i < NUM_SPICES; i++) success[i] = false;
  armed = false; lastAccepted = -1;
  servoMid();
  doTare("PUZZLE_RESET");
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, "ONLINE", true);
  mqttLogf("PUZZLE_RESET complete");
}

int spiceIndexByName(const char* n) {
  for (int i = 0; i < NUM_SPICES; i++) if (strcasecmp(n, SPICE_NAMES[i]) == 0) return i;
  return -1;
}

// ---------------- commands ----------------
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  if (strcmp(topic, MQTT_TOPIC_COMMAND) != 0) return;
  char m[128];
  if (length >= sizeof(m)) length = sizeof(m) - 1;
  memcpy(m, payload, length); m[length] = '\0';
  char* msg = m;
  while (*msg == ' ' || *msg == '\r' || *msg == '\n' || *msg == '\t') msg++;
  for (int e = (int)strlen(msg) - 1; e >= 0 && (msg[e] == ' ' || msg[e] == '\r' || msg[e] == '\n' || msg[e] == '\t'); e--) msg[e] = '\0';
  if (!*msg || !strcmp(msg, "PONG") || !strcmp(msg, "OK")) return;   // our own replies

  if (!strcmp(msg, "PING"))   { mqttClient.publish(MQTT_TOPIC_COMMAND, "PONG"); return; }
  if (!strcmp(msg, "STATUS")) { publishDiagnostics(); return; }
  if (!strcmp(msg, "RESET")) {
    mqttLogf("RESET: rebooting");
    servoMid();
    mqttClient.publish(MQTT_TOPIC_COMMAND, "OK");
    mqttClient.loop(); delay(250); ESP.restart(); return;
  }
  if (!strcmp(msg, "PUZZLE_RESET")) { puzzleReset(); mqttClient.publish(MQTT_TOPIC_COMMAND, "OK"); return; }
  if (!strcmp(msg, "SOLVE")) {          // GM bypass: works even with a sensor fault
    puzzleSolved = true;
    updateServo(true);
    publishSolved();
    return;
  }
  if (!strcmp(msg, "TARE")) { doTare("TARE command"); return; }
  if (!strncmp(msg, "CAL:", 4)) {
    float g = atof(msg + 4);
    long c;
    if (g <= 0) { mqttLogf("CAL refused: give grams, e.g. CAL:400"); return; }
    if (levelRaw >= 0 && fabs(tiltDeg) > LEVEL_TOL_DEG) {
      mqttLogf("CAL refused: beam not level (tilt %.1f deg) - a tipped pan rests on its stop", tiltDeg); return;
    }
    if (!hxAverage(20, c)) { mqttLogf("CAL refused: HX711 not answering"); return; }
    if (labs(c - tareCounts) < 100) { mqttLogf("CAL refused: no weight seen (TARE with the pans empty first)"); return; }
    countsPerG = (float)(c - tareCounts) / g;
    saveCal();
    mqttLogf("CAL done: %.1f g -> %.3f counts per gram", g, countsPerG);
    // A 5 kg bar at gain 128 should give very roughly 100-200 counts/g. Far below that
    // means weight is going around the cells (a bar that cannot bend). 11-18 20:25: ~3.
    if (fabs(countsPerG) < 20.0f)
      mqttLogf("CAL WARNING: only %.1f counts per gram - check the load cell mounting (bar must be free to bend)", countsPerG);
    return;
  }
  if (!strcmp(msg, "LEVEL_ZERO")) {
    asOk = asRead();
    if (!magnetGood()) { mqttLogf("LEVEL_ZERO refused: magnet %s", magnetName()); return; }
    levelRaw = angleRaw; saveLevel();
    mqttLogf("LEVEL_ZERO stored: raw %d", levelRaw);
    return;
  }
  if (!strncmp(msg, "LEARN:", 6)) {
    int i = spiceIndexByName(msg + 6);
    if (i < 0) { mqttLogf("LEARN refused: unknown spice '%s'", msg + 6); return; }
    if (!calibrated() || !isLevelSteady()) { mqttLogf("LEARN refused: scale must be calibrated, level and steady"); return; }
    targetG[i] = totalG / 2; saveTarget(i);
    mqttLogf("LEARN %s = %.1f g per pan", SPICE_NAMES[i], targetG[i]);
    return;
  }
  if (!strcmp(msg, "TARGETS")) {
    mqttLogf("targets g per pan: Yeast %.0f, SugarCane %.0f, Vanilla %.0f, Molasses %.0f, Cloves %.0f (tol %.0f)",
             targetG[0], targetG[1], targetG[2], targetG[3], targetG[4], MATCH_TOL_G);
    return;
  }
  if (!strncmp(msg, "SCALE_DEBUG:", 12)) {
    long s = constrain(atol(msg + 12), 0L, 600L);
    debugUntil = s ? millis() + (unsigned long)s * 1000UL : 0;
    mqttLogf("SCALE_DEBUG %lds", s);
    return;
  }
  if (!strncmp(msg, "SERVO_TEST:", 11)) {
    int a = constrain(atoi(msg + 11), 0, 180);
    mServo.write(a); mqttLogf("SERVO_TEST angle=%d", a); return;
  }
  if (!strncmp(msg, "SERVO_US:", 9)) {
    SERVO_MID_US = constrain(atoi(msg + 9), 500, 2400);
    servoMid(); mqttLogf("SERVO_US center=%dus", SERVO_MID_US); return;
  }
  if (!strcmp(msg, "HALTCOIN") || !strcmp(msg, "HALTSPICE") || !strcmp(msg, "REBOOTCOIN") ||
      !strcmp(msg, "REBOOTSPICE") || !strncmp(msg, "RFIDDIAG", 8)) {
    mqttLogf("Unknown command (removed in v2.0.0): %s", msg); return;
  }
  mqttLogf("Unknown command: %s", msg);
}

// ---------------- network ----------------
void setupWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - t0 > WIFI_JOIN_TIMEOUT_MS) { Serial.println("Wi-Fi join timed out - rebooting"); delay(250); ESP.restart(); }
    delay(100);
  }
  Serial.printf("Wi-Fi OK IP %s RSSI %d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

void setupOTA() {
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.setPort(OTA_PORT);
  ArduinoOTA.onStart([]() {
    servoMid();                                   // only actuator: park it
    mqttLogf("OTA update starting - scale holds, back in ~30 s");
    mqttClient.loop();
  });
  ArduinoOTA.onProgress([](unsigned int, unsigned int) { esp_task_wdt_reset(); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("OTA error %u\n", (unsigned)e); });
  ArduinoOTA.begin();
  Serial.printf("OTA ready: %s @ %s:%d\n", OTA_HOSTNAME, WiFi.localIP().toString().c_str(), OTA_PORT);
}

bool tryConnectMQTT() {
  String id = String(PROP_NAME) + "_" + String(random(0xffff), HEX);
  if (!mqttClient.connect(id.c_str(), MQTT_TOPIC_STATUS, 1, true, "OFFLINE")) return false;
  mqttClient.subscribe(MQTT_TOPIC_COMMAND);
  republishAll();
  mqttLogf("%s v%s online IP:%s OTA:%d RSSI:%d UP:%lus RESET:%s", PROP_NAME, VERSION,
           WiFi.localIP().toString().c_str(), OTA_PORT, WiFi.RSSI(), millis() / 1000UL, resetReasonName());
  return true;
}

void serviceNetwork() {
  unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiLostAt) wifiLostAt = now;
    if (now - wifiLostAt > WIFI_JOIN_TIMEOUT_MS) { servoMid(); delay(200); ESP.restart(); }
  } else wifiLostAt = 0;

  if (mqttClient.connected()) { offlineSince = 0; mqttClient.loop(); return; }
  if (!offlineSince) offlineSince = now;
  if (now - offlineSince > OFFLINE_REBOOT_MS) { Serial.println("offline 2 min - rebooting"); servoMid(); delay(200); ESP.restart(); }
  if (WiFi.status() == WL_CONNECTED && now - lastReconnectMs >= RECONNECT_EVERY_MS) {
    lastReconnectMs = now;
    tryConnectMQTT();
  }
}

void heartBeat() {
  if (millis() - lastHbMs < HEARTBEAT_MS) return;
  lastHbMs = millis();
  if (!mqttClient.connected()) return;
  char hb[64];
  snprintf(hb, sizeof(hb), "HEARTBEAT:%s:UP%lus:RSSI%d", puzzleSolved ? "SOLVED" : "ONLINE", millis() / 1000UL, WiFi.RSSI());
  mqttClient.publish(MQTT_TOPIC_STATUS, hb);
  if (puzzleSolved) mqttClient.publish(MQTT_TOPIC_STATUS, "SOLVED");
}

// ---------------- the scale ----------------
void sampleSensors() {
  unsigned long now = millis();
  if (hxReady()) {
    lastCounts = hxReadRaw();
    hxOk = true; hxLastOkMs = now;
  } else if (now - hxLastOkMs > 500) hxOk = false;

  if (asRead()) { asOk = true; asLastOkMs = now; }
  else if (now - asLastOkMs > 500) asOk = false;

  totalG  = countsPerG != 0 ? (float)(lastCounts - tareCounts) / countsPerG : 0;
  tiltDeg = (levelRaw >= 0 && angleRaw >= 0) ? wrapTilt(angleRaw, levelRaw) : 0;

  bool levelNow = magnetGood() && levelRaw >= 0 && fabs(tiltDeg) <= LEVEL_TOL_DEG;
  if (levelNow) {
    if (!steadySince) { steadySince = now; winMinG = winMaxG = totalG; }
    if (totalG < winMinG) winMinG = totalG;
    if (totalG > winMaxG) winMaxG = totalG;
    if (winMaxG - winMinG > STEADY_SPREAD_G) { steadySince = now; winMinG = winMaxG = totalG; }  // restart window
  } else steadySince = 0;
}

void zeroTracking() {
  // slow drift (temperature, wood): nudge tare by up to 1 g while empty and still
  if (countsPerG == 0 || fabs(totalG) > 10 || !hxOk) { zeroTrackSince = 0; return; }
  if (!zeroTrackSince) { zeroTrackSince = millis(); return; }
  if (millis() - zeroTrackSince > 10000) {
    float nudge = constrain(totalG, -1.0f, 1.0f);
    tareCounts += (long)(nudge * countsPerG);
    zeroTrackSince = millis();
  }
}

void evaluate() {
  unsigned long now = millis();
  bool hxFault = !hxOk && now - hxLastOkMs > FAULT_MS;
  bool asFault = !magnetGood() && now - asLastOkMs > FAULT_MS;
  bool magFault = asOk && !magnetGood();
  bool faulty = hxFault || asFault || magFault;
  if (faulty || !calibrated()) {
    if (faulty && !faultLogged) {
      mqttLogf("SENSOR FAULT: HX711=%s Magnet=%s - needle held at mid, GM SOLVE still works",
               hxOk ? "OK" : "NOT_READY", magnetName());
      faultLogged = true;
    }
    armed = false;
    needleMidIfNot();
    return;
  }
  if (faultLogged) { mqttLogf("sensors back: HX711 OK, magnet OK"); faultLogged = false; }

  if (totalG < EMPTY_BELOW_G) {            // pans empty
    armed = true; lastAccepted = -1;
    needleMidIfNot();
    return;
  }
  if (!isLevelSteady()) {                  // loaded but tipped or still swinging
    armed = true; lastAccepted = -1;
    if (steadySince == 0) updateServo(false);   // clearly tipped = nay; a settling swing waits
    return;
  }
  // level and steady: which spice?
  float s = totalG / 2;
  int best = -1; float bestErr = 1e9;
  for (int i = 0; i < NUM_SPICES; i++) {
    float e = fabs(s - targetG[i]);
    if (e < bestErr) { bestErr = e; best = i; }
  }
  if (best >= 0 && bestErr <= MATCH_TOL_G) {
    if (!armed) { needleMidIfNot(); return; }   // stale balance from before a reset: needs a fresh one
    if (lastAccepted != best) { lastAccepted = best; acceptSpice(best); }
  } else {
    if (lastAccepted != -2) { mqttLogf("level but %.0f g per pan matches no spice", s); lastAccepted = -2; }
    updateServo(false);
  }
}

void publishWeights() {
  // keep v1's dashboard topics alive: grams per pan when level, else empty
  // v2.0.2: only when the value changes (checked at most once a second), plus a 30 s refresh
  static char lastV[16] = "?";
  static unsigned long lastCheckMs = 0;
  if (millis() - lastCheckMs < 1000 || !mqttClient.connected()) return;
  lastCheckMs = millis();
  char v[16];
  if (isLevelSteady() && calibrated()) snprintf(v, sizeof(v), "%.0f", totalG / 2); else v[0] = '\0';
  if (strcmp(v, lastV) == 0 && millis() - lastWeightPubMs < 30000) return;
  strncpy(lastV, v, sizeof(lastV));
  lastWeightPubMs = millis();
  pubSub(MQTT_TOPIC_SYSTEM, "Spice/weight", v);
  pubSub(MQTT_TOPIC_SYSTEM, "Coins/weight", v);
}

void debugStream() {
  if (!debugUntil) return;
  if ((long)(millis() - debugUntil) > 0) { debugUntil = 0; mqttLogf("SCALE_DEBUG off"); return; }
  if (millis() - lastDebugMs < 200) return;
  lastDebugMs = millis();
  char d[160];
  snprintf(d, sizeof(d), "raw=%d tilt=%.2f W=%.1f counts=%ld level=%s magnet=%s",
           angleRaw, tiltDeg, totalG, lastCounts, isLevelSteady() ? "steady" : "no", magnetName());
  pubSub(MQTT_TOPIC_MESSAGE, "debug", d);
}

// ---------------- setup / loop ----------------
void setup() {
  Serial.begin(115200);
  // 1. hardware safe first
  pinMode(HX_SCK, OUTPUT); digitalWrite(HX_SCK, LOW);   // SCK low = HX711 awake
  pinMode(HX_DT, INPUT);
  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  mServo.setPeriodHertz(100);
  mServo.attach(SERVO_PIN, 500, 2400);
  mServo.writeMicroseconds(SERVO_MID_US);
  loadPrefs();
  Serial.printf("\n%s v%s boot RESET:%s\n", PROP_NAME, VERSION, resetReasonName());
  // v2.0.2: read the sensors once (up to 600 ms) so the first STATUS shows real HX711/Magnet state
  { unsigned long t0 = millis();
    do { sampleSensors(); if (hxOk && asOk) break; delay(20); } while (millis() - t0 < 600); }
  // 2. Wi-Fi  3. OTA  4. MQTT
  setupWiFi();
  setupOTA();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
  tryConnectMQTT();
  servoMid();
  if (countsPerG != 0) doTare("boot");                 // only if calibrated + steady
  else mqttLogf("not calibrated yet: send TARE, LEVEL_ZERO, then CAL:<grams>");
  lastHbMs = millis();
  setupLoopWatchdog();
}

void loop() {
  esp_task_wdt_reset();
  ArduinoOTA.handle();
  serviceNetwork();
  heartBeat();
  if (millis() - lastSampleMs >= SAMPLE_MS) {
    lastSampleMs = millis();
    sampleSensors();
    zeroTracking();
    evaluate();
    publishWeights();
    debugStream();
  }
}
