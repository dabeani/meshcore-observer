// LOCAL ADDITION (not in upstream), see WifiSaverService.h.
#if defined(WITH_WIFI_SAVER) && defined(ESP_PLATFORM)
#include "WifiSaverService.h"
#include "../WifiSaver.h"
#include "WebConfigServer.h"

#include <ESPAsyncWebServer.h>
#include <FS.h>
#include <WiFi.h>
#include <atomic>
#include <esp_event.h>
#include <esp_private/wifi.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <lwip/inet_chksum.h>
#include <lwip/prot/icmp.h>
#include <lwip/prot/ip4.h>
#include <lwip/sockets.h>
#include <mutex>
#include <time.h>

// ---- how long is the radio really on? ----
// The WiFi driver switches the radio part off and on through these two functions, also for every
// nap between two beacons. The linker leads them here (-Wl,--wrap, see the variant's platformio.ini).
static portMUX_TYPE s_phy_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_phy_since = 0;          // 0 = off
static uint64_t s_phy_on_us = 0;
static uint32_t s_phy_wakes = 0;
extern "C" {
void __real_esp_phy_enable(void);
void __real_esp_phy_disable(void);
void __wrap_esp_phy_enable(void) {
  __real_esp_phy_enable();
  const int64_t t = esp_timer_get_time();
  portENTER_CRITICAL_SAFE(&s_phy_mux);
  if (!s_phy_since) { s_phy_since = t; s_phy_wakes++; }
  portEXIT_CRITICAL_SAFE(&s_phy_mux);
}
void __wrap_esp_phy_disable(void) {
  __real_esp_phy_disable();
  const int64_t t = esp_timer_get_time();
  portENTER_CRITICAL_SAFE(&s_phy_mux);
  if (s_phy_since) { s_phy_on_us += (uint64_t)(t - s_phy_since); s_phy_since = 0; }
  portEXIT_CRITICAL_SAFE(&s_phy_mux);
}
}

