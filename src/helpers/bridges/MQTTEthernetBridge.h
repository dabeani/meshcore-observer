#pragma once

// MQTTBridge for nRF52 boards with a RAK13800 (W5100S) Ethernet module.
//
// Included by MQTTBridge.h on non-ESP builds, so MyMesh, CommonCLI and
// AlertReporter use the same class name and public API as the ESP32 bridge.
// Settings come from the same MQTTPrefs (/mqtt.json) and the same observer CLI.
//
// Differences from the ESP32 bridge:
//  - Plain MQTT over TCP only (PubSubClient on EthernetClient). There is no TLS
//    stack, so wss:// and mqtts:// presets report "no-tls" and never connect.
//    Use a custom slot (or a plain mqtt:// preset) pointing at your own broker.
//  - Runs from the main loop (MyMesh::loop -> bridge->loop()) instead of a
//    FreeRTOS task. Connection attempts back off so a dead broker does not keep
//    blocking the mesh loop.
//  - Ethernet link bring-up (DHCP) is owned by EthernetCLI.h; main.cpp reports
//    it via setNetworkReady(). The link.*/wifi.status commands and the network
//    alert timer report the Ethernet link.
//  - The W5100S has 4 sockets (telnet CLI, DHCP/DNS/NTP share them), so only
//    MQTT_ETH_MAX_ACTIVE_SLOTS brokers (default 1) connect at the same time.

#include "MeshCore.h"
#include "helpers/bridges/BridgeBase.h"
#include "helpers/MQTTPacketFilter.h"
#include "helpers/MQTTPresets.h"
#include "helpers/AlertFaultPolicy.h"
#include "helpers/MQTTPayloadBuilder.h"   // MQTTConnHealth
#include "helpers/NetworkPolicy.h"
#include <ArduinoJson.h>
#include <IPAddress.h>

#if defined(MQTT_DEBUG) && defined(ARDUINO)
  #include <Arduino.h>
  #define MQTT_DEBUG_PRINT(F, ...) do { Serial.printf("MQTT: " F, ##__VA_ARGS__); } while(0)
  #define MQTT_DEBUG_PRINTLN(F, ...) do { Serial.printf("MQTT: " F "\n", ##__VA_ARGS__); } while(0)
#else
  #define MQTT_DEBUG_PRINT(...) {}
  #define MQTT_DEBUG_PRINTLN(...) {}
#endif

#ifdef WITH_MQTT_BRIDGE

#ifndef MQTT_ETH_MAX_ACTIVE_SLOTS
#define MQTT_ETH_MAX_ACTIVE_SLOTS 1
#endif

// Periodic neighbors publication (set mqtt.neighbors on). ESP32 gates this on
// PSRAM because the TLS stack competes for internal RAM; the nRF52840 has no TLS
// stack and 256 KB RAM, so it is on whenever the repeater keeps a neighbour table.
#if defined(MAX_NEIGHBOURS) && MAX_NEIGHBOURS > 0
#define WITH_MQTT_NEIGHBORS 1
#endif

class PubSubClient;
class EthernetClient;

class MQTTBridge : public BridgeBase {
public:
  // Max NTP servers in a try-list: 1 custom primary + the built-in fallbacks.
  static const int kMaxNtpServers = 6;

private:
  struct MQTTSlot {
    const MQTTPresetDef* preset;    // MQTT_PRESETS[] entry, nullptr for custom/none
    bool enabled;                   // preset is not "none"
    bool connected;
    bool initial_connect_done;      // at least one connect attempt was made
    const char* unsupported;        // non-null: slot can never connect on this board (reason)
    char host[64];                  // resolved broker host (preset URL or custom host)
    uint16_t port;
    EthernetClient* net;
    PubSubClient* client;
    uint8_t backoff;                // index into the reconnect backoff table
    unsigned long next_attempt_ms;
    unsigned long connected_at_ms;
    unsigned long current_outage_started_ms;  // 0 while connected (AlertReporter)
    uint32_t disconnect_count;
    unsigned long first_disconnect_time;
    int last_state;                 // PubSubClient::state() after the last failure
    unsigned long last_error_time;
    unsigned long publish_ok;
    unsigned long publish_err;
    // Connect attempts that never reached CONNACK, since boot. Never reset by
    // configureSlot(), so the status message's connect_failures stays monotonic.
    uint32_t connect_failures;
  };
  MQTTSlot _slots[RUNTIME_MQTT_SLOTS];

