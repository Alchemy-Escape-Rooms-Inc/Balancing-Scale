//  ScaleCamBoard  -  the small camera on the back of the scale's motor housing
//  v0.1.0 (2026-12-07)  BENCH TEST: does the board work, does the camera give a picture.
//
//  Board: "ESP32-S3-CAM" (Aideepen 2-pack, ESP32-S3 N16R8, OV3660 3 MP, two USB-C, stick antenna).
//  Pin map = the ESP32-S3-EYE / Freenove S3 WROOM CAM layout. If the camera does not start,
//  the pin map is the first thing to doubt.
//
//  What it does: joins the room Wi-Fi and answers on port 80:
//    /jpg     one fresh still picture (what scale_cam.py will fetch)
//    /status  one line: version, picture size, Wi-Fi strength, uptime
//  Wi-Fi updates (OTA) are on from the first version (house rule 09-22).
//  No MQTT yet: this version never talks to the game.
//
//  Build: arduino-cli compile --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default Code/ScaleCamBoard

#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include "esp_camera.h"

#define FW_VERSION "0.1.0"

#include "wifi_secrets.h"   // WIFI_SSID, WIFI_PASS, OTA_PASSWORD - kept off GitHub; copy the three lines from the scale board code if missing
const char* HOSTNAME = "ScaleCamBoard";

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

WebServer server(80);
bool cameraOk = false;
int  camPid = 0;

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
  c.frame_size = FRAMESIZE_UXGA;            // 1600x1200; raised to the sensor's best below
  c.jpeg_quality = 8;
  c.fb_count = 1;
  c.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  if (!psramFound()) { c.frame_size = FRAMESIZE_SVGA; Serial.println("no PSRAM found - small pictures only"); }
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) { Serial.printf("camera did NOT start: error 0x%x\n", err); return false; }
  sensor_t* s = esp_camera_sensor_get();
  camPid = s->id.PID;
  Serial.printf("camera started, sensor id 0x%x\n", camPid);
  if (camPid == OV3660_PID && psramFound()) s->set_framesize(s, FRAMESIZE_QXGA);   // 2048x1536
  return true;
}

void handleJpg() {
  if (!cameraOk) { server.send(503, "text/plain", "camera did not start"); return; }
  camera_fb_t* fb = esp_camera_fb_get();        // GRAB_LATEST: throw one away so the picture is fresh
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  if (!fb) { server.send(503, "text/plain", "no picture from the camera"); return; }
  server.setContentLength(fb->len);
  server.send(200, "image/jpeg", "");
  server.client().write(fb->buf, fb->len);
  esp_camera_fb_return(fb);
}

void handleStatus() {
  char b[200];
  sensor_t* s = cameraOk ? esp_camera_sensor_get() : NULL;
  snprintf(b, sizeof(b), "ScaleCamBoard v%s camera=%s sensor=0x%x framesize=%d psram=%d rssi=%d uptime=%lus ip=%s",
           FW_VERSION, cameraOk ? "ok" : "FAILED", camPid, s ? (int)s->status.framesize : -1,
           (int)psramFound(), WiFi.RSSI(), millis() / 1000, WiFi.localIP().toString().c_str());
  server.send(200, "text/plain", b);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\nScaleCamBoard v%s\n", FW_VERSION);
  cameraOk = startCamera();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 30000) { delay(250); Serial.print('.'); }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) Serial.printf("wifi ok ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else Serial.println("wifi NOT connected (will keep trying)");
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();
  server.on("/jpg", handleJpg);
  server.on("/status", handleStatus);
  server.on("/", handleStatus);
  server.begin();
}

unsigned long lastBeat = 0;
void loop() {
  ArduinoOTA.handle();
  server.handleClient();
  if (millis() - lastBeat > 10000) {
    lastBeat = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
    Serial.printf("alive camera=%s wifi=%s ip=%s rssi=%d\n", cameraOk ? "ok" : "FAILED",
                  WiFi.status() == WL_CONNECTED ? "ok" : "DOWN", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }
  delay(2);
}
