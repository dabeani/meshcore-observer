#ifdef WITH_STATISTICS

#include "SpectrumService.h"
#include "WebConfigServer.h"

#include <ESPAsyncWebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <helpers/Spectrum.h>
#include <helpers/BandNoise.h>
#include "StatisticsService.h"
#include <memory>
#include <new>

namespace SpectrumService {

static const uint32_t STOP_AFTER_MS = 6000;
static const uint32_t OWN_EVERY_MS = 5;

static SemaphoreHandle_t mux() { static SemaphoreHandle_t m = xSemaphoreCreateMutex(); return m; }
struct Lock {
  Lock() { xSemaphoreTake(mux(), portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mux()); }
};

static Spectrum::Scan* s_scan = NULL;    // only while somebody watches; the main loop creates and deletes it
static volatile bool s_wanted = false, s_band = false, s_supported = true;
static volatile uint32_t s_asked = 0;    // millis() of the last request
static volatile uint32_t s_settle_us = 50;
static uint32_t s_last_own = 0;

static void stop() {
  s_wanted = false;
  if (!s_scan) return;
  Lock lock;
  delete s_scan; s_scan = NULL;
}

// ---- the second band (helpers/BandNoise.h) ----
static BandNoise::Other s_other;
static volatile bool s_other_wanted = false;
static volatile uint32_t s_other_asked = 0;
static bool s_other_shown = false;

void watchSecondBand() { s_other_asked = millis(); s_other_wanted = true; }

static void secondBand(RadioLibWrapper& radio) {
  if (!s_other_wanted) return;
  const uint32_t ms = millis();
  if (!radio.hasSecondBand() || ((uint32_t)(ms - s_other_asked) > BandNoise::kStopAfterMs && (int32_t)(ms - s_other_asked) > 0)) {
    s_other_wanted = false;
    s_other.clear();
    if (s_other_shown) { StatisticsService::setNoiseSecondBand(false, 0, 0); s_other_shown = false; }
    return;
  }
  const uint32_t hz = s_other.due(ms);
  if (!hz || s_wanted || radio.listening() != 1) return;   // not while the Spectrum view measures, or a packet arrives
  int8_t dbm = 0;
  if (radio.peek(hz, 0, 1, &dbm, 50)) s_other.measured(dbm, millis()); else s_other.failed(millis());
  int floor, peak;
  if (s_other.values(floor, peak)) { StatisticsService::setNoiseSecondBand(true, floor, peak); s_other_shown = true; }
}

void secondBandNow(RadioLibWrapper& radio, char* out, size_t max) {
  if (!radio.hasSecondBand()) { snprintf(out, max, "this radio has one band only"); return; }
  if (radio.listening() != 1) { snprintf(out, max, "busy, try again"); return; }
  size_t at = 0;
  for (int i = 0; i < BandNoise::kPoints && at < max; i++) {
    int8_t dbm = 0;
    const uint32_t us = micros();
    const bool ok = radio.peek(BandNoise::Other::hz(i), 0, 1, &dbm, 50);
    const uint32_t took = micros() - us;
    at += snprintf(out + at, max - at, ok ? "%s%u MHz %d dBm, away %u us" : "%s%u MHz failed, away %u us", i ? "; " : "",
                   (unsigned)(BandNoise::Other::hz(i) / 1000000UL), ok ? (int)dbm : (int)took, (unsigned)took);
  }
}

void loop(RadioLibWrapper& radio) {
  secondBand(radio);
  if (!s_wanted) return;
  uint32_t ms = millis();
  if ((uint32_t)(ms - s_asked) > STOP_AFTER_MS && (int32_t)(ms - s_asked) > 0) { stop(); return; }
  RadioLibWrapper::Tuning t;
  if (!radio.tuning(t)) { s_supported = false; stop(); return; }
  const Spectrum::Plan plan = Spectrum::plan(s_band, t.hz, t.bw_hz);
  if (!s_scan || !(s_scan->p == plan)) {  // started, other range, or other radio settings
    Lock lock;
    const uint32_t seq = s_scan ? s_scan->seq() : 0;
    if (!s_scan) s_scan = new (std::nothrow) Spectrum::Scan;
    if (!s_scan) { s_wanted = false; return; }
    s_scan->begin(plan, t.preamble_ms, ms, seq);
  }

  const int state = radio.listening();
  if ((uint32_t)(ms - s_last_own) < OWN_EVERY_MS) {
    // looked at just now
  } else if (state) {
    s_last_own = ms;
    const int dbm = (int)radio.getCurrentRSSI();
    Lock lock;
    if (dbm > -127) s_scan->own(dbm, state == 2 ? Spectrum::RECEIVED : 0);
  } else if (radio.getRadioState() == 3) {   // STATE_TX_WAIT
    s_last_own = ms;
    Lock lock;
    s_scan->flag(Spectrum::SENT);
  }

  int first = 0;
  const int n = state == 1 ? s_scan->due(ms, &first) : 0;
  if (n) {
    int8_t dbm[Spectrum::kMaxPoints];
    const uint32_t us = micros();
    const bool ok = radio.peek(plan.first + (uint32_t)first * plan.step, plan.step, n, dbm, s_settle_us);
    const uint32_t took = micros() - us;
    ms = millis();
    Lock lock;
    if (ok) s_scan->measured(dbm, n, took, ms); else s_scan->failed(ms);
  }
  Lock lock;
  s_scan->tick(ms);
}

}  // namespace SpectrumService

// ---- WebConfigServer route (registered in WebConfigServer.cpp) ----
// ?since=N rows after number N; ?band=0|1 chooses the range for everybody who watches.
void WebConfigServer::handleSpectrum(AsyncWebServerRequest* req) {
  using namespace SpectrumService;
  if (_mode == MODE_OFF) { req->send(503); return; }
  if (!checkAuth(req)) { req->send(401, "application/json", "{\"error\":\"auth\"}"); return; }
  _last_activity = millis();
  if (!s_supported) { req->send(501, "application/json", "{\"error\":\"This radio cannot do this\"}"); return; }
  if (req->hasParam("band")) s_band = req->getParam("band")->value() == "1";
  if (req->hasParam("settle")) s_settle_us = constrain(req->getParam("settle")->value().toInt(), 0, 3000);
  const uint32_t since = req->hasParam("since") ? strtoul(req->getParam("since")->value().c_str(), NULL, 10) : 0;
  s_asked = millis();
  s_wanted = true;

  std::unique_ptr<char[]> text(new (std::nothrow) char[Spectrum::kReplySize]);
  if (!text) { req->send(503, "application/json", "{\"error\":\"no memory\"}"); return; }
  NodeStatistics::Writer w(text.get(), Spectrum::kReplySize - 1);
  {
    Lock lock;
    if (s_scan) s_scan->json(w, since, millis()); else w.put("{\"seq\":0,\"rows\":[]}");   // about to start
  }
  if (!w.ok()) { req->send(500, "application/json", "{\"error\":\"reply too long\"}"); return; }
  text[w.size()] = 0;
  req->send(200, "application/json", text.get());
}

#endif  // WITH_STATISTICS
