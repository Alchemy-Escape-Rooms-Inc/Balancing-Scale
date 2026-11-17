// ============================================================
// MANIFEST.h â€” WatchTower Device Manifest
// This file is parsed by sync_manifests.py for the WatchTower dashboard.
// Keep all values as #define strings unless noted otherwise.
// ============================================================

#define DEVICE_NAME           "BalancingScale"
#define FIRMWARE_VERSION      "2.0.0"
#define BOARD_TYPE            "ESP32 (classic ESP32-D0WD-V3, CP210x USB bridge)"
#define ROOM                  "MermaidsTale"
#define DESCRIPTION           "Real tipping balance (card A68): AS5600 angle sensor at the pivot sees the beam level; two load-cell bars under the post (one HX711) weigh both pans. Level and steady 2 s -> spice grams = total/2 -> matched to the nearest of 5 spice targets. Servo needle shows yay/nay/mid. SOLVED on /status when all 5 spices matched (M3 forwards MermaidsTale/ScaleSolved)."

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
#define PUBLISH_TOPICS        "MermaidsTale/BalancingScale/status, MermaidsTale/BalancingScale/log, MermaidsTale/BalancingScale/message/servo, MermaidsTale/BalancingScale/message/ServoState, MermaidsTale/BalancingScale/message/Spice, MermaidsTale/BalancingScale/message/SuccessCount, MermaidsTale/BalancingScale/message/debug, MermaidsTale/BalancingScale/system/servo, MermaidsTale/BalancingScale/system/Spice/weight, MermaidsTale/BalancingScale/system/Coins/weight, MermaidsTale/BalancingScale/{Yeast|SugarCane|Vanilla|Molasses|Cloves}"
#define SUPPORTED_COMMANDS    "PING, STATUS (reply ... | Tilt | W | Magnet | HX711 | Cal | Level | Matched | IP:x.x.x.x | OTA:3232 | RSSI | UPxs), RESET, PUZZLE_RESET, SOLVE, TARE, CAL:<grams>, LEVEL_ZERO, LEARN:<Spice>, TARGETS, SCALE_DEBUG:<sec>, SERVO_TEST:<deg>, SERVO_US:<us>. HALTCOIN/HALTSPICE/REBOOTCOIN/REBOOTSPICE/RFIDDIAG removed (logged as removed)."

// Hardware
#define PIN_CONFIG            "HX711 DT=13 SCK=12, AS5600 SDA=21 SCL=22 (0x36), SERVO=14. Proven by A68_PinFinder 2026-11-16."
#define COMPONENTS            "2x bar load cell in parallel + 1x HX711, 1x AS5600 + diametric magnet on the pivot, 1x indicator servo"
#define KNOWN_QUIRKS          "Classic ESP32. GPIO12 (strapping) carries HX711 SCK; board boots fine with it (tested). Calibration (tare, counts/g, level angle, 5 spice targets) lives in flash (Preferences 'scale'). Automatic tare at boot/PUZZLE_RESET skips if >30 g on the pans. A match needs a fresh balance after boot/PUZZLE_RESET. Spice targets default to 60 g per point until LEARN:<Spice> sets the real ones. SOLVED not retained."

#define REPO_URL              "https://github.com/Alchemy-Escape-Rooms-Inc/Balancing-Scale"
