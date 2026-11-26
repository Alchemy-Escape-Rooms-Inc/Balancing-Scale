// =====================================================================
//  BalancingScale v2.2.2  -  A68 tipping balance, ANGLE ONLY
//  Board: classic ESP32 (ESP32-D0WD-V3, CP210x).  FQBN esp32:esp32:esp32
//
//  WHAT IT DOES (plain words)
//  The beam is a real balance. Players put a spice pouch in one pan and
//  coins in the other; the heavier side goes down. An angle sensor at the
//  pivot (AS5600) reads the beam angle, and the needle on the dial follows
//  the beam like the pointer on a real balance: it swings to the heavy side
//  and rests at the centre when the beam hangs level. Nothing is weighed
//  electronically: each pouch is made to weigh exactly what its coins weigh
//  (60 g per point), so a level beam IS the right answer.
//
//  The load cells and HX711 were scrapped on 2026-11-21 (pads and bar wires
//  torn out). v2.0.x still read the HX711 and could hang/reboot without it,
//  so all HX711 code is gone. GPIO12 and GPIO13 are left untouched (inputs).
//
//  The scale can no longer tell WHICH spice is on it, so it never solves by
//  itself. The rack judges the placement. The GM SOLVE bypass, SOLVED on
//  /status, PUZZLE_RESET and every topic name are the same as before.
//
//  PINS
//    AS5600 SDA = GPIO21, SCL = GPIO22 (addr 0x36)
//    Needle servo signal = GPIO14 (servo red to 5V, brown to GND)
//
//  ALCHEMY PROTOCOL (Alchemy-Grimoire mqtt-protocol.md)
//    /command: PING->PONG, STATUS, RESET, PUZZLE_RESET, SOLVE (+ scale cmds)
//    /status : ONLINE retained, LWT OFFLINE retained, SOLVED not retained,
//              HEARTBEAT every 5 min, STATUS line with IP
//    /log    : boot line with IP, reset reason and why we last restarted
//    OTA     : hostname BalancingScale, port 3232, password = Wi-Fi pw
//    Watchdog 30 s; non-blocking reconnect every 5 s; reboot after 2 min
//    offline; no retained commands.
//
//  NEW MESSAGES (v2.1.0)
//    /message/Level  "true" when the beam has hung level and still for
//                    1.5 s, "false" when it leaves level (on change only)
//    /message/tilt   beam angle in degrees, on a change of 0.5 deg or more,
//                    at most once a second (so the angle is visible live)
//
//  SCALE COMMANDS (on /command, never retained)
//    LEVEL_ZERO          beam held level -> store this angle as level
//    EMPTY / LOADED      (v2.2.2, sent by ScaleCam) EMPTY = the camera sees nothing
//                        on either pan -> needle parks in the middle even if the
//                        empty beam hangs tilted. LOADED = follow the beam again.
//                        ScaleCam repeats EMPTY every minute; with no repeat for
//                        150 s the board goes back to following by itself.
//    LEVEL_RAW:<0-4095>  (v2.2.1) store this raw sensor angle as level, so the
//                        level point can sit in the MIDDLE of where the correct
//                        pouch + coin pairs rest (they do not all rest alike)
//    NEEDLE_GAIN:<us>    needle travel per beam degree (servo microseconds)
//    NEEDLE_DIR:<1|-1>   flip which way the needle swings
//    NEEDLE_MODE:<FOLLOW|PARK>  follow the beam, or park at centre
//    LEVEL_TOL:<deg>     how close to level counts as level
//    SCALE_DEBUG:<sec>   raw angle + tilt on /message/debug every 200 ms
//    SERVO_TEST:<deg>, SERVO_US:<us>   needle tuning (as v1)
//    YAY                 (v2.2.0, sent by ScaleCam) the camera read a spice
//                        label while the beam is level -> needle swings to
//                        YAY and stays there until the beam leaves level.
//                        Refused if the beam is not level.
//  Settings are kept in flash (Preferences), so a power cut keeps them.
// =====================================================================

#include <WiFi.h>
#include <PubSubClient.h>
#include <ESP32Servo.h>
#include <ArduinoOTA.h>
#include <Wire.h>
#include <Preferences.h>
#include <esp_task_wdt.h>

#define VERSION   "2.2.2"
#define PROP_NAME "BalancingScale"

