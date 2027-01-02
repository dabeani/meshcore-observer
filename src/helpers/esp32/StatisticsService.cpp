#ifdef WITH_STATISTICS

#include "StatisticsService.h"
#include "SpectrumService.h"
#include "WebConfigServer.h"
#include "StatisticsUi.h"

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/CommonCLI.h>
#include <helpers/ImproveKeep.h>
#include <helpers/NodeStatisticsV3.h>
#include <helpers/NoiseMedian.h>
#include <memory>
#include <new>

namespace StatisticsService {

using namespace NodeStatistics;

static const uint32_t SAVE_INTERVAL_MS = 60UL * 60UL * 1000UL;
static const uint32_t SAVE_PIECE_GAP_MS = 40;   // lets the radio and WiFi run between flash writes
static const size_t SAVE_PIECE = 1024;
// Two files written in turn: a power cut while saving leaves the previous one.
static const char* const FILES[2] = {"/stats_a.bin", "/stats_b.bin"};

static Collector* s_c = NULL;
static SemaphoreHandle_t s_mux = NULL;
static FILESYSTEM* s_fs = NULL;
static void keepLoad();   // the owner's decisions about proposals, further down

static TaskHandle_t s_loop_task = NULL;
static volatile bool s_save_asked = false;
static uint32_t s_file_number = 0;       // of the newest file; its parity picks FILES[]
static uint32_t s_last_save = 0, s_last_piece = 0, s_last_sample = 0;
static bool s_sampled = false;
static uint32_t s_tx_air = 0;
static MedianOf3 s_batt = {};
static uint32_t s_now = 0, s_now_ms = 0; // the mesh clock (maybe an external RTC), for the web task

static FileWriter* s_out = NULL;         // save in progress
static uint32_t s_saved_at = 0;          // millis() of the last finished save, 0 = none since the start
static uint8_t* s_up = NULL;             // an uploaded backup waiting for the main loop
static size_t s_up_len = 0;
static volatile uint8_t s_restore = 0;   // see restoreState()
static File s_out_file;

struct Lock {
  Lock() { xSemaphoreTake(s_mux, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mux); }
};

static void noteTime(uint32_t now) { s_now = now; s_now_ms = millis(); }

static void* allocate(size_t n) {
#ifdef STATISTICS_COMPACT
  return malloc(n);
#else
  return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
#endif
}

struct FileInput {
  File f;
  bool read(void* to, size_t n) { return f.read((uint8_t*)to, n) == n; }
};

static bool readFrom(int i, uint32_t* number, Collector* into) {
  if (!s_fs->exists(FILES[i])) return false;
  FileInput in{s_fs->open(FILES[i], "r")};
  if (!in.f) return false;
  bool ok = NodeStatistics::readFile(in, number, into);
  in.f.close();
  return ok;
}

#ifndef STATISTICS_COMPACT
// A file of version 3, if there is one; into may be NULL.
static bool readV3(int i, uint32_t* number, Collector* into) {
  if (!s_fs->exists(FILES[i])) return false;
  FileInput in{s_fs->open(FILES[i], "r")};
  NodeStatisticsV3::FileHeader h;
  if (!in.f || !in.read(&h, sizeof(h)) || !NodeStatisticsV3::valid(h)) { if (in.f) in.f.close(); return false; }
  NodeStatisticsV3::Data* old = (NodeStatisticsV3::Data*)allocate(sizeof(NodeStatisticsV3::Data));
  bool ok = old && in.read(old, sizeof(*old)) && NodeStatisticsV3::valid(h, *old);
  in.f.close();
  if (ok) *number = h.number;
  if (ok && into) NodeStatisticsV3::convert(*old, *into);
  free(old);
  return ok;
}
#else
static bool readV3(int, uint32_t*, Collector*) { return false; }
#endif

// Loads the newest intact file.
static bool load(Collector* c, bool (*read)(int, uint32_t*, Collector*)) {
  uint32_t n[2] = {0, 0};
  bool ok[2];
  for (int i = 0; i < 2; i++) ok[i] = read(i, &n[i], NULL);
  if (!ok[0] && !ok[1]) return false;
  const int i = ok[1] && (!ok[0] || n[1] > n[0]);
  if (!read(i, &s_file_number, c)) { c->clear(); return false; }
  return true;
}

// Runs inside every esp_restart(): CLI and mesh `reboot`, portal, OTA, self-heal.
// Only in the main loop's task: others (the upload's timer) lack the stack for
// flash writes, and could collide with a save in progress; see requestSave().
static void onShutdown() {
  if (xTaskGetCurrentTaskHandle() == s_loop_task) saveNow();
}

bool begin(FILESYSTEM* fs, const uint8_t* pub_key) {
  if (s_c) return true;
#ifndef STATISTICS_COMPACT
  if (!psramFound()) { Serial.println("Statistics: off, needs PSRAM (or STATISTICS_COMPACT)"); return false; }
#endif
  Collector* c = (Collector*)allocate(sizeof(Collector));
  s_mux = xSemaphoreCreateMutex();
  if (!c || !s_mux) { free(c); Serial.println("Statistics: off, no memory"); return false; }
  c->clear();
  s_fs = fs;
  keepLoad();
  const bool loaded = load(c, readFrom) || load(c, readV3);
  memcpy(c->self, pub_key, sizeof(c->self));
  s_last_save = millis();
  s_loop_task = xTaskGetCurrentTaskHandle();
  s_c = c;
  if (esp_register_shutdown_handler(onShutdown) != ESP_OK) Serial.println("Statistics: not saved on reboot");
  Serial.printf("Statistics: %s, %u KB\n", loaded ? "loaded" : "started empty", (unsigned)(sizeof(Collector) / 1024));
  return true;
}

bool available() { return s_c != NULL; }

static void onPacket(uint32_t now, const mesh::Packet* pkt, int len, int rssi, uint8_t sf, uint32_t air_ms, bool tx,
                     uint8_t gain = 0, int32_t freq_hz = kNoFreq) {
  if (!s_c) return;
  Packet p;
  p.tx = tx; p.type = pkt->getPayloadType(); p.flood = pkt->isRouteFlood();
  p.hash_size = pkt->getPathHashSize(); p.hops = pkt->getPathHashCount(); p.path = pkt->path;
  p.payload = pkt->payload; p.payload_len = pkt->payload_len;
  p.len = (uint16_t)len; p.snr4 = tx ? 0 : pkt->_snr; p.rssi = tx ? 0 : (int16_t)rssi; p.sf = sf; p.air_ms = air_ms; p.ms = millis();
  p.gain = gain; p.freq_hz = freq_hz;
  Lock lock;
  noteTime(now);
  s_c->onPacket(now, p);
}

void onRx(uint32_t now, const mesh::Packet* pkt, int len, int rssi, uint8_t sf, uint32_t air_ms, uint8_t gain, int32_t freq_hz) { onPacket(now, pkt, len, rssi, sf, air_ms, false, gain, freq_hz); }
void onTx(uint32_t now, const mesh::Packet* pkt, int len, uint8_t sf, uint32_t air_ms) { onPacket(now, pkt, len, 0, sf, air_ms, true); }
void onRxFail(uint32_t now, const RxFail::Entry& e) { if (s_c) { Lock lock; s_c->onRxFail(now, e); } }
void onRxUnread(uint32_t now, uint32_t n) { if (s_c) { Lock lock; s_c->onRxUnread(now, n); } }
void onTxFail() { if (s_c) { Lock lock; s_c->onTxFail(); } }
void setRadio(uint32_t forced, const RxTiming& t, const uint32_t* rejected) {
  if (!s_c) return;
  Lock lock;
  s_c->forced = forced; s_c->timing = t;
  if (rejected) memcpy(s_c->rejected, rejected, sizeof(s_c->rejected));
}
void setChipTemp(int16_t now10, int16_t low10, int16_t high10) {
  if (!s_c) return;
  Lock lock;
  s_c->chip_temp[0] = now10; s_c->chip_temp[1] = low10; s_c->chip_temp[2] = high10;
}
void setOwnFreq(const int32_t f[3]) {
  if (!s_c) return;
  Lock lock;
  s_c->own_freq[0] = f[0]; s_c->own_freq[1] = f[1]; s_c->own_freq[2] = f[2];
}
void onDecision(uint32_t now, Decision why, uint8_t sf) { if (s_c) { Lock lock; s_c->onDecision(now, why, sf); } }

void onAdvert(uint32_t now, const mesh::Packet* pkt, const mesh::Identity& id,
              const uint8_t* app_data, size_t app_data_len, bool shared, uint8_t sf) {
  if (!s_c) return;
  AdvertDataParser a(app_data, app_data_len);
  if (!a.isValid()) return;
  Lock lock;
  s_c->onAdvert(now, id.pub_key, a.getType(), a.hasName() ? a.getName() : "", a.hasLatLon(),
                a.hasLatLon() ? a.getIntLat() : 0, a.hasLatLon() ? a.getIntLon() : 0,
                pkt->isRouteFlood() ? pkt->getPathHashCount() : 0, shared, pkt->payload, pkt->payload_len, sf);
}

bool sampleDue() { return s_c && (!s_sampled || (uint32_t)(millis() - s_last_sample) >= 60000UL); }

// Settings of NodePrefs in the order of NodeStatistics::Setting.
static void settingsOf(const NodePrefs& p, int16_t* v) {
  const float tuning[2] = {p.freq, p.bw};
  v[TX_DELAY] = (int16_t)(p.tx_delay_factor * 100 + 0.5f); v[RX_DELAY] = (int16_t)(p.rx_delay_base * 100 + 0.5f);
  v[CAD] = p.cad_enabled != 0; v[INT_THRESH] = p.interference_threshold; v[TX_POWER] = p.tx_power_dbm; v[RX_GAIN] = p.rx_boosted_gain != 0;
  uint32_t h = fnv(&p.sf, 1, fnv((const uint8_t*)tuning, sizeof(tuning)));
#ifdef WITH_MULTI_SF
  h = fnv(p.extra_sf, sizeof(p.extra_sf), h);
  for (uint8_t cr : p.extra_cr) if (cr) { h = fnv(p.extra_cr, sizeof(p.extra_cr), h); break; }   // not when unset: an update alone is no change
#endif
  v[TUNING] = (int16_t)h;
}

// One reading every 5 seconds; the 5-minute value is their median (see NoiseMedian.h).
static NoiseMedian s_noise;
static uint32_t s_noise_at = 0, s_noise_slot = 0;
static int s_noise_last = 0;                       // the latest 5-minute value

// For showing: the median so far, or the one before while too few readings are in.
int noise(int raw) {
  if (s_noise.count() >= 6) return s_noise.median();
  return s_noise_last ? s_noise_last : raw;
}

static uint32_t s_noise_now_at = 0;
void setNoiseSecondBand(bool known, int floor, int peak) {
  if (!s_c) return;
  Lock lock;
  s_c->noise_band2[0] = known ? (int16_t)floor : INT16_MIN; s_c->noise_band2[1] = (int16_t)peak;
}

void noteNoise(int noise, uint32_t khz) {
  if (!s_c) return;
  if ((uint32_t)(millis() - s_noise_now_at) >= 1000UL) {
    s_noise_now_at = millis();
    Lock lock;
    s_c->noise_now = (int16_t)noise; s_c->noise_khz = khz;
  }
  if ((uint32_t)(millis() - s_noise_at) < 5000UL) return;
  s_noise_at = millis();
  s_noise.add(noise);
}

void onSample(uint32_t now, int noise, uint16_t batt_mv, uint32_t tx_air_total, const NodePrefs& prefs) {
  if (!s_c) return;
  Sample v;
  v.noise = (int16_t)(s_noise.count() ? s_noise.median() : noise);
  s_noise_last = v.noise;
  if (now / 300 != s_noise_slot) { s_noise_slot = now / 300; s_noise.clear(); } v.batt_mv = s_batt.add(batt_mv); v.heap_kb = (uint16_t)(ESP.getFreeHeap() / 1024);
  // The total can be reset by the operator (clear stats).
  v.tx_air_ms = tx_air_total >= s_tx_air ? tx_air_total - s_tx_air : tx_air_total;
  s_tx_air = tx_air_total;
  s_last_sample = millis(); s_sampled = true;
  Lock lock;
  noteTime(now);
  int16_t set[kSettings];
  settingsOf(prefs, set);
  s_c->onSample(now, v);
  s_c->onSettings(now, set);
}

// ---- saving ----

static void endSave(bool ok) {
  if (s_out_file) s_out_file.close();
  delete s_out; s_out = NULL;
  if (ok) { s_file_number++; s_saved_at = millis(); if (!s_saved_at) s_saved_at = 1; }
  else Serial.println("Statistics: save failed");
}

static bool beginSave() {
  s_last_save = millis();
  { Lock lock; s_out = new (std::nothrow) FileWriter(*s_c, s_file_number + 1); }
  if (!s_out) return false;
  s_out_file = s_fs->open(FILES[(s_file_number + 1) & 1], "w", true);
  if (!s_out_file) { endSave(false); return false; }
  return true;
}

static void savePiece() {
  uint8_t piece[SAVE_PIECE];
  size_t n;
  bool stale;
  { Lock lock; n = s_out->read(*s_c, piece, sizeof(piece)); stale = s_out->stale(*s_c); }
  if (stale) {                           // start again; the other file is still intact
    s_out_file.close();
    delete s_out; s_out = NULL;
    beginSave();
    return;
  }
  if (!n) { endSave(true); return; }
  if (s_out_file.write(piece, n) != n) endSave(false);
}

// ---- backup and restore ----

struct MemInput {
  const uint8_t* p; size_t left;
  bool read(void* to, size_t n) { if (n > left) return false; memcpy(to, p, n); p += n; left -= n; return true; }
};

bool backupReady() {
  if (!s_c) return false;
  if (!s_out && !s_save_asked && s_saved_at && (uint32_t)(millis() - s_saved_at) < 60000UL) return true;
  s_save_asked = true;
  return false;
}

bool backupSend(AsyncWebServerRequest* req) {
  const char* path = FILES[s_file_number & 1];
  if (!s_fs || !s_fs->exists(path)) return false;
  req->send(*s_fs, path, "application/octet-stream", true);
  return true;
}

size_t restoreLimit() { return sizeof(Collector) * 2; }   // every record carries 2 bytes more than in memory

void* restoreAlloc(size_t n) { return allocate(n); }

bool restoreOffer(void* data, size_t len) {
  if (!s_c || s_restore == 1) return false;
  s_up = (uint8_t*)data; s_up_len = len;
  s_restore = 1;
  return true;
}

int restoreState() { return s_restore; }

// Main loop. The upload is checked completely (checksum) before anything is touched. What the
// node had is saved first and stays in the other file until the save after the next.
static void restore() {
  uint32_t number;
  MemInput check{s_up, s_up_len};
  const bool ok = readFile(check, &number, (Collector*)NULL);
  if (ok) {
    saveNow();
    {
      Lock lock;
      uint8_t self[sizeof(s_c->self)];
      memcpy(self, s_c->self, sizeof(self));
      s_c->clear();
      MemInput in{s_up, s_up_len};
      readFile(in, &number, s_c);
      memcpy(s_c->self, self, sizeof(self));
    }
    saveNow();
  }
  free(s_up); s_up = NULL; s_up_len = 0;
  s_restore = ok ? 2 : 3;
  Serial.println(ok ? "Statistics: restored from a backup" : "Statistics: the upload is not a statistics file");
}

void loop() {
  if (!s_c) return;
  if (s_restore == 1) { restore(); return; }
  if (s_save_asked) {
    saveNow();
    s_save_asked = false;                // only now: the restart after an upload waits for it
    return;
  }
  uint32_t ms = millis();
  if (s_out) {
    if ((uint32_t)(ms - s_last_piece) < SAVE_PIECE_GAP_MS) return;
    savePiece();
    s_last_piece = millis();
  } else if ((uint32_t)(ms - s_last_save) >= (s_c->onBattery() ? SAVE_INTERVAL_MS / 4 : SAVE_INTERVAL_MS)) {   // on battery the end comes unannounced
    beginSave();
  }
}

void saveNow() {
  if (!s_c) return;
  if (!s_out && !beginSave()) return;
  while (s_out) savePiece();
}

void requestSave() { if (s_c) s_save_asked = true; }
bool savePending() { return s_save_asked; }

// ---- web ----

static uint32_t timeNow() { Lock lock; return s_now + (millis() - s_now_ms) / 1000; }

// ---- the owner's decisions about proposals (helpers/ImproveKeep.h) ----
static const char* const KEEP_FILE = "/improve.keep";
static ImproveKeep::Store s_keep;

static void keepLoad() {
  s_keep.clear();
  if (!s_fs->exists(KEEP_FILE)) return;
  File f = s_fs->open(KEEP_FILE, "r");
  if (!f) return;
  ImproveKeep::Store in;
  const bool ok = f.read((uint8_t*)&in, sizeof(in)) == sizeof(in) && in.ok();
  f.close();
  if (ok) s_keep = in;
}

bool keepApply(const char* args) {
  if (!s_c) return false;
  ImproveKeep::Store now;
  {
    Lock lock;
    if (!s_keep.apply(args, s_now + (millis() - s_now_ms) / 1000)) return false;
    now = s_keep;
  }
  File f = s_fs->open(KEEP_FILE, "w", true);
  if (!f) return false;
  const bool ok = f.write((const uint8_t*)&now, sizeof(now)) == sizeof(now);
  f.close();
  return ok;
}

size_t keepJson(char* out, size_t max) {
  if (!s_c) { if (max < 3) return 0; strcpy(out, "[]"); return 2; }
  Lock lock;
  return s_keep.json(out, max);
}

int keepCount() { if (!s_c) return 0; Lock lock; return s_keep.count(); }

Reply::Reply(const char* part, uint32_t since) : _reader(new (std::nothrow) JsonReader(partOf(part), timeNow(), since)) {}

size_t Reply::read(uint8_t* out, size_t max) { return _reader->read<Lock>(*s_c, (char*)out, max); }

}  // namespace StatisticsService

