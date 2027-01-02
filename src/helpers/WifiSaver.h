#pragma once
// LOCAL ADDITION (not in upstream): automatic power saving of the WiFi connection
// (`wifi.autosave`, WiFi tab of the portal). This file only decides; the hardware side is
// helpers/esp32/WifiSaverService.cpp. No hardware in here; test/test_wifi_saver.
//
// What costs power (Espressif, ESP32-S3 datasheet v2.2 table 5-7 and the ESP-IDF guide
// "Low Power Mode in Wi-Fi Scenarios"):
//   receiver always on            88 mA (20 MHz wide), 91 mA (40 MHz)
//   asleep between the beacons    about 40 mA on average with the processor at 160 MHz
//   sending                       about 340 mA at 20 dBm, 190 mA at 9 dBm, only while it sends
// So sleeping between the beacons ("modem sleep", mode `min`) is what counts; less transmit
// power adds a little. `max` sleep would save 1 to 2 mA more, but loses broadcasts such as the
// "who has this address" questions, after which the node cannot be reached: never used here.
//
// The rule: connection first. Start awake and with full power, then one step at a time, each one
// tested with pings to the router and the access point's confirmations. A step that fails is
// taken back and tried again only after a pause that doubles (1 h to 48 h). Any sign of trouble
// means: awake and full power at once.

#include <stdint.h>
#include <string.h>

namespace WifiSaver {

// What the chip can really do (esp_wifi_set_max_tx_power rounds down to these), quarter dBm.
// Below 8.5 dBm the amplifier hardly draws less (193 mA at 9 dBm, 176 mA at 0 dBm): the end.
static const int8_t kSteps[] = {80, 72, 66, 60, 56, 52, 44, 34};
static const int kStepCount = sizeof(kSteps);

static const uint32_t kTickMs = 10000;
static const uint32_t kSettleMs = 60000;          // after connecting, before the first step
static const uint32_t kPaceMs = 60000;            // between two steps
static const int kApDbm = 20;                     // the usual (in Europe the highest) power of an access point
static const int kTargetDbm = -67;                // as strong the access point should still hear us: fast rates with reserve
static const int kSlackDb = 3;                    // weaker than the target by more than this: step up
// dBm. Beacons come at the slowest rate, readable down to about -93 (6 Mbit/s, datasheet table 6-4):
// 10 dB of reserve to begin sleeping, 6 to go on.
static const int kSleepAbove = -83, kAwakeBelow = -87;
static const uint32_t kHourMs = 3600000UL;

enum Why : uint8_t { NOTHING, CONNECTED, SLEEP, LESS_POWER, MORE_POWER, TEST_SLEEP_FAILED, TEST_POWER_FAILED,
                     FRAMES_LOST, BEACONS_LOST, DISCONNECTED, TOO_WEAK, SWITCHED_ON, SWITCHED_OFF };

struct Probe { uint8_t sent = 0, answered = 0; uint16_t frames = 0, failed = 0; };

// A step that failed is not tried again before `until`; every further failure doubles the pause.
struct Hold {
  uint32_t since = 0, len = 0;
  uint8_t strikes = 0;
  bool active(uint32_t now) const { return len && (uint32_t)(now - since) < len; }
  uint32_t left(uint32_t now) const { return active(now) ? len - (uint32_t)(now - since) : 0; }
  void strike(uint32_t now) {
    if (strikes && !active(now) && (uint32_t)(now - since) > len + 48 * kHourMs) strikes = 0;   // long forgotten
    uint32_t h = strikes >= 6 ? 48 : 1u << strikes;
    if (h > 48) h = 48;
    if (strikes < 6) strikes++;
    since = now; len = h * kHourMs;
  }
  void expire(uint32_t now) { if (len && !active(now)) { since += len; len = 0; } }   // keeps the strikes, survives the wrap of millis()
};

class Policy {
 public:
  // ---- what the hardware side applies ----
  bool sleep() const { return _sleep; }
  int8_t capQdbm() const { return kSteps[_step]; }
  bool wantsProbe() const { return _probing; }    // ping the router now, then call probeDone()

