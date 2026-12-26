// PCA9535 pins as Arduino pins IO_EXPANDER + 0..15. pinMode/digitalWrite/digitalRead are weak aliases in the ESP32
// Arduino core, so these definitions replace them; real GPIOs go on to the core. RadioLib resets the LR2021 this way.
#include <Arduino.h>
#include <Wire.h>

extern "C" {
void __pinMode(uint8_t pin, uint8_t mode);
void __digitalWrite(uint8_t pin, uint8_t val);
int __digitalRead(uint8_t pin);
}

static uint8_t s_out[2] = {0xFF, 0xFF};   // power-on state of the chip: outputs high,
static uint8_t s_dir[2] = {0xFF, 0xFF};   // all pins inputs
static bool s_synced = false;

static bool wr(uint8_t reg, uint8_t val) {
  for (int i = 0; i < 3; i++) {
    Wire.beginTransmission(IO_EXPANDER_I2C_ADDR);
    Wire.write(reg);
    Wire.write(val);
    if (Wire.endTransmission() == 0) return true;
    delayMicroseconds(200);
  }
  return false;
}

static bool rd(uint8_t reg, uint8_t& val) {
  Wire.beginTransmission(IO_EXPANDER_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)IO_EXPANDER_I2C_ADDR, (uint8_t)1) < 1) return false;
  val = Wire.read();
  return true;
}

static void syncState() {   // the expander keeps its state over an ESP32 reset
  if (s_synced) return;
  uint8_t o0, o1, d0, d1;
  if (rd(2, o0) && rd(3, o1) && rd(6, d0) && rd(7, d1)) {
    s_out[0] = o0; s_out[1] = o1; s_dir[0] = d0; s_dir[1] = d1;
    s_synced = true;
  }
}

static bool isExp(uint8_t pin) { return pin >= IO_EXPANDER && pin < IO_EXPANDER + 16; }

extern "C" void pinMode(uint8_t pin, uint8_t mode) {
  if (!isExp(pin)) { __pinMode(pin, mode); return; }
  syncState();
  uint8_t n = pin - IO_EXPANDER, port = n >> 3, bit = 1 << (n & 7);
  if (mode == OUTPUT) s_dir[port] &= ~bit; else s_dir[port] |= bit;
  wr(6 + port, s_dir[port]);
}

extern "C" void digitalWrite(uint8_t pin, uint8_t val) {
  if (!isExp(pin)) { __digitalWrite(pin, val); return; }
  syncState();
  uint8_t n = pin - IO_EXPANDER, port = n >> 3, bit = 1 << (n & 7);
  if (val) s_out[port] |= bit; else s_out[port] &= ~bit;
  wr(2 + port, s_out[port]);
}

extern "C" int digitalRead(uint8_t pin) {
  if (!isExp(pin)) return __digitalRead(pin);
  uint8_t n = pin - IO_EXPANDER, v = 0;
  return rd(n >> 3, v) ? (v >> (n & 7)) & 1 : 0;
}
