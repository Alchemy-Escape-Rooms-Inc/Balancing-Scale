// ============================================================
// MANIFEST.h - WatchTower Device Manifest
// This file is parsed by sync_manifests.py for the WatchTower dashboard.
// Keep all values as #define strings unless noted otherwise.
// ============================================================

#define DEVICE_NAME           "BalancingScale"
#define FIRMWARE_VERSION      "2.2.1"
#define BOARD_TYPE            "ESP32 (classic ESP32-D0WD-V3, CP210x USB bridge)"
#define ROOM                  "MermaidsTale"
#define DESCRIPTION           "Real tipping balance, ANGLE ONLY (load cells scrapped 2026-11-21). AS5600 at the pivot reads the beam angle; the servo needle follows the beam and rests at centre when level. /message/Level true after 1.5 s level and still. Pouches are made to weigh what their coins weigh, so level = correct; the board cannot tell which spice is on it. Code/ScaleCam/scale_cam.py (room camera 10.1.10.45) reads the pouch label and, on Level true, credits that spice (message/SuccessCount, BalancingScale/<Spice>); at 5 of 5 it sends SOLVE. SOLVED via ScaleCam SOLVE or GM SOLVE (M3 forwards MermaidsTale/ScaleSolved)."

#define BUILD_STATUS          "bench"
#define CODE_HEALTH           "new"
#define WATCHTOWER_COMPLIANCE "full"

// MQTT
#define BROKER_IP             "10.1.10.115"
#define BROKER_PORT           1883
#define HEARTBEAT_MS          300000

// Over-the-air updates (MANDATORY fleet protocol). Password = the Wi-Fi password.
#define OTA_ENABLED           "yes"
#define OTA_HOSTNAME          "BalancingScale"
#define OTA_PORT              3232

#define SUBSCRIBE_TOPICS      "MermaidsTale/BalancingScale/command"
#define PUBLISH_TOPICS        "MermaidsTale/BalancingScale/status, MermaidsTale/BalancingScale/log, MermaidsTale/BalancingScale/message/Level, MermaidsTale/BalancingScale/message/tilt, MermaidsTale/BalancingScale/message/servo, MermaidsTale/BalancingScale/message/debug, MermaidsTale/BalancingScale/system/servo"
#define SUPPORTED_COMMANDS    "PING, STATUS (reply ... | Tilt | Raw | Level | Magnet(st agc) | LevelSet | Needle | IP:x.x.x.x | OTA:3232 | RSSI | UPxs), RESET, PUZZLE_RESET, SOLVE, LEVEL_ZERO, NEEDLE_GAIN:<us per deg>, NEEDLE_DIR:<1|-1>, NEEDLE_MODE:<FOLLOW|PARK>, LEVEL_TOL:<deg>, SCALE_DEBUG:<sec>, SERVO_TEST:<deg>, SERVO_US:<us>. TARE/CAL/LEARN/TARGETS and the RFID commands are logged as removed."

// Hardware
#define PIN_CONFIG            "AS5600 SDA=21 SCL=22 (0x36), SERVO=14 (red to 5V, brown to GND, orange to 14). GPIO12/13 (old HX711) unused."
#define COMPONENTS            "1x AS5600 + diametric magnet on the pivot (board held in the blue cradle), 1x indicator servo"
#define KNOWN_QUIRKS          "Classic ESP32. Magnet health is re-judged on every read (no boot latch); a fault is logged only after 3 s bad, usually the sensor board lifted out of its cradle by the wires. Settings (level angle, needle gain/dir/mode, level tolerance, servo centre) in flash (Preferences 'scale'); level key carries over from v2.0.x. Boot line shows WHY:<cause> of the last software restart. MiniBarrels BarrelsRFIDs still waits for per-spice scale credits this version never sends: the rack needs its own change. SOLVED not retained."

#define REPO_URL              "https://github.com/Alchemy-Escape-Rooms-Inc/Balancing-Scale"