  char _origin[32];
  char _iata[8];
  char _device_id[65];
  char _firmware_version[64];
  char _board_model[64];
  char _build_date[32];
  unsigned long _last_status_publish;
  unsigned long _last_status_retry;  // non-zero: last publish failed, retry after STATUS_RETRY_INTERVAL

  // Full packet copies: the Dispatcher frees the packet right after logRx()/logTx().
  struct QueuedPacket {
    mesh::Packet packet_copy;
    bool is_tx;
    float snr;
    float rssi;
    uint8_t raw_data[256];
    uint8_t raw_len;
    uint8_t retry_attempts;     // MQTTPacketQueuePolicy QoS0 resend attempts
    uint32_t next_retry_ms;
  };
#ifndef MQTT_ETH_QUEUE_SIZE
  static const int MAX_QUEUE_SIZE = 8;
#else
  static const int MAX_QUEUE_SIZE = MQTT_ETH_QUEUE_SIZE;
#endif
  QueuedPacket _queue[MAX_QUEUE_SIZE];
  int _queue_head;
  int _queue_count;
  unsigned long _dropped_packets;
  unsigned long _filtered_packets;
  unsigned long _bad_sig_adverts;   // RX adverts dropped by mqtt.advert.verify
  unsigned long _queue_disconnected_since;  // 0 = a broker is connected

  // Raw radio bytes of the packet currently being received (logRxRaw runs just
  // before logRx for the same packet, both on the loop task).
  uint8_t _staged_raw[256];
  int _staged_raw_len;
  float _staged_snr;
  float _staged_rssi;
  bool _staged_raw_valid;

  static const size_t PUBLISH_JSON_BUFFER_SIZE = 2048;
  static const size_t STATUS_JSON_BUFFER_SIZE = 768;
  char _json_buffer[PUBLISH_JSON_BUFFER_SIZE];
  JsonDocument _json_doc;

#if defined(WITH_MQTT_NEIGHBORS)
  char* _neighbors_json_buffer;     // NEIGHBORS_JSON_BUFFER_SIZE, allocated on first publish
  size_t _neighbors_publish_len;
  bool _neighbors_publish_pending;
  uint8_t _neighbors_publish_slots;
  enum NeighborsResult : uint8_t { NBR_RESULT_NONE, NBR_RESULT_OK, NBR_RESULT_FAIL };
  uint8_t _neighbors_last_result;
  uint8_t _neighbors_phase;
  uint32_t _neighbors_secs_until_next;
  bool publishNeighbors();
#endif

  // NTP (plain SNTP over EthernetUDP; sets the node RTC)
  bool _ntp_synced;
  unsigned long _last_ntp_attempt;
  unsigned long _last_ntp_sync;
  bool _ntp_force_requested;
  int _ntp_next_server;
  struct NtpDiagResult {
    char server[64];
    bool ok;
    uint32_t epoch;
  };
  NtpDiagResult _ntp_diag_results[kMaxNtpServers];
  int _ntp_diag_count;

  mesh::LocalIdentity* _identity;
  mesh::Dispatcher* _dispatcher;
  mesh::Radio* _radio;
  mesh::MainBoard* _board;
  mesh::MillisecondClock* _ms;
  MQTTPrefs* _obs;