namespace WifiSaverService {
using namespace WifiSaver;

static const char* const FILE_NAME = "/wifi.autosave";
static fs::FS* s_fs = NULL;
static std::atomic<bool> s_on{false}, s_switched{false};
static std::atomic<bool> s_sleep{false}, s_awake_now{true};
static std::atomic<int8_t> s_cap{80}, s_ceiling{80};
static std::atomic<uint32_t> s_busy_at{0};

// From the WiFi driver's task.
static std::atomic<uint32_t> s_frames{0}, s_failed{0}, s_tx_us{0}, s_active_ms{0}, s_last_ms{0};
static std::atomic<uint8_t> s_ev_connected{0}, s_ev_lost{0}, s_ev_beacon{0}, s_ev_reason{0};

// Everything below: under s_lock (MQTT task writes, web and main task read).
static std::mutex s_lock;
static Policy s_policy;
static uint32_t s_since = 0, s_tick = 0, s_drops = 0, s_beacons = 0;
static uint64_t s_mark_on = 0;
static uint32_t s_mark_frames = 0, s_mark_failed = 0, s_mark_tx = 0, s_mark_active = 0, s_mark_wakes = 0;
static int64_t s_mark_t = 0;
struct Slice { uint32_t us, on_us, tx_us, active_ms; uint16_t frames, failed, wakes; };
static const int kSlices = 30;           // of 10 s: the page shows the last five minutes
static Slice s_slices[kSlices];
static uint8_t s_slice = 0;
static uint64_t s_saved_uas = 0;         // micro-ampere seconds since it was switched on
static uint64_t s_all_us = 0, s_all_on_us = 0;
struct Entry { uint32_t t; uint8_t why; int8_t qdbm; bool sleep; int8_t rssi; };
static const int kLog = 8;
static Entry s_log[kLog];
static uint8_t s_log_n = 0;

static void txDone(uint8_t, uint8_t*, uint16_t* len, bool ok) {
  const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
  s_frames.fetch_add(1, std::memory_order_relaxed);
  if (!ok) s_failed.fetch_add(1, std::memory_order_relaxed);
  // Time on the air: about 24 Mbit/s plus what every frame costs extra. The driver does not tell its rate.
  s_tx_us.fetch_add(200 + (len ? *len / 3 : 0), std::memory_order_relaxed);
  // The driver stays awake for some 50 ms after a frame: what sleeping would cost on top of the beacons.
  const uint32_t gap = now - s_last_ms.exchange(now, std::memory_order_relaxed);
  s_active_ms.fetch_add(gap < 50 ? gap : 50, std::memory_order_relaxed);
}

static void onBeaconTimeout(void*, esp_event_base_t, int32_t, void*) { s_ev_beacon++; }

static uint64_t phyOn(uint32_t* wakes) {
  const int64_t t = esp_timer_get_time();
  portENTER_CRITICAL(&s_phy_mux);
  const uint64_t us = s_phy_on_us + (s_phy_since ? (uint64_t)(t - s_phy_since) : 0);
  *wakes = s_phy_wakes;
  portEXIT_CRITICAL(&s_phy_mux);
  return us;
}

static void note(Why why) {
  if (why == NOTHING) return;
  s_log[s_log_n % kLog] = {(uint32_t)time(NULL), (uint8_t)why, s_cap.load(), s_sleep.load(), (int8_t)s_policy.rssi()};
  s_log_n = s_log_n + 1 >= 2 * kLog ? kLog : s_log_n + 1;
}

// ---- pings to the router ----
static int s_sock = -1;
static uint8_t s_ping_n = 0;
static uint16_t s_answers = 0;           // bits, one per ping: an answer counts once
static uint32_t s_ping_at = 0, s_probe_frames = 0, s_probe_failed = 0;
static const int kPings = 10;
static const uint16_t kPingId = 0x5356;

static void pingStop() { if (s_sock >= 0) { close(s_sock); s_sock = -1; } }

// True when the test is over.
static bool pingStep(uint32_t now, Probe& out) {
  if (s_sock < 0) {
    s_ping_n = 0; s_answers = 0; s_ping_at = now - 500;
    s_probe_frames = s_frames; s_probe_failed = s_failed;
    s_sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (s_sock < 0) { out = Probe(); return true; }
  }
  uint8_t buf[96];
  int n;
  while ((n = recv(s_sock, buf, sizeof(buf), MSG_DONTWAIT)) > 0) {
    const int ihl = (buf[0] & 15) * 4;
    if (n < ihl + (int)sizeof(icmp_echo_hdr)) continue;
    icmp_echo_hdr h;
    memcpy(&h, buf + ihl, sizeof(h));
    const uint16_t seq = ntohs(h.seqno);
    if (h.type == ICMP_ER && h.id == htons(kPingId) && seq < kPings) s_answers |= 1u << seq;
  }
  const bool all = s_ping_n == kPings;
  if (!all && (uint32_t)(now - s_ping_at) >= 500) {
    uint8_t pkt[sizeof(icmp_echo_hdr) + 24] = {0};
    icmp_echo_hdr h;
    memset(&h, 0, sizeof(h));
    h.type = ICMP_ECHO; h.id = htons(kPingId); h.seqno = htons(s_ping_n);
    memcpy(pkt, &h, sizeof(h));
    h.chksum = inet_chksum(pkt, sizeof(pkt));
    memcpy(pkt, &h, sizeof(h));
    sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET; to.sin_addr.s_addr = (uint32_t)WiFi.gatewayIP();
    sendto(s_sock, pkt, sizeof(pkt), MSG_DONTWAIT, (sockaddr*)&to, sizeof(to));
    s_ping_n++; s_ping_at = now;
  }
  if (!all || (s_answers != (1u << kPings) - 1 && (uint32_t)(now - s_ping_at) < 2000)) return false;
  out.sent = kPings; out.answered = (uint8_t)__builtin_popcount(s_answers);
  out.frames = (uint16_t)(s_frames - s_probe_frames); out.failed = (uint16_t)(s_failed - s_probe_failed);
  pingStop();
  return true;
}

// ---- the switch ----
void begin(fs::FS* fs) {
  s_fs = fs;
  if (!fs || !fs->exists(FILE_NAME)) return;
  File f = fs->open(FILE_NAME, "r");
  if (!f) return;
  s_on = f.read() == '1';
  f.close();
}
bool enabled() { return s_on; }
bool setEnabled(bool on) {
  if (!s_fs) return false;
  File f = s_fs->open(FILE_NAME, "w", true);
  if (!f) return false;
  const bool ok = f.write(on ? '1' : '0') == 1;
  f.close();
  if (ok && s_on.exchange(on) != on) s_switched = true;
  return ok;
}

int psMode(int stored) { return !s_on ? stored : s_awake_now ? (int)WIFI_PS_NONE : (int)WIFI_PS_MIN_MODEM; }
int8_t capPower(int8_t requested) {
  s_ceiling = requested;
  const int8_t cap = s_cap;
  return s_on && cap < requested ? cap : requested;
}

// ---- connection ----
void onStarted() {
  static bool narrowed = false;
  if (s_on != narrowed && esp_wifi_set_bandwidth(WIFI_IF_STA, s_on ? WIFI_BW_HT20 : WIFI_BW_HT40) == ESP_OK) narrowed = s_on;   // 20 MHz: 3 mA less and hears 2.6 dB more
  static bool registered = false;
  if (!registered) registered = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_BEACON_TIMEOUT, onBeaconTimeout, NULL) == ESP_OK;
}
void onConnected() { s_ev_connected++; }
// Full power and awake before the driver tries again; the policy learns of it in tick().
void onDisconnected(uint8_t reason) {
  s_sleep = false; s_awake_now = true; s_cap = kSteps[0];
  s_ev_reason = reason; s_ev_lost++;
  onStarted();
}
void busy() { const uint32_t n = millis(); s_busy_at = n ? n : 1; }