#define MQTT_TOPIC          "MermaidsTale/BalancingScale"
#define MQTT_TOPIC_COMMAND  "MermaidsTale/BalancingScale/command"
#define MQTT_TOPIC_STATUS   "MermaidsTale/BalancingScale/status"
#define MQTT_TOPIC_LOG      "MermaidsTale/BalancingScale/log"
#define MQTT_TOPIC_MESSAGE  "MermaidsTale/BalancingScale/message"
#define MQTT_TOPIC_SYSTEM   "MermaidsTale/BalancingScale/system"

// ---------------- pins ----------------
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

// ---------------- balance tuning ----------------
const unsigned long SAMPLE_MS     = 50;     // AS5600 read period
const unsigned long STEADY_MS     = 1500;   // level + still this long = Level true
const float         STILL_SPAN_DEG = 0.6;   // tilt wander allowed while "still"
const unsigned long FAULT_MS      = 3000;   // sensor/magnet bad this long = fault
const float         TILT_PUB_STEP = 0.5;    // publish tilt on this much change
const unsigned long TILT_PUB_MIN_MS = 1000; // ...at most once a second
float LEVEL_TOL_DEG = 1.0;                  // flash: LEVEL_TOL

// ---------------- needle ----------------
Servo mServo;
int   SERVO_MID_US = 1566;                  // v1.5.1 centre
const int SERVO_MIN_US = 817;               // = v1 NAY (30 deg on a 500-2400 us map)
const int SERVO_MAX_US = 2136;              // = v1 YAY (155 deg)
int   needleGainUs = 60;                    // flash: us of needle per beam degree
int   needleDir    = 1;                     // flash: +1 / -1
bool  needleFollow = true;                  // flash: FOLLOW / PARK
int   needleUs     = 0;                     // last written
bool  servoTestHold = false;                // SERVO_TEST in progress (not saved)
bool  yayHold      = false;                // YAY command: hold yay while the beam stays level
bool  emptyPark    = false;                // EMPTY command: nothing on the pans -> needle centred
unsigned long emptyAtMs = 0;               // last EMPTY received
const unsigned long EMPTY_EXPIRE_MS = 150000UL;
const int NEEDLE_DEADBAND_US = 8;           // ignore tiny changes (no jitter)

// ---------------- state ----------------
WiFiClient   espClient;
PubSubClient mqttClient(espClient);
Preferences  prefs;

bool  puzzleSolved = false;
int   levelRaw     = -1;     // flash: -1 = level not set

int     angleRaw     = -1;
uint8_t magnetStatus = 0;    // AS5600 STATUS reg 0x0B
uint8_t magnetAgc    = 0;    // AS5600 AGC reg 0x1A (0-128 at 3.3 V)
bool    asOk         = false;
unsigned long asLastOkMs = 0, magLastGoodMs = 0;
float   tiltDeg      = 0;    // smoothed
bool    tiltValid    = false;

bool  levelState = false;          // published Level
unsigned long levelSince = 0;
float winMin = 0, winMax = 0;
bool  faultLogged = false;

float lastPubTilt = 1000;
unsigned long lastTiltPubMs = 0;

unsigned long lastSampleMs = 0, lastHbMs = 0, lastReconnectMs = 0;
unsigned long offlineSince = 0, wifiLostAt = 0;
unsigned long debugUntil = 0, lastDebugMs = 0;

// why we restarted last time: survives a software restart (not a power cut)
#define WHY_MAGIC 0xB5A1E210UL
RTC_NOINIT_ATTR uint32_t whyMagic;
RTC_NOINIT_ATTR char     whyText[48];
char bootWhy[48] = "none";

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

