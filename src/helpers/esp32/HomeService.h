#pragma once

// Direct local access for Home Assistant, status LED and screen settings (LOCAL
// ADDITION, not in upstream). Overview: src/helpers/HomeSettings.h. Everything here is
// called from the loop task, except what the web server calls inside the .cpp.

#ifdef WITH_HOME_ASSISTANT

#include <helpers/HomeSettings.h>
#include <helpers/IdentityStore.h>   // FILESYSTEM

class AsyncWebServer;

namespace HomeService {

// What only MyMesh knows. Counters run since the last restart.
struct Status {
  const char* name; const char* firmware; const char* board; const char* reset_reason;
  float freq, bw;
  uint8_t sf, cr; const uint8_t* extra_sf;   // 4 entries, 0 = unused; or NULL
  int8_t tx_power;
  bool repeat, cad;
  uint16_t errors;                           // Dispatcher's ERR_EVENT_ flags
  uint32_t direct_dups, flood_dups;
  uint32_t watchdog, rejected;               // radio watchdog restarts; received without error but unusable
  uint16_t neighbours;
  struct Cad { uint8_t sf, raise; uint32_t scans, busy, cut; } checks[8];
  int n_checks;
  double lat, lon;                           // 0,0 = not set
  float cpu_temp;                            // NAN = unknown
  float radio_temp;                          // of the radio chip (ChipInsight.h); NAN = unknown
  int32_t gain_reduced;                      // hundredths of a percent of the time the receiver had turned itself down; -1 = unknown
};

void begin(FILESYSTEM* fs, const uint8_t* pub_key);
const Home::Settings& settings();            // loop task only

// CLI: led, led.flash, display.mode, display.brightness, ha.key. True if it was one of them.
bool command(uint32_t sender_timestamp, const char* cmd, char* reply);

void onTelemetry(const uint8_t* lpp, uint8_t len);   // the node's own sensors, CayenneLPP
bool snapshotDue();                          // then call snapshot()
void snapshot(const Status& s, const char* stats_json);
void loop(bool sending, uint32_t received);

void registerRoutes(AsyncWebServer* server);

}  // namespace HomeService

#endif