  enum MQTTMessageType { MSG_STATUS, MSG_PACKETS, MSG_RAW, MSG_NEIGHBORS };
  bool buildTopicForSlot(int index, MQTTMessageType type, char* topic_buf, size_t buf_size) const;
  uint8_t eligiblePacketSlots(uint8_t packet_type, MQTTMessageType type) const;
  bool shouldQueuePacketType(uint8_t packet_type, bool& filtered) const;
  bool isIATAValid() const;
  bool isSlotReady(int index) const;

  void configureSlot(int index);
  void teardownSlot(int index);
  void maintainSlots(unsigned long now);
  bool connectSlot(int index);
  void markSlotDown(int index, unsigned long now);
  bool publishToSlot(int index, const char* topic, const char* payload, size_t len, bool retained);
  // Streams a payload larger than the PubSubClient buffer (neighbors snapshot).
  bool publishLargeToSlot(int index, const char* topic, const char* payload, size_t len, bool retained);
  void refreshOrigin();
  void currentTimestamp(char* buf, size_t buf_size) const;
  int buildStatusJson(char* buf, size_t buf_size);
  MQTTConnHealth collectConnHealth() const;
  bool publishStatus();
  void publishStatusToSlot(int index);
  bool publishPacket(QueuedPacket& item, bool& has_eligible_target);
  bool publishRaw(QueuedPacket& item, bool& has_eligible_target);
  void queuePacket(mesh::Packet* packet, bool is_tx);
  void processQueue(unsigned long now);
  bool ntpQuery(const char* server, uint32_t& epoch_out);
  bool syncNtpStep(bool force);

public:
  MQTTBridge(NodePrefs* prefs, MQTTPrefs* obs, mesh::PacketManager* mgr, mesh::RTCClock* rtc,
             mesh::LocalIdentity* identity);

  void begin() override;
  void end() override;
  void loop() override;
  void onPacketReceived(mesh::Packet* packet) override;
  void sendPacket(mesh::Packet* packet) override;

  void setSlotPreset(int slot_index, const char* preset_name);
  void setDeviceID(const char* device_id);
  void setFirmwareVersion(const char* firmware_version);
  void setBoardModel(const char* board_model);
  void setBuildDate(const char* build_date);
  void storeRawRadioData(const uint8_t* raw_data, int len, float snr, float rssi);
  void setStatsSources(mesh::Dispatcher* dispatcher, mesh::Radio* radio,
                       mesh::MainBoard* board, mesh::MillisecondClock* ms);

  // Self-heal sampling accessors (ObserverSelfHeal.h), same names as ESP32.
  bool isNetworkUp() const;
  int connectedSlotCount() const;
  // Enabled, configured slots whose last CONNACK was not a refusal.
  uint8_t candidateSlotCount() const;
  // PubSubClient sessions are rebuilt on every connect; nothing is quarantined.
  bool anyClientQuarantined() const { return false; }
  // No NTP reachability evidence is tracked here, so the self-heal
  // "all slots down while the internet is reachable" cause never fires.
  uint32_t ntpEvidenceAgeMs() const { return UINT32_MAX; }
  // `get mqtt.stacks`: the bridge runs on the loop task, there is no MQTT task.
  static void formatMqttStacksReply(char* buf, size_t bufsize);
  // `set mqtt.breaker.interval`: accepted for CLI parity. A dead broker is
  // retried by markSlotDown()'s own backoff; there is no circuit breaker here.
  static void setBreakerProbeMinutes(uint8_t minutes) { (void)minutes; }

  int getConnectedBrokers() const { return connectedSlotCount(); }
  int getQueueSize() const { return _queue_count; }
  bool isReady() const { return _initialized; }
  // Nothing to tear down asynchronously here; kept for API parity with ESP32.
  // end() runs on the loop task and finishes synchronously, so a stop is never
  // left unacknowledged and there is no late acknowledgement to poll for.
  bool canFlashAfterStop() const { return true; }
  bool isStopUnproven() const { return false; }
  bool stopAcknowledgedLate() const { return false; }
  void pollLateStopAck() {}
  static bool stopUnprovenLatched() { return false; }

