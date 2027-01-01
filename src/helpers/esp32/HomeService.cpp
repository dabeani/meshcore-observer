#ifdef WITH_HOME_ASSISTANT

#ifndef WITH_STATISTICS
#error "WITH_HOME_ASSISTANT serves the data of WITH_STATISTICS"
#endif

#include "HomeService.h"
#include "StatisticsService.h"
#include "SpectrumService.h"

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <helpers/NetworkLink.h>
#include <helpers/bridges/MQTTBridge.h>
#include <math.h>
#include <memory>

namespace HomeService {

using namespace Home;

static const char* const FILE_NAME = "/home.cfg";
static const char* const FILE_NEW = "/home.new";     // complete before the old one goes
static const uint32_t SNAPSHOT_MS = 10000;
static const uint32_t SAVE_DELAY_MS = 3000;          // a slider sends many values
static const uint32_t ACTIVE_MS = 180000;            // build snapshots this long after a request
static const size_t STATE_SIZE = 3072;
static const int API_VERSION = 2;                    // 2: part=flows, lat, lon

static FILESYSTEM* s_fs = NULL;
static SemaphoreHandle_t s_mux = NULL;               // guards everything the web task reads or writes
static Settings s_set;
static StatusLed s_led;
static char* s_state = NULL;                         // answer to part=state, empty = not built yet
static size_t s_state_len = 0;
static char s_id[17];
static uint8_t s_lpp[160];
static uint8_t s_lpp_len = 0;
static char s_name[33], s_board[40];
static uint32_t s_built = 0, s_save_at = 0, s_net_check = 0;
static volatile uint32_t s_asked = 0;                // millis() of the last valid request
static volatile bool s_asked_ever = false, s_identify = false, s_dirty = false;
static bool s_lit = false, s_problem = false, s_announced = false, s_built_once = false;

struct Lock {
  Lock() { xSemaphoreTake(s_mux, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mux); }
};

static void led(bool on) {
#ifdef STATUS_LED_PIN
  if (on == s_lit) return;                           // the pin may sit behind an I2C chip
  s_lit = on;
  digitalWrite(STATUS_LED_PIN, on ? STATUS_LED_ON : !STATUS_LED_ON);
#endif
}

// ---- storage ----

static bool readFile(const char* path) {
  if (!s_fs->exists(path)) return false;
  File f = s_fs->open(path, "r");
  if (!f) return false;
  char text[256];
  const size_t n = f.read((uint8_t*)text, sizeof(text) - 1);
  f.close();
  text[n] = 0;
  Settings s;
  if (!load(s, text)) return false;
  s_set = s;
  return true;
}

static bool saveNow() {
  char text[256];
  size_t n;
  { Lock lock; n = save(s_set, text, sizeof(text)); s_dirty = false; }
  File f = s_fs->open(FILE_NEW, "w", true);
  if (!f) return false;
  const bool ok = n && f.write((const uint8_t*)text, n) == n;
  f.close();
  if (!ok) return false;
  s_fs->remove(FILE_NAME);
  return s_fs->rename(FILE_NEW, FILE_NAME);
}

void begin(FILESYSTEM* fs, const uint8_t* pub_key) {
  s_mux = xSemaphoreCreateMutex();
  s_state = (char*)heap_caps_malloc(STATE_SIZE, MALLOC_CAP_SPIRAM);
  if (!s_state) s_state = (char*)malloc(STATE_SIZE);
  if (!s_mux || !s_state) { Serial.println("Home Assistant: off, no memory"); s_fs = NULL; return; }
  s_state[0] = 0;
  s_fs = fs;
  for (int i = 0; i < 8; i++) sprintf(&s_id[i * 2], "%02x", pub_key[i]);
  if (!readFile(FILE_NAME)) readFile(FILE_NEW);
#ifdef STATUS_LED_PIN
  digitalWrite(STATUS_LED_PIN, !STATUS_LED_ON);
  pinMode(STATUS_LED_PIN, OUTPUT);
#endif
  Serial.printf("Home Assistant: access %s\n", s_set.key[0] ? "on" : "off");
}

const Settings& settings() { return s_set; }

// ---- CLI ----

static bool startsWith(const char*& p, const char* word) {
  const size_t n = strlen(word);
  if (strncmp(p, word, n) != 0) return false;
  p += n;
  return true;
}

static bool keyCommand(uint32_t sender_timestamp, const char* v, char* reply) {
  if (strcmp(v, "off") != 0 && strcmp(v, "new") != 0) {
    strcpy(reply, "Error: ha.key must be new or off");
    return true;
  }
  const bool make = v[0] == 'n';
  if (make && sender_timestamp != 0) {               // the reply shows the key: not over the air
    strcpy(reply, "Error: only in the web portal or over USB");
    return true;
  }
  uint8_t random[kKeyLen];
  esp_fill_random(random, sizeof(random));
  {
    Lock lock;
    if (make) makeKey(s_set.key, random); else s_set.key[0] = 0;
  }
  if (!saveNow()) { strcpy(reply, "Error: could not be saved"); return true; }
  if (make) sprintf(reply, "OK - key: %s", s_set.key); else strcpy(reply, "OK - access off");
  return true;
}

bool command(uint32_t sender_timestamp, const char* cmd, char* reply) {
  if (!s_fs) return false;
  const char* p = cmd;
  if (startsWith(p, "get ")) {
    if (strcmp(p, "led") == 0) sprintf(reply, "> %s", LED_NAMES[s_set.led]);
    else if (strcmp(p, "led.flash") == 0) sprintf(reply, "> %s", FLASH_NAMES[s_set.led_short]);
    else if (strcmp(p, "display.mode") == 0) sprintf(reply, "> %s", SCREEN_NAMES[s_set.screen]);
    else if (strcmp(p, "display.brightness") == 0) sprintf(reply, "> %u", s_set.brightness);
    else if (strcmp(p, "ha.key") == 0) {             // never the key itself
      if (!s_set.key[0]) strcpy(reply, "> off");
      else if (!s_asked_ever) strcpy(reply, "> on, not used since the restart");
      else sprintf(reply, "> on, last used %lu s ago", (unsigned long)((uint32_t)(millis() - s_asked) / 1000));
    } else return false;
    return true;
  }
  if (!startsWith(p, "set ")) return false;
  if (startsWith(p, "ha.key ")) return keyCommand(sender_timestamp, p, reply);
  char name[24];
  const char* sp = strchr(p, ' ');
  if (!sp || (size_t)(sp - p) >= sizeof(name)) return false;
  memcpy(name, p, sp - p); name[sp - p] = 0;
  while (*sp == ' ') sp++;
  bool ok;
  { Lock lock; ok = set(s_set, name, sp); }
  if (ok) { strcpy(reply, saveNow() ? "OK" : "Error: could not be saved"); return true; }
  if (strcmp(name, "led") == 0) strcpy(reply, "Error: led must be off, tx, rx, activity, heartbeat or problem");
  else if (strcmp(name, "led.flash") == 0) strcpy(reply, "Error: led.flash must be normal or short");
  else if (strcmp(name, "display.mode") == 0) strcpy(reply, "Error: display.mode must be auto, on or off");
  else if (strcmp(name, "display.brightness") == 0) strcpy(reply, "Error: display.brightness must be 1-100");
  else return false;
  return true;
}

// ---- main loop ----

void onTelemetry(const uint8_t* lpp, uint8_t len) {
  s_lpp_len = len <= sizeof(s_lpp) ? len : 0;
  memcpy(s_lpp, lpp, s_lpp_len);
}

bool snapshotDue() {
  if (!s_fs || !s_set.key[0]) return false;
  const uint32_t now = millis();
  // The first one is made at once, so that the first request finds an answer.
  if (!s_built_once) return true;
  if ((uint32_t)(now - s_built) < SNAPSHOT_MS) return false;   // also when the last one did not fit
  return !s_state_len || (s_asked_ever && (uint32_t)(now - s_asked) < ACTIVE_MS);
}

void snapshot(const Status& s, const char* stats_json) {
  strlcpy(s_name, s.name, sizeof(s_name));
  strlcpy(s_board, s.board, sizeof(s_board));
  Lock lock;
  NodeStatistics::Writer w(s_state, STATE_SIZE - 1);
  using NodeStatistics::Fix;
  w.put("{\"api\":", API_VERSION, ",\"id\":\"", s_id, "\",\"name\":"); w.str(s.name);
  w.put(",\"fw\":"); w.str(s.firmware);
  w.put(",\"board\":"); w.str(s.board);
  w.put(",\"reset\":"); w.str(s.reset_reason);
  w.put(",\"freq\":", Fix{(int64_t)(s.freq * 1000 + 0.5f), 1000, 3}, ",\"bw\":", Fix{(int64_t)(s.bw * 100 + 0.5f), 100, 2},
        ",\"sf\":", s.sf, ",\"cr\":", s.cr, ",\"extra_sf\":[");
  for (int i = 0; s.extra_sf && i < 4 && s.extra_sf[i]; i++) w.put(i ? "," : "", s.extra_sf[i]);
  w.put("],\"tx_power\":", (int)s.tx_power, ",\"repeat\":", (int)s.repeat, ",\"cad\":", (int)s.cad, ",\"errors\":", s.errors,
        ",\"direct_dups\":", s.direct_dups, ",\"flood_dups\":", s.flood_dups, ",\"neighbours\":", s.neighbours,
        ",\"watchdog\":", s.watchdog, ",\"rejected\":", s.rejected);
  if (s.lat != 0 || s.lon != 0) w.put(",\"lat\":", Fix{(int64_t)(s.lat * 1000000), 1000000, 6}, ",\"lon\":", Fix{(int64_t)(s.lon * 1000000), 1000000, 6});
  if (!isnan(s.cpu_temp)) w.put(",\"cpu_temp\":", Fix{(int64_t)lroundf(s.cpu_temp * 10), 10, 1});
  if (!isnan(s.radio_temp)) w.put(",\"radio_temp\":", Fix{(int64_t)lroundf(s.radio_temp * 10), 10, 1});
  if (s.gain_reduced >= 0) w.put(",\"gain_reduced\":", Fix{(int64_t)s.gain_reduced, 100, 2});
  w.put(",\"checks\":[");                            // [sf,scans,busy,cut off,raise]
  for (int i = 0; i < s.n_checks; i++) {
    const Status::Cad& c = s.checks[i];
    w.put(i ? ",[" : "[", c.sf, ",", c.scans, ",", c.busy, ",", c.cut, ",", c.raise, "]");
  }
  w.put("],\"lpp\":\""); w.hex(s_lpp, s_lpp_len);
  w.put("\",\"stats\":", stats_json, "}");
  s_state_len = w.ok() ? w.size() : 0;
  s_state[s_state_len] = 0;
  s_built = millis();
  s_built_once = true;
}

// Tells the network that this node is here, while there is a key.
static void announce() {
  const bool want = s_set.key[0] != 0 && s_name[0] && activeNetworkLink().isConnected();
  if (!s_set.key[0] && s_announced) { MDNS.end(); s_announced = false; }
  if (!want || s_announced) return;
  char host[24];
  snprintf(host, sizeof(host), "meshcore-%.8s", s_id);
  if (!MDNS.begin(host)) return;
  MDNS.setInstanceName(host);
  MDNS.addService("meshcore-http", "tcp", 80);
  MDNS.addServiceTxt("meshcore-http", "tcp", "id", (const char*)s_id);
  MDNS.addServiceTxt("meshcore-http", "tcp", "name", (const char*)s_name);
  MDNS.addServiceTxt("meshcore-http", "tcp", "board", (const char*)s_board);
  s_announced = true;
}

static bool hasProblem() {                           // no network, or a broker that should be connected is not
  if (!activeNetworkLink().isConnected()) return true;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    MQTTBridge::SlotStatusSnapshot s;
    if (MQTTBridge::getSlotStatusSnapshot(i, &s) && strcmp(s.state, "ok") != 0 && strcmp(s.state, "inactive") != 0) return true;
  }
  return false;
}