// ---- WebConfigServer routes (registered in WebConfigServer.cpp) ----

void WebConfigServer::handleStatistics(AsyncWebServerRequest* req) {
  if (_mode == MODE_OFF) { req->send(503); return; }
  if (!checkAuth(req)) { req->send(401, "application/json", "{\"error\":\"auth\"}"); return; }
  if (!StatisticsService::available()) { req->send(503, "application/json", "{\"error\":\"statistics not available\"}"); return; }
  if (req->hasParam("part") && req->getParam("part")->value() == "setup") {   // settings that /api/config lacks; never a password itself
    const size_t kText = 1720;      // 320 for the settings, the rest for the owner's decisions (at most 24 * 52)
    char* text = (char*)malloc(kText);
    if (!text) { req->send(503); return; }
    NodeStatistics::Writer w(text, kText - 1401);
    {
      using namespace NodeStatistics;
      xSemaphoreTake(_mux, portMAX_DELAY);
      w.put("{\"password\":", ratePassword(_prefs->password), ",\"guest\":", _prefs->guest_password[0] ? ratePassword(_prefs->guest_password) : -1,
            ",\"owner\":", (int)(_prefs->owner_info[0] != 0), ",\"direct_txdelay\":", Fix{(int64_t)(_prefs->direct_tx_delay_factor * 100 + 0.5f), 100, 2},
            ",\"int_thresh\":", _prefs->interference_threshold, ",\"agc\":", _prefs->agc_reset_interval * 4,
            ",\"hash_mode\":", _prefs->path_hash_mode, ",\"multi_acks\":", _prefs->multi_acks, ",\"powersaving\":", _prefs->powersaving_enabled,
            ",\"watchdog\":", _obs->radio_watchdog_minutes, ",\"alerts\":", _obs->alert_enabled, "}");
      xSemaphoreGive(_mux);
    }
    size_t n = w.size();            // ends with "}": the list goes in before it
    if (n && text[n - 1] == '}') {
      memcpy(text + n - 1, ",\"keep\":", 8);
      size_t k = StatisticsService::keepJson(text + n + 7, kText - n - 9);
      if (!k) { memcpy(text + n + 7, "[]", 2); k = 2; }
      n += 7 + k; text[n++] = '}';
    }
    text[n] = 0;
    req->send(200, "application/json", text);
    free(text);
    return;
  }
  if (req->hasParam("part")) {                       // backup and restore
    const String& p = req->getParam("part")->value();
    if (p == "ready") { req->send(200, "application/json", StatisticsService::backupReady() ? "{\"ready\":true}" : "{\"ready\":false}"); return; }
    if (p == "file") {
      if (!StatisticsService::backupSend(req)) req->send(404, "application/json", "{\"error\":\"nothing saved yet\"}");
      return;
    }
    if (p == "restore") {
      char text[24];
      snprintf(text, sizeof(text), "{\"state\":%d}", StatisticsService::restoreState());
      req->send(200, "application/json", text);
      return;
    }
  }
  if (req->hasParam("bands")) SpectrumService::watchSecondBand();   // the Radio view is open: helpers/BandNoise.h
  uint32_t since = req->hasParam("since") ? strtoul(req->getParam("since")->value().c_str(), NULL, 10) : 0;
  auto reply = std::make_shared<StatisticsService::Reply>(req->hasParam("part") ? req->getParam("part")->value().c_str() : "live", since);
  if (!reply->ok()) { req->send(503, "application/json", "{\"error\":\"no memory\"}"); return; }
  AsyncWebServerResponse* res = req->beginChunkedResponse("application/json",
      [reply](uint8_t* out, size_t max, size_t) -> size_t { return reply->read(out, max); });
  req->send(res);
}