void restartBecause(const char* why) {
  strncpy(whyText, why, sizeof(whyText) - 1); whyText[sizeof(whyText) - 1] = '\0';
  whyMagic = WHY_MAGIC;
  Serial.printf("restarting: %s\n", why);
  delay(200);
  ESP.restart();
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
  Wire.beginTransmission(AS5600_ADDR); Wire.write(0x1A);
  if (Wire.endTransmission(false) == 0 && Wire.requestFrom((uint8_t)AS5600_ADDR, (uint8_t)1) == 1)
    magnetAgc = Wire.read();
  return true;
}
const char* magnetName() {
  if (!asOk) return "NO_SENSOR";
  if (magnetStatus & 0x08) return "STRONG";
  if (!(magnetStatus & 0x20)) return "NOT_DETECTED";   // MD first: 0x13 (ML without MD) is no magnet
  if (magnetStatus & 0x10) return "WEAK";              // detected but weak: usable
  return "OK";
}
// MD (0x20) set and MH (0x08) clear = angle usable. WEAK (ML) is a warning only.
// Judged on EVERY read: a board lifted out of its cradle comes back by itself.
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
  levelRaw     = prefs.getInt("level", -1);       // same key as v2.0.x: LEVEL_ZERO carries over
  needleGainUs = prefs.getInt("ngain", 60);
  needleDir    = prefs.getInt("ndir", 1);
  needleFollow = prefs.getBool("nfollow", true);
  LEVEL_TOL_DEG = prefs.getFloat("ltol", 1.0f);
  SERVO_MID_US = prefs.getInt("smid", 1566);
  prefs.end();
  if (needleDir != -1) needleDir = 1;
}
void savePrefInt(const char* k, int v)     { prefs.begin("scale", false); prefs.putInt(k, v); prefs.end(); }
void savePrefFloat(const char* k, float v) { prefs.begin("scale", false); prefs.putFloat(k, v); prefs.end(); }
void savePrefBool(const char* k, bool v)   { prefs.begin("scale", false); prefs.putBool(k, v); prefs.end(); }

// ---------------- needle ----------------
void writeNeedle(int us) {
  us = constrain(us, SERVO_MIN_US, SERVO_MAX_US);
  if (needleUs != 0 && abs(us - needleUs) < NEEDLE_DEADBAND_US) return;
  mServo.writeMicroseconds(us);
  needleUs = us;
}
void servoMid() {                       // the v1 slack-free centring move
  pubSub(MQTT_TOPIC_SYSTEM, "servo", "center");
  mServo.write(110);                    // approach centre from the yay side
  delay(300);
  mServo.writeMicroseconds(SERVO_MID_US);
  needleUs = SERVO_MID_US;
}
void updateNeedle() {
  if (puzzleSolved || servoTestHold) return;        // SOLVE holds yay; SERVO_TEST holds its angle
  if (emptyPark && millis() - emptyAtMs > EMPTY_EXPIRE_MS) {   // camera went quiet: follow again
    emptyPark = false; pubSub(MQTT_TOPIC_MESSAGE, "servo", "follow");
  }
  if (emptyPark) { writeNeedle(SERVO_MID_US); return; }       // nothing on the scale = middle
  if (yayHold) return;                              // YAY holds yay while the beam stays level
  if (!needleFollow || !tiltValid || levelRaw < 0) { writeNeedle(SERVO_MID_US); return; }
  if (fabs(tiltDeg) <= LEVEL_TOL_DEG) { writeNeedle(SERVO_MID_US); return; }  // level = dead centre
  writeNeedle(SERVO_MID_US + (int)(needleDir * needleGainUs * tiltDeg));
}

// ---------------- game messages ----------------
void publishSolved() {
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, "SOLVED");   // NOT retained
  mqttLogf("PUZZLE SOLVED");
}

void publishDiagnostics() {
  char d[384];
  snprintf(d, sizeof(d),
    "%s v%s | State=%s | Tilt=%.1f | Raw=%d | Level=%s | Magnet=%s(st=0x%02X agc=%u) | LevelSet=%s | Needle=%s gain%d dir%d | IP:%s | OTA:%d | RSSI=%d | UP%lus",
    PROP_NAME, VERSION, puzzleSolved ? "SOLVED" : "ONLINE",
    tiltDeg, angleRaw, levelState ? "YES" : "NO",
    magnetName(), magnetStatus, magnetAgc, levelRaw >= 0 ? "OK" : "NONE",
    needleFollow ? "FOLLOW" : "PARK", needleGainUs, needleDir,
    WiFi.localIP().toString().c_str(), OTA_PORT, WiFi.RSSI(), millis() / 1000UL);
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, d);
}

void republishAll() {
  mqttClient.publish(MQTT_TOPIC_STATUS, "ONLINE", true);
  if (puzzleSolved) mqttClient.publish(MQTT_TOPIC_STATUS, "SOLVED");
  publishDiagnostics();
}