static void mark() {
  s_mark_on = phyOn(&s_mark_wakes); s_mark_t = esp_timer_get_time();
  s_mark_frames = s_frames; s_mark_failed = s_failed; s_mark_tx = s_tx_us; s_mark_active = s_active_ms;
}

static void slice() {
  const uint64_t on0 = s_mark_on; const int64_t t0 = s_mark_t;
  const uint32_t f0 = s_mark_frames, x0 = s_mark_failed, u0 = s_mark_tx, a0 = s_mark_active, w0 = s_mark_wakes;
  mark();
  Slice& s = s_slices[s_slice];
  s_slice = (s_slice + 1) % kSlices;
  s.us = (uint32_t)(s_mark_t - t0); s.on_us = (uint32_t)(s_mark_on - on0);
  if (s.on_us > s.us) s.on_us = s.us;
  s.tx_us = s_mark_tx - u0; s.active_ms = s_mark_active - a0;
  s.frames = (uint16_t)(s_mark_frames - f0); s.failed = (uint16_t)(s_mark_failed - x0); s.wakes = (uint16_t)(s_mark_wakes - w0);
}

static bool wide() {
  uint8_t bw = WIFI_BW_HT20;
  return esp_wifi_internal_get_negotiated_bandwidth(WIFI_IF_STA, 0, &bw) == ESP_OK && bw == WIFI_BW_HT40;
}

// Current with everything as it is, and as it was before: always awake, full power.
static void amps(uint64_t us, uint64_t on, uint64_t tx, uint32_t* now_c, uint32_t* full_c) {
  if (!us) { *now_c = *full_c = 0; return; }
  const bool w = wide();
  const uint32_t on_ppm = (uint32_t)(on * 1000000ULL / us), tx_ppm = (uint32_t)(tx * 1000000ULL / us);
  const int8_t ceil = s_ceiling, cap = s_on && s_cap < ceil ? s_cap.load() : ceil;
  *now_c = wifiCentiAmps(on_ppm, tx_ppm, cap, w);
  *full_c = wifiCentiAmps(1000000, tx_ppm, ceil, w);
}