void loop(bool sending, uint32_t received) {
  if (!s_fs) return;
  const uint32_t now = millis();
  if (s_identify) { s_identify = false; s_led.identify(now); }
  led(s_led.level(now, s_set, sending, received, s_problem));
  if (s_dirty && !s_save_at) s_save_at = (now + SAVE_DELAY_MS) | 1;
  if (s_save_at && (int32_t)(now - s_save_at) >= 0) { s_save_at = 0; if (s_dirty) saveNow(); }
  if ((uint32_t)(now - s_net_check) >= 3000) {
    s_net_check = now;
    s_problem = hasProblem();
    announce();
  }
}

// ---- web task ----
// GET  /api/home?part=state|live|nodes|history|flows(&since=)   POST /api/home?set=NAME&value=V
// with the header "Authorization: Bearer KEY". Independent of the portal's logins.

static bool allowed(AsyncWebServerRequest* req) {
  bool on, ok = false;
  {
    Lock lock;
    on = s_set.key[0] != 0;
    if (on && req->hasHeader("Authorization")) {
      const char* h = req->getHeader("Authorization")->value().c_str();
      ok = startsWith(h, "Bearer ") && keyMatches(s_set, h);
    }
  }
  if (ok) { s_asked = millis(); s_asked_ever = true; return true; }
  req->send(on ? 401 : 403, "application/json", on ? "{\"error\":\"key\"}" : "{\"error\":\"off\"}");
  return false;
}

