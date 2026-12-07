// ============================================================
// MANIFEST.h — WatchTower Device Manifest
// This file is parsed by sync_manifests.py for the WatchTower dashboard.
// Keep all values as #define strings unless noted otherwise.
// ============================================================

#define DEVICE_NAME           "ScaleCamBoard"
#define FIRMWARE_VERSION      "1.0.0"
#define BOARD_TYPE            "ESP32-S3-CAM (Aideepen, ESP32-S3 N16R8, OV3660 3 MP, CH340 USB)"
#define ROOM                  "MermaidsTale"
#define DESCRIPTION           "Small camera on the back of the balancing scale's motor housing. Serves a fresh still picture (http /jpg, 2048x1536) that scale_cam.py on the game PC fetches to read the spice pouch label. Keeps no pictures, sends no game messages."

#define BUILD_STATUS          "new"
#define CODE_HEALTH           "good"
#define WATCHTOWER_COMPLIANCE "word list 12-06 (answers on /reply, status in small letters)"

// MQTT
#define BROKER_IP             "10.1.10.115"
#define BROKER_PORT           1883
#define HEARTBEAT_MS          60000

// Over-the-air updates (MANDATORY fleet protocol since 2026-09-22).
// OTA password = the room Wi-Fi password (wifi_secrets.h, not on GitHub).
#define OTA_ENABLED           "yes"
#define OTA_HOSTNAME          "ScaleCamBoard"       // = DEVICE_NAME
#define OTA_PORT              3232

#define SUBSCRIBE_TOPICS      "MermaidsTale/ScaleCamBoard/command"
#define PUBLISH_TOPICS        "MermaidsTale/ScaleCamBoard/reply, MermaidsTale/ScaleCamBoard/status, MermaidsTale/ScaleCamBoard/log"
#define SUPPORTED_COMMANDS    "PING (reply pong), STATUS (reply online | v.. | camera=.. | IP:x.x.x.x | OTA:3232 | RSSI=x | UPxs | pictures=n), REBOOT (RESET = old spelling), PUZZLE_RESET (reply ok, nothing to reset)"

// Hardware
#define PIN_CONFIG            "Camera on the ESP32-S3-EYE pin map: XCLK=15 SIOD=4 SIOC=5 D0..D7=11,9,8,10,12,18,17,16 VSYNC=6 HREF=7 PCLK=13. No other pins used."
#define COMPONENTS            "OV3660 camera on the board's ribbon connector, stick Wi-Fi antenna, 5 V by USB-C"
#define KNOWN_QUIRKS          "First Wi-Fi join after a flash took about 40 s (12-07 bench). Answers on /reply, not on /command (12-06 word list), so older WatchTower ping code that waits for PONG on /command will not see it. Commands in the first 3 s after connecting are ignored (remembered-command guard). Camera restarts itself after 5 failed pictures; board restarts after 5 minutes without Wi-Fi."

#define REPO_URL              "https://github.com/Alchemy-Escape-Rooms-Inc/Balancing-Scale"
