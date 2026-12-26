#pragma once

// Home Assistant access, status LED and screen settings (LOCAL ADDITION, not in
// upstream). Enabled by -D WITH_HOME_ASSISTANT=1 (needs WITH_STATISTICS). The parts:
//   src/helpers/HomeSettings.h              this file: settings and LED patterns, pure logic
//   src/helpers/esp32/HomeService.h/.cpp    storage, CLI, HTTP route /api/home, mDNS
//   homeassistant/custom_components/        the integration that runs in Home Assistant
//   webui/statistics.js                     the "Smart home" view
// Hooks in upstream files: grep -rn "WITH_HOME_ASSISTANT\|HomeService" src examples variants
//
// The settings live in a file of their own (/home.cfg), so upstream's preference
// files stay untouched. Hardware-free, host-tested in test/test_home_settings.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace Home {

enum Led : uint8_t { LED_OFF, LED_TX, LED_RX, LED_ACTIVITY, LED_HEARTBEAT, LED_PROBLEM, kLedModes };
enum Screen : uint8_t { SCREEN_AUTO, SCREEN_ON, SCREEN_OFF, kScreenModes };   // auto = `display.timeout`

static const char* const LED_NAMES[kLedModes] = {"off", "tx", "rx", "activity", "heartbeat", "problem"};
static const char* const SCREEN_NAMES[kScreenModes] = {"auto", "on", "off"};
static const char* const FLASH_NAMES[2] = {"normal", "short"};

static const int kKeyLen = 20;          // characters out of 32: 100 random bits

struct Settings {
  uint8_t led = LED_OFF;
  uint8_t led_short = 0;                // short flashes look dimmer; the LED itself has no brightness
  uint8_t screen = SCREEN_AUTO;
  uint8_t brightness = 100;             // of the screen, 1..100 %
  char key[kKeyLen + 1] = {0};          // empty = no access for Home Assistant
};

inline int indexOf(const char* const* names, int n, const char* value) {
  for (int i = 0; i < n; i++) if (strcmp(names[i], value) == 0) return i;
  return -1;
}

// What Home Assistant may change: exactly these. False: unknown name or bad value,
// s is then unchanged.
inline bool set(Settings& s, const char* name, const char* value) {
  int i;
  if (strcmp(name, "led") == 0) {
    if ((i = indexOf(LED_NAMES, kLedModes, value)) < 0) return false;
    s.led = (uint8_t)i;
  } else if (strcmp(name, "led.flash") == 0) {
    if ((i = indexOf(FLASH_NAMES, 2, value)) < 0) return false;
    s.led_short = (uint8_t)i;
  } else if (strcmp(name, "display.mode") == 0) {
    if ((i = indexOf(SCREEN_NAMES, kScreenModes, value)) < 0) return false;
    s.screen = (uint8_t)i;
  } else if (strcmp(name, "display.brightness") == 0) {
    char* end;
    if (*value < '0' || *value > '9') return false;
    const long v = strtol(value, &end, 10);
    if (*end || v < 1 || v > 100) return false;
    s.brightness = (uint8_t)v;
  } else {
    return false;
  }
  return true;
}

// Key from random bytes; no characters that are easily mixed up.
inline void makeKey(char out[kKeyLen + 1], const uint8_t random[kKeyLen]) {
  static const char abc[] = "abcdefghijkmnpqrstuvwxyz23456789";
  for (int i = 0; i < kKeyLen; i++) out[i] = abc[random[i] & 31];
  out[kKeyLen] = 0;
}

inline bool validKey(const char* key) {
  if (strlen(key) != (size_t)kKeyLen) return false;
  for (const char* p = key; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) return false;
  return true;
}

// Compares in full, so the time taken says nothing about the key.
inline bool keyMatches(const Settings& s, const char* given) {
  if (!s.key[0] || strlen(given) != (size_t)kKeyLen) return false;
  uint8_t diff = 0;
  for (int i = 0; i < kKeyLen; i++) diff |= (uint8_t)(s.key[i] ^ given[i]);
  return diff == 0;
}

// File: one "name=value" per line. Unknown lines and bad values are skipped.
inline size_t save(const Settings& s, char* out, size_t size) {
  const int n = snprintf(out, size, "led=%s\nled.flash=%s\ndisplay.mode=%s\ndisplay.brightness=%u\nkey=%s\nend=1\n",
                         LED_NAMES[s.led], FLASH_NAMES[s.led_short], SCREEN_NAMES[s.screen], s.brightness, s.key);
  return n < 0 || (size_t)n >= size ? 0 : (size_t)n;
}

// False: not a complete file. Changes text.
inline bool load(Settings& s, char* text) {
  bool complete = false;
  for (char* line = text; line && *line;) {
    char* next = strchr(line, '\n');
    if (next) *next++ = 0;
    char* v = strchr(line, '=');
    if (v) {
      *v++ = 0;
      if (strcmp(line, "end") == 0) complete = true;
      else if (strcmp(line, "key") == 0) { if (validKey(v)) strcpy(s.key, v); }
      else set(s, line, v);
    }
    line = next;
  }
  return complete;
}

// When the status LED is lit. Ask level() in every round of the main loop.
class StatusLed {
  static const uint32_t kShortMs = 25, kNormalMs = 150, kHeartbeatMs = 5000, kProblemMs = 1000, kIdentifyMs = 10000;
  uint32_t _tx_at = 0, _rx_at = 0, _id_at = 0, _received = 0;
  bool _tx = false, _rx = false, _id = false, _sending = false, _counted = false;

  static bool within(bool& active, uint32_t since, uint32_t now, uint32_t ms) {
    if (active && now - since >= ms) active = false;
    return active;
  }
public:
  void identify(uint32_t now) { _id = true; _id_at = now; }

  // sending: a packet is on the air now. received: running total of the radio.
  bool level(uint32_t now, const Settings& s, bool sending, uint32_t received, bool problem) {
    if (sending && !_sending) { _tx = true; _tx_at = now; }
    _sending = sending;
    if (_counted && received != _received) { _rx = true; _rx_at = now; }
    _received = received; _counted = true;

    const uint32_t ms = s.led_short ? kShortMs : kNormalMs;
    const bool tx = within(_tx, _tx_at, now, ms) || (sending && !s.led_short);   // both always run,
    const bool rx = within(_rx, _rx_at, now, ms);                                // so nothing old shows up later
    if (within(_id, _id_at, now, kIdentifyMs)) return (now - _id_at) % 200 < 100;
    switch (s.led) {
      case LED_TX: return tx;
      case LED_RX: return rx;
      case LED_ACTIVITY: return tx || rx;
      case LED_HEARTBEAT: return now % kHeartbeatMs < ms;
      case LED_PROBLEM: return problem && now % kProblemMs < ms;
      default: return false;
    }
  }
};

}  // namespace Home