  // The owner's own limit (`wifi.txpower`): never above it.
  void setCeiling(int8_t qdbm) {
    uint8_t t = 0;
    while (t + 1 < kStepCount && kSteps[t] > qdbm) t++;
    if (t == _top) return;
    _top = t;
    if (_step < t) _step = t;
  }

  // ---- for the page ----
  int rssi() const { return _have ? (_ema - 2) / 4 : 0; }
  int lowest() const { return _low_now < _low_before ? _low_now : _low_before; }
  int atAccessPoint() const { return rssi() - (kApDbm - capQdbm() / 4); }
  bool pingUsable() const { return _ping_ok; }
  const Hold& sleepHold() const { return _sleep_hold; }
  const Hold& powerHold() const { return _power_hold; }
  bool settled() const { return _connected && !_probing && _stable; }
  Why takeEvent() { Why w = _event; _event = NOTHING; return w; }

  void connected(uint32_t now) {
    if (_connected) return;
    safe();
    _connected = true; _since = _changed = now; _have = false; _stable = false; _baseline = false;
    _low_now = _low_before = _last = 0; _bucket = now; _win = now; _frames = _failed = 0;
    _event = CONNECTED;
  }

  // `ours`: we asked for it ourselves (settings changed), nobody is to blame.
  void disconnected(uint32_t now, bool ours) {
    if (!_connected) return;
    if (!ours) blame(now);
    safe();
    _connected = false;
    _event = DISCONNECTED;
  }

  void beaconsLost(uint32_t now) {
    if (!_connected || !saving()) return;
    blame(now);
    safe(); _changed = now; _stable = false;
    _event = BEACONS_LOST;
  }

  // Every kTickMs while connected. frames/failed: data frames since the last call, and how many
  // of them the access point did not confirm after all retries. True: sleep or power changed,
  // or a probe is wanted.
  bool tick(uint32_t now, int rssi, uint32_t frames, uint32_t failed) {
    if (!_connected || rssi >= 0) return false;
    if (!_have) { _ema = rssi * 4; _low_now = _low_before = (int8_t)rssi; _have = true; }
    else _ema += rssi - (_ema - 2) / 4;
    if ((uint32_t)(now - _bucket) >= 300000) { _low_before = _low_now; _low_now = (int8_t)rssi; _bucket = now; }
    else if (rssi < _low_now) _low_now = (int8_t)rssi;
    _sleep_hold.expire(now); _power_hold.expire(now);

    if ((uint32_t)(now - _win) >= 300000) { _win = now; _frames = _failed = 0; }
    _frames += frames; _failed += failed;
    if (_probing) return false;

    if (saving() && _failed >= 3 && _failed * 50 > _frames) {   // over 2 % although it retries each frame
      _frames = _failed = 0;
      blame(now); safe(); _changed = now; _stable = false;
      _event = FRAMES_LOST;
      return true;
    }
    // Two weak readings in a row count at once, the average would take a minute to follow.
    const int two = rssi > _last ? rssi : _last;
    _last = (int8_t)rssi;
    const int r = two < this->rssi() ? two : this->rssi();
    if (_sleep && r < kAwakeBelow) { _sleep = false; _changed = now; _stable = false; _event = TOO_WEAK; return true; }
    if (_step > _top && r - (kApDbm - kSteps[_step] / 4) < kTargetDbm - kSlackDb) {   // the signal got weaker: at once
      _step = fit(r); _changed = now; _stable = false; _event = MORE_POWER;
      return true;
    }
    if ((uint32_t)(now - _since) < kSettleMs || (uint32_t)(now - _changed) < kPaceMs) return false;
    if (!_baseline) { start(now, 0); return true; }                          // does the router answer pings at all?
    if (!_sleep && lowest() > kSleepAbove && !_sleep_hold.active(now)) { _sleep = true; start(now, 1); return true; }
    const int floor = _power_hold.active(now) ? _floor : kStepCount - 1;
    if (_step < fit(lowest()) && _step < floor) { _step++; start(now, 2); return true; }
    _stable = true;
    return false;
  }

