//  ScaleCamBoard  -  the small camera on the back of the scale's motor housing
//  v1.0.0 (2026-12-07)
//
//  WHAT IT IS
//    A camera that looks at the spice pan from close up, so the scale program on the game PC
//    (Code/ScaleCam/scale_cam.py) can read the pouch label. It replaces the room camera
//    (10.1.10.45) for that one job: the room camera's view kept shifting and the label was
//    often turned away from it.
//
//  WHAT IT DOES
//    - Joins the room Wi-Fi and answers on port 80:
//        /        a page that shows the live picture, refreshed every 2 s (for aiming it)
//        /jpg     one fresh still picture, 2048x1536 (what scale_cam.py fetches)
//        /status  one line: version, camera, Wi-Fi strength, uptime, pictures served
//    - Says it is alive on the message network (MQTT) and answers PING / STATUS / REBOOT.
//    - Updates over Wi-Fi (OTA, house rule 09-22). The USB cable is only needed once.
//
//  WHAT IT DOES NOT DO
//    It keeps no pictures and makes no game decision. It never sends a game message: the
//    reading of the label and every message to the scale stay in scale_cam.py. If this board
//    dies, the game PC notices (no picture) exactly as it does for the room camera.
//
//  MESSAGES (the 12-06 word list: commands in CAPITALS on /command, answers in small letters
//  on /reply, never the same name for both)
//    listens    MermaidsTale/ScaleCamBoard/command   PING, STATUS, REBOOT (RESET = old spelling), PUZZLE_RESET
//    publishes  MermaidsTale/ScaleCamBoard/reply     pong | ok | the status line | unknown: <what>
//               MermaidsTale/ScaleCamBoard/status    online (remembered by the broker) / offline (last will),
//                                                    plus a status line every 60 s
//               MermaidsTale/ScaleCamBoard/log       free text for people
//
//  Board: "ESP32-S3-CAM" (Aideepen 2-pack, ESP32-S3 N16R8, OV3660 3 MP, two USB-C, stick antenna).
//  Pin map = the ESP32-S3-EYE / Freenove S3 WROOM CAM layout (proven on the bench 12-07).
//
//  Build: arduino-cli compile --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB --output-dir Code/ScaleCamBoard/build Code/ScaleCamBoard
//  Flash over Wi-Fi: espota.exe -i <board ip> -p 3232 -a <wifi password> -f Code\ScaleCamBoard\build\ScaleCamBoard.ino.bin

#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include "esp_camera.h"
#include "MANIFEST.h"
#include "wifi_secrets.h"   // WIFI_SSID, WIFI_PASS, OTA_PASSWORD - kept off GitHub; copy the three lines from the scale board code if missing

#define FW_VERSION FIRMWARE_VERSION

const char* HOSTNAME      = DEVICE_NAME;
const char* T_COMMAND     = "MermaidsTale/ScaleCamBoard/command";
const char* T_REPLY       = "MermaidsTale/ScaleCamBoard/reply";
const char* T_STATUS      = "MermaidsTale/ScaleCamBoard/status";
const char* T_LOG         = "MermaidsTale/ScaleCamBoard/log";

const unsigned long STATUS_LINE_MS      = 60000;
const unsigned long MQTT_RETRY_MS       = 5000;
const unsigned long COMMAND_GUARD_MS    = 3000;     // ignore commands this soon after subscribing (a remembered command replaying)
const unsigned long WIFI_RETRY_MS       = 10000;    // Wi-Fi not joined: ask again this often
const unsigned long WIFI_DOWN_REBOOT_MS = 300000;   // Wi-Fi gone this long = restart the board
const int           CAMERA_FAILS_RESTART = 5;       // this many failed pictures in a row = restart the camera

// ESP32-S3-EYE pin map
#define PWDN_GPIO_NUM  -1
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM  15
#define SIOD_GPIO_NUM  4
#define SIOC_GPIO_NUM  5
#define Y2_GPIO_NUM    11
#define Y3_GPIO_NUM    9
#define Y4_GPIO_NUM    8
#define Y5_GPIO_NUM    10
#define Y6_GPIO_NUM    12
#define Y7_GPIO_NUM    18
#define Y8_GPIO_NUM    17
#define Y9_GPIO_NUM    16
#define VSYNC_GPIO_NUM 6
#define HREF_GPIO_NUM  7
#define PCLK_GPIO_NUM  13

WebServer    server(80);
WiFiClient   net;
PubSubClient mqtt(net);