// POST /api/statistics: a backup file as the body. Collected in memory by statisticsBody(),
// taken over by the main loop.
void WebConfigServer::statisticsChunk(AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
  if (index == 0) {
    if (_mode == MODE_OFF || !checkAuth(req) || !StatisticsService::available()) return;
    if (total < 16 || total > StatisticsService::restoreLimit()) return;
    req->_tempObject = StatisticsService::restoreAlloc(total);   // freed with the request unless taken over
  }
  if (req->_tempObject && index + len <= total) memcpy((uint8_t*)req->_tempObject + index, data, len);
}

void WebConfigServer::handleStatisticsRestore(AsyncWebServerRequest* req) {
  if (_mode == MODE_OFF) { req->send(503); return; }
  if (!checkAuth(req)) { req->send(401, "application/json", "{\"error\":\"auth\"}"); return; }
  if (!StatisticsService::available()) { req->send(503, "application/json", "{\"error\":\"statistics not available\"}"); return; }
  const size_t total = req->contentLength();
  if (total < 16 || total > StatisticsService::restoreLimit()) { req->send(413, "application/json", "{\"error\":\"not a statistics file of this node\"}"); return; }
  if (!req->_tempObject) { req->send(507, "application/json", "{\"error\":\"no memory\"}"); return; }
  if (!StatisticsService::restoreOffer(req->_tempObject, total)) { req->send(409, "application/json", "{\"error\":\"busy\"}"); return; }
  req->_tempObject = NULL;
  req->send(202, "application/json", "{\"ok\":true}");
}

// The script of the tab, or with ?lang=de one of its translations.
void WebConfigServer::handleStatisticsUi(AsyncWebServerRequest* req) {
  if (_mode == MODE_OFF) { req->send(503); return; }
  const uint8_t* gz = STATISTICS_UI_GZ;
  uint32_t len = STATISTICS_UI_GZ_LEN;
  const char* etag = STATISTICS_UI_ETAG;
  const bool lang = req->hasParam("lang");
  if (lang) {
    gz = NULL;
    for (const StatisticsUiLang& l : STATISTICS_UI_LANGS)
      if (req->getParam("lang")->value() == l.id) { gz = l.gz; len = l.len; etag = l.etag; }
    if (!gz) { req->send(404); return; }
  }
  if (req->hasHeader("If-None-Match") && req->getHeader("If-None-Match")->value() == etag) {
    req->send(304);
    return;
  }
  AsyncWebServerResponse* res = req->beginResponse(200, lang ? "application/json" : "text/javascript", gz, len);
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "no-cache");
  res->addHeader("ETag", etag);
  req->send(res);
}

#endif  // WITH_STATISTICS