bool tick(uint32_t now, bool connected) {
  static bool was = false, cb = false;
  bool apply = false;
  if (!cb && connected) cb = esp_wifi_set_tx_done_cb(txDone) == ESP_OK;
  const bool sta = WiFi.getMode() == WIFI_MODE_STA;   // with an access point of our own there is no sleep

  std::lock_guard<std::mutex> lock(s_lock);
  if (s_switched.exchange(false)) {
    pingStop();
    s_policy = Policy();
    s_sleep = false; s_cap = kSteps[0];
    memset(s_slices, 0, sizeof(s_slices)); mark(); s_tick = now;   // the five minutes begin again
    s_saved_uas = s_all_us = s_all_on_us = 0; s_drops = s_beacons = 0; s_since = now; was = false;
    note(s_on ? SWITCHED_ON : SWITCHED_OFF);
    apply = true;
  }
  if (!s_mark_t) { mark(); s_since = s_tick = now; }
  if (s_ev_lost.exchange(0)) {
    if (was) { s_drops++; pingStop(); s_policy.disconnected(now, s_ev_reason == WIFI_REASON_ASSOC_LEAVE); note(s_policy.takeEvent()); }
    was = false;
  }
  s_ev_connected = 0;
  s_policy.setCeiling(s_ceiling);
  if (s_on && connected && sta && !was) { s_policy.connected(now); note(s_policy.takeEvent()); was = true; }
  if (s_ev_beacon.exchange(0)) {
    s_beacons++;
    if (was) { s_policy.beaconsLost(now); note(s_policy.takeEvent()); }
  }

  if (s_on && was && s_policy.wantsProbe()) {
    Probe p;
    if (pingStep(now, p)) s_policy.probeDone(now, p);
  } else if (s_sock >= 0) pingStop();

  if ((uint32_t)(now - s_tick) >= kTickMs) {
    s_tick = now;
    const uint32_t f = s_mark_frames, x = s_mark_failed;
    slice();
    const Slice& s = s_slices[(s_slice + kSlices - 1) % kSlices];
    if (connected) {
      s_all_us += s.us; s_all_on_us += s.on_us;
      uint32_t c, full;
      amps(s.us, s.on_us, s.tx_us, &c, &full);
      if (s_on && full > c) s_saved_uas += (uint64_t)(full - c) * 10 * (s.us / 1000) / 1000;
    }
    if (s_on && was) s_policy.tick(now, WiFi.RSSI(), s_mark_frames - f, s_mark_failed - x);
    wifi_ps_type_t ps;                                // somebody else (`set wifi.powersave`) may have changed it
    if (s_on && connected && esp_wifi_get_ps(&ps) == ESP_OK && ps != psMode(0)) apply = true;
  }

  if (s_on && was) {
    const uint32_t b = s_busy_at;
    const bool stay = b && (uint32_t)(now - b) < 15000;
    if (b && !stay) s_busy_at = 0;
    const bool awake = !s_policy.sleep() || stay;
    if (s_policy.capQdbm() != s_cap || awake != s_awake_now) apply = true;
    s_cap = s_policy.capQdbm(); s_sleep = s_policy.sleep(); s_awake_now = awake;
    note(s_policy.takeEvent());
  }
  return apply;
}

// ---- for the owner ----
struct View { uint64_t us = 0, on = 0, tx = 0, active = 0; uint32_t frames = 0, failed = 0, wakes = 0, now_c = 0, full_c = 0, could_c = 0; };
static View view() {
  View v;
  for (const Slice& s : s_slices) { v.us += s.us; v.on += s.on_us; v.tx += s.tx_us; v.active += s.active_ms; v.frames += s.frames; v.failed += s.failed; v.wakes += s.wakes; }
  amps(v.us, v.on, v.tx, &v.now_c, &v.full_c);
  if (v.us) {
    // Switched off: what it would be. Beacons plus the time the traffic keeps it awake, at the same power.
    uint32_t ppm = kSleepPpm + (uint32_t)(v.active * 1000ULL * 1000000ULL / v.us);
    if (ppm > 1000000) ppm = 1000000;
    v.could_c = wifiCentiAmps(ppm, (uint32_t)(v.tx * 1000000ULL / v.us), s_ceiling, false);
  }
  return v;
}