bool          cameraOk = false;
int           camPid = 0;
int           cameraFails = 0;
unsigned long cameraRestarts = 0;
unsigned long picturesServed = 0;
unsigned long lastStatusLine = 0;
unsigned long lastMqttTry = 0;
unsigned long subscribedMs = 0;
unsigned long wifiDownSince = 0;
unsigned long lastWifiTry = 0;
bool          rebootAsked = false;
unsigned long rebootAt = 0;

void logLine(const char* text) {
  Serial.println(text);
  if (mqtt.connected()) mqtt.publish(T_LOG, text, false);
}

bool startCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0; c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM; c.pin_d1 = Y3_GPIO_NUM; c.pin_d2 = Y4_GPIO_NUM; c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM; c.pin_d5 = Y7_GPIO_NUM; c.pin_d6 = Y8_GPIO_NUM; c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM; c.pin_pclk = PCLK_GPIO_NUM; c.pin_vsync = VSYNC_GPIO_NUM; c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM; c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM; c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  // The picture memory is sized for the frame size given HERE. v0.1.0 started at 1600x1200 and switched up to
  // 2048x1536 afterwards: a detailed picture then no longer fitted ("cam_hal: FB-OVF", no picture at all).
  // So: start at the full size, and fall back to 1600x1200 only if this sensor cannot do it.
  c.frame_size = FRAMESIZE_QXGA;            // 2048x1536 (OV3660)
  c.jpeg_quality = 12;                      // lower number = finer picture = bigger file; 12 leaves room in the memory
  c.fb_count = 1;
  c.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  if (!psramFound()) { c.frame_size = FRAMESIZE_SVGA; Serial.println("no PSRAM found - small pictures only"); }
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK && c.frame_size == FRAMESIZE_QXGA) {
    Serial.printf("camera would not start at 2048x1536 (0x%x) - trying 1600x1200\n", err);
    esp_camera_deinit();
    c.frame_size = FRAMESIZE_UXGA;
    err = esp_camera_init(&c);
  }
  if (err != ESP_OK) { Serial.printf("camera did NOT start: error 0x%x\n", err); return false; }
  sensor_t* s = esp_camera_sensor_get();
  camPid = s->id.PID;
  Serial.printf("camera started, sensor id 0x%x\n", camPid);
  return true;
}

void restartCamera(const char* why) {
  cameraRestarts++;
  char b[96];
  snprintf(b, sizeof(b), "camera restart %lu (%s)", cameraRestarts, why);
  logLine(b);
  esp_camera_deinit();
  delay(200);
  cameraOk = startCamera();
  cameraFails = 0;
  if (!cameraOk) logLine("camera did NOT come back");
}

void statusLine(char* b, size_t n) {
  snprintf(b, n, "online | v%s | camera=%s | IP:%s | OTA:3232 | RSSI=%d | UP%lus | pictures=%lu | camera_restarts=%lu",
           FW_VERSION, cameraOk ? "ok" : "FAILED", WiFi.localIP().toString().c_str(), WiFi.RSSI(),
           millis() / 1000, picturesServed, cameraRestarts);
}

// ---------------------------------------------------------------- web
void handleJpg() {
  if (!cameraOk) { restartCamera("picture asked while the camera was down"); }
  if (!cameraOk) { server.send(503, "text/plain", "camera did not start"); return; }
  camera_fb_t* fb = esp_camera_fb_get();        // throw one away so the picture is fresh, not one that waited in memory
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  if (!fb) {
    server.send(503, "text/plain", "no picture from the camera");
    if (++cameraFails >= CAMERA_FAILS_RESTART) restartCamera("no picture several times in a row");
    return;
  }
  cameraFails = 0;
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(fb->len);
  server.send(200, "image/jpeg", "");
  server.client().write(fb->buf, fb->len);
  esp_camera_fb_return(fb);
  picturesServed++;
}

void handleStatus() {
  char b[220];
  statusLine(b, sizeof(b));
  server.send(200, "text/plain", b);
}

void handleRoot() {
  server.send(200, "text/html",
    "<!doctype html><title>Scale camera</title><body style='margin:0;background:#111;color:#ddd;font-family:sans-serif'>"
    "<p style='margin:8px'>Scale camera - live picture, new every 2 seconds. Aim it so the spice pan and the label fill the middle.</p>"
    "<img id='p' src='/jpg' style='max-width:100%'>"
    "<script>setInterval(function(){document.getElementById('p').src='/jpg?t='+Date.now()},2000)</script></body>");
}

