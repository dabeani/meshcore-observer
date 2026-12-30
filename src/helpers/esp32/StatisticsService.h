#pragma once

// Firmware side of the portal's Statistics tab (LOCAL ADDITION, not in upstream).
// Overview: src/helpers/NodeStatistics.h. Everything here is called from the loop
// task except Reply, which the web server uses from its own task.
// Needs PSRAM, or -D STATISTICS_COMPACT=1; otherwise begin() returns false and every
// other call does nothing.

#ifdef WITH_STATISTICS

#include <Mesh.h>
#include <memory>
#include <helpers/CommonCLI.h>        // NodePrefs
#include <helpers/IdentityStore.h>   // FILESYSTEM
#include <helpers/NodeStatistics.h>

namespace StatisticsService {

bool begin(FILESYSTEM* fs, const uint8_t* pub_key);   // allocates and loads the saved statistics
bool available();

void onRx(uint32_t now, const mesh::Packet* pkt, int len, int rssi, uint8_t sf, uint32_t air_ms,
          uint8_t gain = 0, int32_t freq_hz = NodeStatistics::kNoFreq);   // see NodeStatistics::Packet
void onTx(uint32_t now, const mesh::Packet* pkt, int len, uint8_t sf, uint32_t air_ms);
void onRxFail(uint32_t now, const RxFail::Entry& e);
void onRxUnread(uint32_t now, uint32_t n);          // packet starts the radio could not read
void onTxFail();
void setRadio(uint32_t forced, const RxTiming& t);   // Dispatcher::getNumForced(); once a minute
void onDecision(uint32_t now, NodeStatistics::Decision why, uint8_t sf);   // about a received flood packet
void onAdvert(uint32_t now, const mesh::Packet* pkt, const mesh::Identity& id,
              const uint8_t* app_data, size_t app_data_len, bool shared, uint8_t sf);

void noteNoise(int noise);         // call often; kept every 5 seconds for the 5-minute median
int noise(int raw);                 // the steadied value for showing
bool sampleDue();                    // true once a minute: then call onSample()
// tx_air_total: the node's running total in ms.
void onSample(uint32_t now, int noise, uint16_t batt_mv, uint32_t tx_air_total, const NodePrefs& prefs);

void loop();                         // saves once an hour, a small piece per call
void saveNow();                      // main loop only; done by itself before an orderly reboot
void requestSave();                  // from any task: the main loop saves at once
bool savePending();                  // a requested save is not finished yet

// One answer to /api/statistics, produced while it is sent. Only when available().
class Reply {
  std::unique_ptr<NodeStatistics::JsonReader> _reader;
public:
  // part: "live", "nodes", "history" or "flows"; since: see NodeStatistics::Cursor.
  Reply(const char* part, uint32_t since);
  bool ok() const { return _reader != nullptr; }
  size_t read(uint8_t* out, size_t max);   // 0 = finished
};

}  // namespace StatisticsService

#endif