  // Result of the pings. True: taken back.
  bool probeDone(uint32_t now, const Probe& p) {
    if (!_probing) return false;
    _probing = false; _changed = now;
    if (_trial == 0) {
      _baseline = true;
      _ping_ok = p.sent && p.answered * 10 >= p.sent * 8;
      return false;
    }
    bool bad = p.failed >= 2 || (_ping_ok && p.answered * 10 < p.sent * 8);
    if (!bad) { _event = _trial == 1 ? SLEEP : LESS_POWER; return false; }
    if (_trial == 1) { _sleep = false; _sleep_hold.strike(now); _event = TEST_SLEEP_FAILED; }
    else { _step--; _floor = _step; _power_hold.strike(now); _event = TEST_POWER_FAILED; }
    _stable = false;
    return true;
  }

 private:
  // The lowest power with which the access point should still hear us well.
  int fit(int rssi) const {
    int i = _top;
    while (i + 1 < kStepCount && rssi - (kApDbm - kSteps[i + 1] / 4) >= kTargetDbm) i++;
    return i;
  }
  void safe() { _sleep = false; _step = _top; _probing = false; }
  bool saving() const { return _sleep || _step > _top; }
  void start(uint32_t now, uint8_t trial) { _trial = trial; _probing = true; _changed = now; _stable = false; }
  void blame(uint32_t now) {
    if (_sleep) _sleep_hold.strike(now);
    if (_step > _top) { _floor = _step - 2 > _top ? _step - 2 : _top; _power_hold.strike(now); }
  }

  bool _connected = false, _sleep = false, _probing = false, _have = false, _stable = false, _baseline = false, _ping_ok = false;
  uint8_t _step = 0, _top = 0, _floor = kStepCount - 1, _trial = 0;
  int8_t _low_now = 0, _low_before = 0, _last = 0;
  int _ema = 0;                                   // quarters of a dB
  uint32_t _since = 0, _changed = 0, _bucket = 0, _win = 0, _frames = 0, _failed = 0;
  Hold _sleep_hold, _power_hold;
  Why _event = NOTHING;
};

// ---- the numbers of the page ----
// Current of the WiFi part alone, at the chip's 3.3 V, in hundredths of a mA.

// While sending: table 5-7 of the datasheet (21, 18.5 dBm) and its Bluetooth rows (9, 0 dBm),
// which use the same amplifier. Straight lines between them.
inline int txMilliamps(int qdbm) {
  static const int16_t at[][2] = {{0, 176}, {36, 193}, {74, 283}, {84, 340}};
  if (qdbm <= 0) return at[0][1];
  for (int i = 1; i < 4; i++)
    if (qdbm <= at[i][0]) return at[i - 1][1] + (at[i][1] - at[i - 1][1]) * (qdbm - at[i - 1][0]) / (at[i][0] - at[i - 1][0]);
  return at[3][1];
}
static const int kRx20 = 88, kRx40 = 91;          // mA, receiver on, processor idle
static const int kFloor = 38;                     // mA that stay with the radio asleep (processor at 160 MHz)

// Share of the time the radio is on while it sleeps between the beacons and nothing else happens.
// Measured on a Heltec V3, 2027-01-02, access point with 10 beacons a second, all to be heard: 18.5 %
// with 1 % of it from own traffic. Espressif's 2.3 mA (4.6 %) is from a shielded box without broadcasts.
static const uint32_t kSleepPpm = 175000;

// on_ppm, tx_ppm: share of the time the radio was on / sending, in millionths.
inline uint32_t wifiCentiAmps(uint32_t on_ppm, uint32_t tx_ppm, int qdbm, bool wide) {
  const int rx = wide ? kRx40 : kRx20;
  return (uint32_t)(((uint64_t)on_ppm * (rx - kFloor) + (uint64_t)tx_ppm * (txMilliamps(qdbm) - rx)) / 10000);
}

}  // namespace WifiSaver
