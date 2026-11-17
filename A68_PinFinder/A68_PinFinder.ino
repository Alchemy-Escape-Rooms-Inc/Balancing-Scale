// A68 Balancing Scale - PIN FINDER v1 (bench test only, not game firmware)
// Regular ESP32. No libraries needed. Serial 115200.
// Finds: which of GPIO12/13 is HX711 DT vs SCK, and AS5600 on 21/22 (either order).
// Then sweeps the needle servo on GPIO14 so you can see it move.
// Repeats every ~10 s. Does not use WiFi or MQTT (temporary bench tool; the v2
// game firmware restores WiFi, MQTT and ArduinoOTA).

#include <Wire.h>

const int HX_A = 12, HX_B = 13;
const int I2C_A = 21, I2C_B = 22;
const int SERVO_PIN = 14;
const uint8_t AS5600_ADDR = 0x36;

// Bit-banged HX711 read. Returns true and fills val if the chip answered.
bool hxRead(int dt, int sck, long &val) {
  pinMode(sck, OUTPUT); digitalWrite(sck, LOW);
  pinMode(dt, INPUT);
  unsigned long t0 = millis();
  while (digitalRead(dt) == HIGH) {            // HX711 pulls DT low when a reading is ready
    if (millis() - t0 > 600) return false;
    delay(1);
  }
  long v = 0;
  noInterrupts();
  for (int i = 0; i < 24; i++) {
    digitalWrite(sck, HIGH); delayMicroseconds(2);
    v = (v << 1) | digitalRead(dt);
    digitalWrite(sck, LOW); delayMicroseconds(2);
  }
  digitalWrite(sck, HIGH); delayMicroseconds(2);  // 25th pulse = channel A, gain 128
  digitalWrite(sck, LOW);
  interrupts();
  if (v & 0x800000) v |= 0xFF000000;            // sign-extend 24-bit
  val = v;
  return true;
}

void probeHX(int dt, int sck) {
  int ok = 0; long r[5];
  for (int i = 0; i < 5; i++) { if (hxRead(dt, sck, r[ok])) ok++; delay(20); }
  pinMode(dt, INPUT); pinMode(sck, INPUT);
  Serial.printf("  HX711 try DT=%d SCK=%d : %d/5 readings", dt, sck, ok);
  for (int i = 0; i < ok; i++) Serial.printf(" %ld", r[i]);
  bool stuck = ok > 0 && (r[0] == -1 || r[0] == 0);
  Serial.println(ok >= 4 && !stuck ? "  <== FOUND" : "");
}

void probeI2C(int sda, int scl) {
  Wire.begin(sda, scl, 100000);
  Wire.beginTransmission(AS5600_ADDR);
  bool found = (Wire.endTransmission() == 0);
  Serial.printf("  AS5600 try SDA=%d SCL=%d : %s", sda, scl, found ? "answered" : "no answer");
  if (found) {
    Wire.beginTransmission(AS5600_ADDR); Wire.write(0x0C); Wire.endTransmission(false);
    Wire.requestFrom(AS5600_ADDR, (uint8_t)2);
    uint16_t raw = ((Wire.read() & 0x0F) << 8) | Wire.read();
    Wire.beginTransmission(AS5600_ADDR); Wire.write(0x0B); Wire.endTransmission(false);
    Wire.requestFrom(AS5600_ADDR, (uint8_t)1);
    uint8_t st = Wire.read();
    Serial.printf(", angle raw=%u (%.1f deg), magnet %s  <== FOUND", raw, raw * 360.0 / 4096,
                  (st & 0x20) ? "OK" : (st & 0x10) ? "TOO WEAK/FAR" : (st & 0x08) ? "TOO STRONG/CLOSE" : "NOT DETECTED");
  }
  Serial.println();
  Wire.end();
}

void servoPulse(int us, int ms) {                 // ~50 Hz pulses, bit-banged, time-limited
  for (int t = 0; t < ms; t += 20) {
    digitalWrite(SERVO_PIN, HIGH); delayMicroseconds(us);
    digitalWrite(SERVO_PIN, LOW);  delay(20 - us / 1000);
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  pinMode(SERVO_PIN, OUTPUT); digitalWrite(SERVO_PIN, LOW);
  Serial.println("\n=== A68 PIN FINDER v1 (regular ESP32) - booted OK ===");
}

void loop() {
  Serial.println("--- probe ---");
  probeHX(HX_A, HX_B);
  probeHX(HX_B, HX_A);
  probeI2C(I2C_A, I2C_B);
  probeI2C(I2C_B, I2C_A);
  Serial.println("  NEEDLE on GPIO14: centre, left, right, centre");
  servoPulse(1500, 1000); servoPulse(1200, 1000); servoPulse(1800, 1000); servoPulse(1500, 1000);
  delay(5000);
}