// ---------------------------------------------------------------- MQTT
void onCommand(char* topic, byte* payload, unsigned int len) {
  char cmd[40];
  unsigned int n = len < sizeof(cmd) - 1 ? len : sizeof(cmd) - 1;
  memcpy(cmd, payload, n); cmd[n] = 0;
  while (n > 0 && (cmd[n - 1] == ' ' || cmd[n - 1] == '\r' || cmd[n - 1] == '\n')) cmd[--n] = 0;
  if (n == 0) return;                                             // an empty message is an eraser, not a word
  if (millis() - subscribedMs < COMMAND_GUARD_MS) { Serial.printf("command '%s' ignored (just connected)\n", cmd); return; }
  if (!strcmp(cmd, "PING")) { mqtt.publish(T_REPLY, "pong", false); return; }
  if (!strcmp(cmd, "STATUS")) { char b[220]; statusLine(b, sizeof(b)); mqtt.publish(T_REPLY, b, false); return; }
  if (!strcmp(cmd, "PUZZLE_RESET")) { mqtt.publish(T_REPLY, "ok", false); return; }   // nothing to reset here
  if (!strcmp(cmd, "REBOOT") || !strcmp(cmd, "RESET")) {
    mqtt.publish(T_REPLY, "ok", false);
    logLine("restarting on command");
    rebootAsked = true; rebootAt = millis() + 500;
    return;
  }
  char b[64];
  snprintf(b, sizeof(b), "unknown: %s", cmd);
  mqtt.publish(T_REPLY, b, false);
}

void serviceMqtt() {
  if (mqtt.connected()) { mqtt.loop(); return; }
  if (WiFi.status() != WL_CONNECTED) return;
  if (lastMqttTry != 0 && millis() - lastMqttTry < MQTT_RETRY_MS) return;
  lastMqttTry = millis(); if (lastMqttTry == 0) lastMqttTry = 1;
  char id[40];
  snprintf(id, sizeof(id), "ScaleCamBoard-%04X", (unsigned)(ESP.getEfuseMac() & 0xFFFF));
  if (mqtt.connect(id, T_STATUS, 1, true, "offline")) {           // last will: the broker says offline for us if we drop
    mqtt.publish(T_STATUS, "online", true);
    mqtt.subscribe(T_COMMAND);
    subscribedMs = millis();
    char b[220]; statusLine(b, sizeof(b));
    logLine(b);
  }
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\nScaleCamBoard v%s\n", FW_VERSION);
  cameraOk = startCamera();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 30000) { delay(250); Serial.print('.'); }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) Serial.printf("wifi ok ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else Serial.println("wifi NOT connected yet (keeps trying)");
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { logLine("OTA update starting - back in about 30 s"); });
  ArduinoOTA.begin();
  mqtt.setServer(BROKER_IP, BROKER_PORT);
  mqtt.setCallback(onCommand);
  mqtt.setSocketTimeout(2);                   // a missing broker must not hold up the pictures
  mqtt.setBufferSize(512);
  server.on("/", handleRoot);
  server.on("/jpg", handleJpg);
  server.on("/status", handleStatus);
  server.begin();
}

void loop() {
  ArduinoOTA.handle();
  server.handleClient();
  serviceMqtt();
  unsigned long now = millis();

  if (WiFi.status() == WL_CONNECTED) wifiDownSince = 0;
  else {
    if (wifiDownSince == 0) { wifiDownSince = now ? now : 1; lastWifiTry = now; Serial.println("wifi DOWN"); }
    else if (now - lastWifiTry > WIFI_RETRY_MS) {      // the first join often fails on this board (12-07 bench: joined on a later try)
      lastWifiTry = now;
      Serial.println("wifi: trying again");
      WiFi.reconnect();
    }
    else if (now - wifiDownSince > WIFI_DOWN_REBOOT_MS) { Serial.println("wifi down 5 minutes - restarting"); delay(100); ESP.restart(); }
  }

  if (now - lastStatusLine > STATUS_LINE_MS) {
    lastStatusLine = now;
    char b[220]; statusLine(b, sizeof(b));
    Serial.println(b);
    if (mqtt.connected()) mqtt.publish(T_STATUS, b, false);
  }

  if (rebootAsked && (long)(now - rebootAt) >= 0) { mqtt.disconnect(); delay(100); ESP.restart(); }
  delay(2);
}
