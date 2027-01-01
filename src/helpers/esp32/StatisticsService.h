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

class AsyncWebServerRequest;

namespace StatisticsService {

bool begin(FILESYSTEM* fs, const uint8_t* pub_key);   // allocates and loads the saved statistics
bool available();

void onRx(uint32_t now, const mesh::Packet* pkt, int len, int rssi, uint8_t sf, uint32_t air_ms,
          uint8_t gain = 0, int32_t freq_hz = NodeStatistics::kNoFreq);   // see NodeStatistics::Packet
void onTx(uint32_t now, const mesh::Packet* pkt, int len, uint8_t sf, uint32_t air_ms);
void onRxFail(uint32_t now, const RxFail::Entry& e);
void onRxUnread(uint32_t now, uint32_t n);          // packet starts the radio could not read
void onTxFail();
void setOwnFreq(const int32_t f[3]);   // the node's own frequency error (ClockRef.h): Hz, how exact in Hz, hours measured
void setChipTemp(int16_t now10, int16_t low10, int16_t high10);   // of the radio chip (ChipInsight.h), tenths of a degree
void setRadio(uint32_t forced, const RxTiming& t, const uint32_t* rejected = NULL);   // rejected: RxReject::n   // Dispatcher::getNumForced(); once a minute
void onDecision(uint32_t now, NodeStatistics::Decision why, uint8_t sf);   // about a received flood packet
void onAdvert(uint32_t now, const mesh::Packet* pkt, const mesh::Identity& id,
              const uint8_t* app_data, size_t app_data_len, bool shared, uint8_t sf);

void noteNoise(int noise, uint32_t khz = 0);   // call often; kept every 5 seconds for the 5-minute median, and every second as the value of this moment (khz: the own channel)
void setNoiseSecondBand(bool known, int floor, int peak);   // the radio's second band (BandNoise.h), dBm
int noise(int raw);                 // the steadied value for showing
bool sampleDue();                    // true once a minute: then call onSample()
// tx_air_total: the node's running total in ms.
void onSample(uint32_t now, int noise, uint16_t batt_mv, uint32_t tx_air_total, const NodePrefs& prefs);

// What the owner decided about the proposals of the Improve view (helpers/ImproveKeep.h), in a file of its own.
bool keepApply(const char* args);    // main loop only: "ID KIND [VALUE [REPEATERS [RADIO]]]"; saved at once
size_t keepJson(char* out, size_t max);   // any task; "[]" when there is nothing
int keepCount();

void loop();                         // saves once an hour, a small piece per call
void saveNow();                      // main loop only; done by itself before an orderly reboot
void requestSave();                  // from any task: the main loop saves at once
bool savePending();                  // a requested save is not finished yet

// Backup and restore over the web page. The file is the one the node saves itself.
bool backupReady();                  // web task: true when a file saved within the last minute is there; otherwise asks for a save
bool backupSend(AsyncWebServerRequest* req);   // sends the newest saved file; false = there is none
size_t restoreLimit();               // an upload longer than this cannot be a statistics file of this node
void* restoreAlloc(size_t n);        // free() it, or hand it to restoreOffer()
bool restoreOffer(void* data, size_t len);   // web task: takes the buffer over; false = one is being worked on
int restoreState();                  // 0 nothing, 1 waiting for the main loop, 2 taken over, 3 not a statistics file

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