static String param(AsyncWebServerRequest* req, const char* name) {
  return req->hasParam(name) ? req->getParam(name)->value() : String();
}

static void handleGet(AsyncWebServerRequest* req) {
  if (!allowed(req)) return;
  const String part = param(req, "part");
  if (part == "live" || part == "nodes" || part == "history" || part == "flows") {
    if (!StatisticsService::available()) { req->send(503, "application/json", "{\"error\":\"statistics not available\"}"); return; }
    if (req->hasParam("bands")) SpectrumService::watchSecondBand();   // the panel's Radio view is open: helpers/BandNoise.h
    auto reply = std::make_shared<StatisticsService::Reply>(part.c_str(), strtoul(param(req, "since").c_str(), NULL, 10));
    if (!reply->ok()) { req->send(503, "application/json", "{\"error\":\"no memory\"}"); return; }
    req->send(req->beginChunkedResponse("application/json",
        [reply](uint8_t* out, size_t max, size_t) -> size_t { return reply->read(out, max); }));
    return;
  }
  if (part.length() && part != "state") { req->send(404, "application/json", "{\"error\":\"part\"}"); return; }
  AsyncResponseStream* res = NULL;
  {
    Lock lock;
    if (s_state_len) {
      res = req->beginResponseStream("application/json");
      // The settings as they are now, not as in the snapshot: they may just have been changed.
      res->printf("{\"age_ms\":%lu,\"settings\":{\"led\":\"%s\",\"led.flash\":\"%s\",\"display.mode\":\"%s\",\"display.brightness\":%u,\"has_led\":%s},",
                  (unsigned long)(uint32_t)(millis() - s_built), LED_NAMES[s_set.led], FLASH_NAMES[s_set.led_short],
                  SCREEN_NAMES[s_set.screen], s_set.brightness,
#ifdef STATUS_LED_PIN
                  "true"
#else
                  "false"
#endif
                  );
      res->write((const uint8_t*)s_state + 1, s_state_len - 1);
    }
  }
  if (res) req->send(res); else req->send(503, "application/json", "{\"error\":\"starting\"}");
}

static void handlePost(AsyncWebServerRequest* req) {
  if (!allowed(req)) return;
  const String name = param(req, "set");
  bool ok = false;
  if (name == "identify") {
    s_identify = ok = true;
  } else {
    Lock lock;
    ok = set(s_set, name.c_str(), param(req, "value").c_str());
    if (ok) s_dirty = true;                          // the main loop writes it to flash
  }
  req->send(ok ? 200 : 400, "application/json", ok ? "{\"ok\":true}" : "{\"error\":\"value\"}");
}

void registerRoutes(AsyncWebServer* server) {
  if (!s_fs) return;
  server->on("/api/home", HTTP_GET, handleGet);
  server->on("/api/home", HTTP_POST, handlePost);
}

}  // namespace HomeService

#endif  // WITH_HOME_ASSISTANT