  /** Called from main.cpp once DHCP has succeeded (EthernetCLI owns bring-up). */
  static void setNetworkReady(bool ready);
  /** DHCP done, cable up and an address held - whether or not the bridge runs. */
  static bool networkReady();
  /** Current Ethernet (DHCP) address; 0.0.0.0 while there is no lease. */
  static IPAddress localIP();

#if defined(WITH_MQTT_NEIGHBORS)
  // Same sizing as the ESP32 PSRAM builds (the whole MAX_NEIGHBOURS table).
  static const size_t NEIGHBORS_JSON_BUFFER_SIZE = 10240;
  static const size_t NEIGHBORS_DOC_POOL_BUDGET = 16384;
  static const int NEIGHBORS_MAX_PUBLISH_ENTRIES = MAX_NEIGHBOURS;

  /** Copy a finished neighbors JSON snapshot for publishing on the next loop pass. */
  // slot_mask: bit i publishes to slot i (mqttN.neighbors / preset opt-in).
  void requestPublishNeighbors(const char* json, size_t len, uint8_t slot_mask);

  enum NeighborsPhase : uint8_t {
    NBR_SCHEDULED,  // waiting for the next publish; secs_until_next is valid
    NBR_ACTIVE,     // zero-hop refresh or scope queries in flight
    NBR_DUE,        // publish is due, waiting on the bridge/link to come up
  };
  void setNeighborsSchedule(NeighborsPhase phase, uint32_t secs_until_next);
#endif

  // Per-slot outage accessors (AlertReporter)
  unsigned long getSlotCurrentOutageStartMs(int slot_index) const;
  bool isSlotEnabledAndAttempted(int slot_index) const;
  const char* getSlotPresetName(int slot_index) const;
  static int getRuntimeSlotCount() { return RUNTIME_MQTT_SLOTS; }
  static int getMaxActiveSlots() { return MQTT_ETH_MAX_ACTIVE_SLOTS; }

  static void getEffectiveMqttOrigin(const NodePrefs* np, const MQTTPrefs* obs, char* buf, size_t buf_size);
  static const char* effectiveNtpPrimary(const MQTTPrefs* obs);
  /** Queue a forced NTP sync for the next loop pass. */
  bool requestForcedNtpSync(uint32_t timeout_ms = 0);
  /** Probe every configured NTP server (blocking, ~1.5 s per unreachable server). */
  bool ntpDiag(char* reply, size_t reply_size, bool verbose);

  static void formatMqttStatusReply(char* buf, size_t bufsize, const MQTTPrefs* obs);
  static void formatMqttStatsReply(char* buf, size_t bufsize);
  static void formatSlotDiagReply(char* buf, size_t bufsize, int slot_index);
  /** Ethernet link line for `get wifi.status` / `get eth.link`. */
  static void formatNetworkStatusReply(char* buf, size_t bufsize);

  struct SlotStatusSnapshot {
    const char* name;
    const char* state;
    unsigned long publish_ok;
    unsigned long publish_err;
    uint16_t filter_mask;
  };
  static bool getSlotStatusSnapshot(int slot_index, SlotStatusSnapshot* out);
  /** True when at least one slot could connect on this board (plain MQTT + host). */
  static bool isConfigValid(const MQTTPrefs* obs);

  // Ethernet link outage for AlertReporter's network-fault timer.
  AlertFaultPolicy::OutageSnapshot getNetworkOutageSnapshot() const;
  NetworkMedium getNetworkAlertMedium() const { return NetworkMedium::Ethernet; }

  // "WiFi" accessors report the Ethernet link so AlertReporter and the CLI work unchanged.
  static unsigned long getWifiConnectedAtMillis();
  static uint8_t getLastWifiDisconnectReason();
  static unsigned long getLastWifiDisconnectTime();
  static const char* wifiReasonStr(uint8_t reason);
};

#endif // WITH_MQTT_BRIDGE