void puzzleReset() {
  puzzleSolved = false;
  levelState = false; levelSince = 0;
  pubSub(MQTT_TOPIC_MESSAGE, "Level", "false");   // say so, or listeners keep the last "true"
  servoTestHold = false; yayHold = false; emptyPark = false;
  servoMid();
  if (mqttClient.connected()) mqttClient.publish(MQTT_TOPIC_STATUS, "ONLINE", true);
  mqttLogf("PUZZLE_RESET complete");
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
  if (!*msg || !strcmp(msg, "PONG") || !strcmp(msg, "OK")) return;   // our own replies / M3 clears

  if (!strcmp(msg, "PING"))   { mqttClient.publish(MQTT_TOPIC_COMMAND, "PONG"); return; }
  if (!strcmp(msg, "STATUS")) { publishDiagnostics(); return; }
  if (!strcmp(msg, "RESET")) {
    mqttLogf("RESET: rebooting");
    servoMid();
    mqttClient.publish(MQTT_TOPIC_COMMAND, "OK");
    mqttClient.loop(); delay(250); restartBecause("RESET command"); return;
  }
  if (!strcmp(msg, "PUZZLE_RESET")) { puzzleReset(); mqttClient.publish(MQTT_TOPIC_COMMAND, "OK"); return; }
  if (!strcmp(msg, "SOLVE")) {          // GM bypass: works even with a sensor fault
    puzzleSolved = true;
    writeNeedle(SERVO_MAX_US);
    pubSub(MQTT_TOPIC_MESSAGE, "servo", "yay");
    publishSolved();
    return;
  }
  if (!strcmp(msg, "EMPTY")) {          // ScaleCam: both pans empty -> needle to the middle
    emptyAtMs = millis();
    if (!emptyPark && !puzzleSolved) {
      emptyPark = true; yayHold = false; servoTestHold = false;
      servoMid();
    }
    return;
  }
  if (!strcmp(msg, "LOADED")) {         // ScaleCam: something is on the scale -> follow the beam
    if (emptyPark) { emptyPark = false; pubSub(MQTT_TOPIC_MESSAGE, "servo", "follow"); }
    return;
  }
  if (!strcmp(msg, "YAY")) {            // ScaleCam: spice label read + beam level = correct
    if (puzzleSolved) return;
    if (!levelState) { mqttLogf("YAY refused: beam is not level (tilt %.1f)", tiltDeg); return; }
    yayHold = true; servoTestHold = false; emptyPark = false;
    writeNeedle(SERVO_MAX_US);
    pubSub(MQTT_TOPIC_MESSAGE, "servo", "yay");
    return;
  }
  if (!strcmp(msg, "LEVEL_ZERO")) {
    asOk = asRead();
    if (!magnetGood()) { mqttLogf("LEVEL_ZERO refused: magnet %s", magnetName()); return; }
    levelRaw = angleRaw; savePrefInt("level", levelRaw);
    tiltDeg = 0; tiltValid = true;
    mqttLogf("LEVEL_ZERO stored: raw %d", levelRaw);
    return;
  }
  if (!strncmp(msg, "LEVEL_RAW:", 10)) {
    int r = atoi(msg + 10);
    if (r < 0 || r > 4095) { mqttLogf("LEVEL_RAW refused: 0 to 4095"); return; }
    levelRaw = r; savePrefInt("level", levelRaw); tiltValid = false;
    mqttLogf("LEVEL_RAW stored: raw %d", levelRaw);
    return;
  }
  if (!strncmp(msg, "NEEDLE_GAIN:", 12)) {
    needleGainUs = constrain(atoi(msg + 12), 5, 400); savePrefInt("ngain", needleGainUs);
    mqttLogf("NEEDLE_GAIN %d us per degree", needleGainUs); return;
  }
  if (!strncmp(msg, "NEEDLE_DIR:", 11)) {
    needleDir = atoi(msg + 11) < 0 ? -1 : 1; savePrefInt("ndir", needleDir);
    mqttLogf("NEEDLE_DIR %d", needleDir); return;
  }
  if (!strncmp(msg, "NEEDLE_MODE:", 12)) {
    needleFollow = strcasecmp(msg + 12, "PARK") != 0; savePrefBool("nfollow", needleFollow);
    servoTestHold = false;
    if (!needleFollow) servoMid();
    mqttLogf("NEEDLE_MODE %s", needleFollow ? "FOLLOW" : "PARK"); return;
  }
  if (!strncmp(msg, "LEVEL_TOL:", 10)) {
    float t = atof(msg + 10);
    if (t < 0.2f || t > 10.0f) { mqttLogf("LEVEL_TOL refused: 0.2 to 10 degrees"); return; }
    LEVEL_TOL_DEG = t; savePrefFloat("ltol", t);
    mqttLogf("LEVEL_TOL %.1f deg", t); return;
  }
  if (!strncmp(msg, "SCALE_DEBUG:", 12)) {
    long s = constrain(atol(msg + 12), 0L, 600L);
    debugUntil = s ? millis() + (unsigned long)s * 1000UL : 0;
    mqttLogf("SCALE_DEBUG %lds", s);
    return;
  }
  if (!strncmp(msg, "SERVO_TEST:", 11)) {
    int a = constrain(atoi(msg + 11), 0, 180);
    servoTestHold = true;                 // hold the test angle (not saved; reboot restores)
    mServo.write(a); needleUs = 0;
    mqttLogf("SERVO_TEST angle=%d (needle held until NEEDLE_MODE:FOLLOW, PUZZLE_RESET or reboot)", a); return;
  }
  if (!strncmp(msg, "SERVO_US:", 9)) {
    SERVO_MID_US = constrain(atoi(msg + 9), SERVO_MIN_US, SERVO_MAX_US); savePrefInt("smid", SERVO_MID_US);
    servoMid(); mqttLogf("SERVO_US center=%dus (saved)", SERVO_MID_US); return;
  }
  if (!strcmp(msg, "TARE") || !strncmp(msg, "CAL:", 4) || !strncmp(msg, "LEARN:", 6) || !strcmp(msg, "TARGETS") ||
      !strcmp(msg, "HALTCOIN") || !strcmp(msg, "HALTSPICE") || !strcmp(msg, "REBOOTCOIN") ||
      !strcmp(msg, "REBOOTSPICE") || !strncmp(msg, "RFIDDIAG", 8)) {
    mqttLogf("Command removed in v2.1.0 (no load cells / RFID): %s", msg); return;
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
    if (millis() - t0 > WIFI_JOIN_TIMEOUT_MS) restartBecause("Wi-Fi join timed out at boot");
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
  mqttLogf("%s v%s online IP:%s OTA:%d RSSI:%d UP:%lus RESET:%s WHY:%s", PROP_NAME, VERSION,
           WiFi.localIP().toString().c_str(), OTA_PORT, WiFi.RSSI(), millis() / 1000UL,
           resetReasonName(), bootWhy);
  if (levelRaw < 0) mqttLogf("level not set yet: hold the beam level and send LEVEL_ZERO");
  return true;
}

void serviceNetwork() {
  unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiLostAt) wifiLostAt = now;
    if (now - wifiLostAt > WIFI_JOIN_TIMEOUT_MS) { servoMid(); restartBecause("Wi-Fi lost 20 s"); }
  } else wifiLostAt = 0;

  if (mqttClient.connected()) { offlineSince = 0; mqttClient.loop(); return; }
  if (!offlineSince) offlineSince = now;
  if (now - offlineSince > OFFLINE_REBOOT_MS) { servoMid(); restartBecause("MQTT offline 2 min"); }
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