int format(char* out, size_t max) {
  std::lock_guard<std::mutex> lock(s_lock);
  const View v = view();
  const unsigned on10 = v.us ? (unsigned)(v.on * 1000 / v.us) : 0;
  const int8_t ceil = s_ceiling, cap = s_on && s_cap < ceil ? s_cap.load() : ceil;
  return snprintf(out, max, "%s, receiver on %u.%u %% of the time, sends with up to %d.%d dBm, WiFi about %lu mA (always on: %lu)",
                  s_on ? "on" : "off", on10 / 10, on10 % 10, cap / 4, cap % 4 * 25 / 10,
                  (unsigned long)((v.now_c + 50) / 100), (unsigned long)((v.full_c + 50) / 100));
}

int json(char* out, size_t max) {
  std::lock_guard<std::mutex> lock(s_lock);
  const uint32_t now = millis();
  const View v = view();
  const bool up = WiFi.status() == WL_CONNECTED;
  const int8_t ceil = s_ceiling, cap = s_on && s_cap < ceil ? s_cap.load() : ceil;
  const int rssi = up ? WiFi.RSSI() : 0;
  int n = snprintf(out, max,
      "{\"on\":%s,\"up\":%s,\"sleep\":%s,\"settled\":%s,\"testing\":%s,\"rssi\":%d,\"at_ap\":%d,\"qdbm\":%d,\"max_qdbm\":%d,\"width\":%d,"
      "\"radio_ppm\":%lu,\"wakes\":%lu,\"window_s\":%lu,\"frames\":%lu,\"failed\":%lu,\"ping\":%s,"
      "\"ma\":%lu,\"ma_full\":%lu,\"ma_could\":%lu,\"saved_uah\":%lu,\"since_s\":%lu,\"all_ppm\":%lu,\"drops\":%lu,\"beacons\":%lu,"
      "\"hold_sleep_s\":%lu,\"hold_power_s\":%lu,\"now\":%lu,\"log\":[",
      s_on ? "true" : "false", up ? "true" : "false", s_sleep ? "true" : "false", s_policy.settled() ? "true" : "false",
      s_policy.wantsProbe() ? "true" : "false", rssi, rssi - (kApDbm - cap / 4), cap, ceil, wide() ? 40 : 20,
      (unsigned long)(v.us ? v.on * 1000000ULL / v.us : 0), (unsigned long)v.wakes, (unsigned long)(v.us / 1000000),
      (unsigned long)v.frames, (unsigned long)v.failed, s_policy.pingUsable() ? "true" : "false",
      (unsigned long)v.now_c, (unsigned long)v.full_c, (unsigned long)v.could_c, (unsigned long)(s_saved_uas / 3600),
      (unsigned long)((uint32_t)(now - s_since) / 1000), (unsigned long)(s_all_us ? s_all_on_us * 1000000ULL / s_all_us : 0),
      (unsigned long)s_drops, (unsigned long)s_beacons,
      (unsigned long)(s_policy.sleepHold().left(now) / 1000), (unsigned long)(s_policy.powerHold().left(now) / 1000), (unsigned long)time(NULL));
  const int have = s_log_n < kLog ? s_log_n : kLog;
  for (int i = 0; i < have && n > 0 && (size_t)n + 48 < max; i++) {   // newest first
    const Entry& e = s_log[(s_log_n + 2 * kLog - 1 - i) % kLog];
    n += snprintf(out + n, max - n, "%s[%lu,%u,%d,%d,%d]", i ? "," : "", (unsigned long)e.t, e.why, e.qdbm, e.sleep, e.rssi);
  }
  if (n > 0 && (size_t)n + 3 < max) n += snprintf(out + n, max - n, "]}");
  return n;
}

}  // namespace WifiSaverService

void WebConfigServer::handleWifiPower(AsyncWebServerRequest* req) {
  if (_mode == MODE_OFF) { req->send(503); return; }
  if (!checkAuth(req)) { req->send(401, "application/json", "{\"error\":\"auth\"}"); return; }
  static const size_t kMax = 1200;
  char* out = (char*)malloc(kMax);          // not on the small stack of the web task
  if (!out) { req->send(503, "application/json", "{\"error\":\"no memory\"}"); return; }
  WifiSaverService::json(out, kMax);
  req->send(200, "application/json", out);
  free(out);
}
#endif