// ---------------- the balance ----------------
void sampleSensor() {
  unsigned long now = millis();
  if (asRead()) { asOk = true; asLastOkMs = now; }
  else if (now - asLastOkMs > 500) asOk = false;
  if (magnetGood()) magLastGoodMs = now;

  if (magnetGood() && levelRaw >= 0 && angleRaw >= 0) {
    float t = wrapTilt(angleRaw, levelRaw);
    if (!tiltValid) { tiltDeg = t; tiltValid = true; }
    else tiltDeg += 0.35f * (t - tiltDeg);         // light smoothing, ~150 ms
  } else if (now - magLastGoodMs > FAULT_MS) {
    tiltValid = false;                             // hold the last value through a short blip
  }
}

void evaluate() {
  unsigned long now = millis();
  bool fault = (now - magLastGoodMs > FAULT_MS);
  if (fault) {
    if (!faultLogged) {
      mqttLogf("SENSOR FAULT: Magnet=%s(st=0x%02X agc=%u) - needle parked at centre, GM SOLVE still works. "
               "Check the sensor board is seated in its cradle.", magnetName(), magnetStatus, magnetAgc);
      faultLogged = true;
    }
  } else if (faultLogged) {
    mqttLogf("sensor back: Magnet=%s(st=0x%02X agc=%u)", magnetName(), magnetStatus, magnetAgc);
    faultLogged = false;
  }

  // Level = within tolerance AND still (wander under STILL_SPAN_DEG) for STEADY_MS
  // Only a live angle can earn Level: the needle may hold through a 3 s blip, Level may not.
  bool inTol = tiltValid && magnetGood() && fabs(tiltDeg) <= LEVEL_TOL_DEG;
  if (inTol) {
    if (!levelSince) { levelSince = now; winMin = winMax = tiltDeg; }
    if (tiltDeg < winMin) winMin = tiltDeg;
    if (tiltDeg > winMax) winMax = tiltDeg;
    if (winMax - winMin > STILL_SPAN_DEG) { levelSince = now; winMin = winMax = tiltDeg; }
  } else levelSince = 0;
  bool levelNow = inTol && levelSince && now - levelSince >= STEADY_MS;

  if (levelNow != levelState) {
    levelState = levelNow;
    pubSub(MQTT_TOPIC_MESSAGE, "Level", levelNow ? "true" : "false");
    if (!levelNow && yayHold) {                    // pouch or coins moved: back to following the beam
      yayHold = false;
      pubSub(MQTT_TOPIC_MESSAGE, "servo", "follow");
    }
  }
  updateNeedle();
}

void publishTilt() {
  if (!tiltValid || !mqttClient.connected()) return;
  if (millis() - lastTiltPubMs < TILT_PUB_MIN_MS) return;
  if (fabs(tiltDeg - lastPubTilt) < TILT_PUB_STEP) return;
  lastTiltPubMs = millis(); lastPubTilt = tiltDeg;
  char v[16]; snprintf(v, sizeof(v), "%.1f", tiltDeg);
  pubSub(MQTT_TOPIC_MESSAGE, "tilt", v);
}

void debugStream() {
  if (!debugUntil) return;
  if ((long)(millis() - debugUntil) > 0) { debugUntil = 0; mqttLogf("SCALE_DEBUG off"); return; }
  if (millis() - lastDebugMs < 200) return;
  lastDebugMs = millis();
  char d[160];
  snprintf(d, sizeof(d), "raw=%d tilt=%.2f level=%s magnet=%s st=0x%02X agc=%u needle=%dus",
           angleRaw, tiltDeg, levelState ? "yes" : "no", magnetName(), magnetStatus, magnetAgc, needleUs);
  pubSub(MQTT_TOPIC_MESSAGE, "debug", d);
}

// ---------------- setup / loop ----------------
void setup() {
  Serial.begin(115200);
  if (whyMagic == WHY_MAGIC) { strncpy(bootWhy, whyText, sizeof(bootWhy) - 1); bootWhy[sizeof(bootWhy) - 1] = '\0'; }
  whyMagic = 0;
  // 1. hardware safe first
  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  Wire.setTimeOut(50);                       // a lifted sensor board must never hang the loop
  loadPrefs();
  mServo.setPeriodHertz(100);                // as v1.5.1 / v2.0.x (proven on this needle)
  mServo.attach(SERVO_PIN, 500, 2400);
  mServo.writeMicroseconds(SERVO_MID_US); needleUs = SERVO_MID_US;
  Serial.printf("\n%s v%s boot RESET:%s WHY:%s\n", PROP_NAME, VERSION, resetReasonName(), bootWhy);
  { unsigned long t0 = millis();               // first reading so STATUS is real
    do { sampleSensor(); if (magnetGood()) break; delay(20); } while (millis() - t0 < 600); }
  // 2. Wi-Fi  3. OTA  4. MQTT
  setupWiFi();
  setupOTA();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
  tryConnectMQTT();
  servoMid();
  lastHbMs = millis();
  magLastGoodMs = magnetGood() ? millis() : 0;
  setupLoopWatchdog();
}

void loop() {
  esp_task_wdt_reset();
  ArduinoOTA.handle();
  serviceNetwork();
  heartBeat();
  if (millis() - lastSampleMs >= SAMPLE_MS) {
    lastSampleMs = millis();
    sampleSensor();
    evaluate();
    publishTilt();
    debugStream();
  }
}
