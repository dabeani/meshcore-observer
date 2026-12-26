// nRF52 + RAK13800 (W5100S) MQTT observer bridge. See MQTTEthernetBridge.h.

#include "MQTTBridge.h"

#if defined(WITH_MQTT_BRIDGE) && !defined(ESP_PLATFORM)

#include "../MQTTMessageBuilder.h"
#include "../MQTTPacketQueuePolicy.h"
#include "../MQTTReplyFormat.h"
#include "../MQTTTopicRouter.h"
#include "../TxtDataHelpers.h"
#include "../AdvertSignature.h"
#include <PubSubClient.h>
#include <RAK13800_W5100S.h>
#include <Dns.h>
#include <math.h>
#include <strings.h>
#include <sys/time.h>

// ---------------------------------------------------------------------------
// Module state shared with the static CLI formatters
// ---------------------------------------------------------------------------

static MQTTBridge* s_instance = nullptr;
static mesh::RTCClock* s_rtc = nullptr;

static volatile bool s_network_ready = false;   // DHCP done (set by main.cpp)
static unsigned long s_net_connected_at = 0;    // millis() link became usable, 0 = down
static unsigned long s_net_disconnect_time = 0;
static uint8_t s_net_disconnect_reason = 0;     // see wifiReasonStr()

static const uint8_t NET_REASON_LINK_DOWN = 1;
static const uint8_t NET_REASON_NO_LEASE = 2;

// newlib's gettimeofday() backs onto this syscall; the nosys stub returns -1, so
// MQTTMessageBuilder would stamp every packet with 1970. Serve the node RTC
// instead (NTP-synced by this bridge, or set with the `clock` commands).
extern "C" int _gettimeofday(struct timeval* tv, void* tz) {
  (void)tz;
  if (tv) {
    tv->tv_sec = s_rtc ? (time_t)s_rtc->getCurrentTime() : 0;
    tv->tv_usec = 0;
  }
  return 0;
}

static const char* const kNtpBuiltinFallbacks[] = {
  "pool.ntp.org",
  "time.google.com",
  "time.cloudflare.com",
  "time.aws.com",
  "time.nist.gov",
};
static constexpr int kNtpBuiltinFallbackCount =
    (int)(sizeof(kNtpBuiltinFallbacks) / sizeof(kNtpBuiltinFallbacks[0]));
static_assert(MQTTBridge::kMaxNtpServers >= 1 + kNtpBuiltinFallbackCount,
              "kMaxNtpServers must hold the custom primary plus all built-in fallbacks");

static int fillNtpServerList(const MQTTPrefs* prefs, const char* servers[]) {
  int count = 0;
  if (prefs && prefs->mqtt_ntp_server[0] != '\0') {
    servers[count++] = prefs->mqtt_ntp_server;
  }
  for (int i = 0; i < kNtpBuiltinFallbackCount && count < MQTTBridge::kMaxNtpServers; i++) {
    bool dup = false;
    for (int j = 0; j < count; j++) {
      if (strcasecmp(servers[j], kNtpBuiltinFallbacks[i]) == 0) { dup = true; break; }
    }
    if (!dup) servers[count++] = kNtpBuiltinFallbacks[i];
  }
  return count;
}

static const unsigned long NTP_RESYNC_INTERVAL_MS = 3600000UL;  // hourly once synced
static const unsigned long NTP_RETRY_INTERVAL_MS = 30000UL;     // until first sync
static const unsigned long NTP_REPLY_TIMEOUT_MS = 1500UL;
static const uint32_t NTP_UNIX_OFFSET = 2208988800UL;
static const uint32_t NTP_MIN_VALID_EPOCH = 1700000000UL;       // 2023-11: rejects junk replies

static const unsigned long RECONNECT_BACKOFF_MS[] = { 5000, 15000, 30000, 60000, 120000, 300000 };
static const uint8_t RECONNECT_BACKOFF_STEPS =
    (uint8_t)(sizeof(RECONNECT_BACKOFF_MS) / sizeof(RECONNECT_BACKOFF_MS[0]));

static const unsigned long LINK_CHECK_INTERVAL_MS = 1000;
static const unsigned long STATUS_RETRY_INTERVAL_MS = 30000;  // same as the ESP32 bridge

// Effective MQTT origin: empty mqtt_origin follows node_name; otherwise mqtt_origin (quotes stripped).
static void applyEffectiveOrigin(const NodePrefs* np, const MQTTPrefs* obs, char* dest, size_t dest_size) {
  if (!np || !obs || !dest || dest_size == 0) return;
  if (obs->mqtt_origin[0] == '\0') {
    strncpy(dest, np->node_name, dest_size - 1);
  } else {
    strncpy(dest, obs->mqtt_origin, dest_size - 1);
  }
  dest[dest_size - 1] = '\0';
  StrHelper::stripSurroundingQuotes(dest, dest_size);
}

// Parses "[scheme://]host[:port][/path]". Returns false for a scheme this build
// can't speak (anything but plain mqtt://). port_out keeps its value when the
// string carries no port.
static bool parseBrokerEndpoint(const char* url, char* host_out, size_t host_size, uint16_t* port_out) {
  if (!url || !host_out || host_size == 0) return false;
  host_out[0] = '\0';
  const char* start = url;
  const char* scheme = strstr(url, "://");
  if (scheme) {
    size_t scheme_len = (size_t)(scheme - url);
    if (!(scheme_len == 4 && strncasecmp(url, "mqtt", 4) == 0) &&
        !(scheme_len == 3 && strncasecmp(url, "tcp", 3) == 0)) {
      return false;  // mqtts://, wss://, ws://, ssl:// need TLS/WebSocket
    }
    start = scheme + 3;
  }
  const char* end = start;
  while (*end && *end != '/' && *end != '?' && *end != '#') end++;
  const char* host_end = end;
  const char* colon = (const char*)memchr(start, ':', (size_t)(end - start));
  if (colon) {
    int p = atoi(colon + 1);
    if (p > 0 && p <= 65535 && port_out) *port_out = (uint16_t)p;
    host_end = colon;
  }
  size_t len = (size_t)(host_end - start);
  if (len == 0 || len >= host_size) return false;
  memcpy(host_out, start, len);
  host_out[len] = '\0';
  return true;
}

static const char* mqttStateStr(int state) {
  switch (state) {
    case -4: return "timeout";
    case -3: return "connection lost";
    case -2: return "connect failed (DNS/TCP)";
    case -1: return "disconnected";
    case 1:  return "bad protocol";
    case 2:  return "client id rejected";
    case 3:  return "broker unavailable";
    case 4:  return "bad username/password";
    case 5:  return "not authorized";
    default: return nullptr;
  }
}

// ---------------------------------------------------------------------------
// Construction / lifecycle
// ---------------------------------------------------------------------------

MQTTBridge::MQTTBridge(NodePrefs* prefs, MQTTPrefs* obs, mesh::PacketManager* mgr, mesh::RTCClock* rtc,
                       mesh::LocalIdentity* identity)
    : BridgeBase(prefs, mgr, rtc),
      _last_status_publish(0), _last_status_retry(0),
      _queue_head(0), _queue_count(0), _dropped_packets(0), _filtered_packets(0), _bad_sig_adverts(0),
      _queue_disconnected_since(0),
      _staged_raw_len(0), _staged_snr(0), _staged_rssi(0), _staged_raw_valid(false),
      _ntp_synced(false), _last_ntp_attempt(0), _last_ntp_sync(0), _ntp_force_requested(false),
      _ntp_next_server(0), _ntp_diag_count(0),
      _identity(identity), _dispatcher(nullptr), _radio(nullptr), _board(nullptr), _ms(nullptr),
      _obs(obs) {
  memset(_slots, 0, sizeof(_slots));
#if defined(WITH_MQTT_NEIGHBORS)
  _neighbors_json_buffer = nullptr;
  _neighbors_publish_len = 0;
  _neighbors_publish_pending = false;
  _neighbors_publish_slots = 0;
  _neighbors_last_result = NBR_RESULT_NONE;
  _neighbors_phase = NBR_SCHEDULED;
  _neighbors_secs_until_next = 0;
#endif
  _origin[0] = _iata[0] = _device_id[0] = '\0';
  _firmware_version[0] = _board_model[0] = _build_date[0] = '\0';
  s_rtc = rtc;
}

void MQTTBridge::begin() {
  if (_initialized) return;
  s_instance = this;
  strncpy(_iata, _obs->mqtt_iata, sizeof(_iata) - 1);
  _iata[sizeof(_iata) - 1] = '\0';
  for (int i = 0; _iata[i]; i++) _iata[i] = toupper(_iata[i]);
  refreshOrigin();
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) configureSlot(i);
  _queue_head = _queue_count = 0;
  _queue_disconnected_since = 0;
  _last_status_publish = millis();
  _last_status_retry = 0;
  _initialized = true;
  MQTT_DEBUG_PRINTLN("Ethernet bridge started (%d active slot max)", getMaxActiveSlots());
}

void MQTTBridge::end() {
  if (!_initialized) return;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    teardownSlot(i);
    delete _slots[i].client;
    delete _slots[i].net;
    _slots[i].client = nullptr;
    _slots[i].net = nullptr;
  }
  _queue_head = _queue_count = 0;
  _initialized = false;
  MQTT_DEBUG_PRINTLN("Ethernet bridge stopped");
}

void MQTTBridge::setNetworkReady(bool ready) {
  s_network_ready = ready;
}

bool MQTTBridge::networkReady() {
  if (!s_network_ready) return false;
  return Ethernet.linkStatus() != LinkOFF && Ethernet.localIP() != IPAddress(0, 0, 0, 0);
}

IPAddress MQTTBridge::localIP() {
  return s_network_ready ? Ethernet.localIP() : IPAddress(0, 0, 0, 0);
}

bool MQTTBridge::isNetworkUp() const {
  return networkReady();
}

// ---------------------------------------------------------------------------
// Slot configuration
// ---------------------------------------------------------------------------

void MQTTBridge::configureSlot(int index) {
  if (index < 0 || index >= RUNTIME_MQTT_SLOTS) return;
  teardownSlot(index);
  MQTTSlot& slot = _slots[index];
  slot.preset = nullptr;
  slot.enabled = false;
  slot.unsupported = nullptr;
  slot.host[0] = '\0';
  slot.port = 1883;
  slot.backoff = 0;
  slot.next_attempt_ms = 0;
  slot.initial_connect_done = false;
  slot.current_outage_started_ms = 0;

  const char* name = _obs->mqtt_slot_preset[index];
  if (name[0] == '\0' || strcmp(name, MQTT_PRESET_NONE) == 0) return;

  if (strcmp(name, MQTT_PRESET_CUSTOM) == 0) {
    slot.enabled = true;
    if (_obs->mqtt_slot_port[index] != 0) slot.port = _obs->mqtt_slot_port[index];
    if (_obs->mqtt_slot_host[index][0] == '\0') {
      slot.unsupported = "no host";
    } else if (!parseBrokerEndpoint(_obs->mqtt_slot_host[index], slot.host, sizeof(slot.host), &slot.port)) {
      slot.unsupported = "no-tls";
    }
    return;
  }

  const MQTTPresetDef* preset = findMQTTPreset(name);
  if (!preset) return;  // unknown name: behave like "none"
  slot.preset = preset;
  slot.enabled = true;
  if (preset->auth_type == MQTT_AUTH_JWT) {
    slot.unsupported = "no-tls";  // JWT presets are all wss:// endpoints
  } else if (!parseBrokerEndpoint(preset->server_url, slot.host, sizeof(slot.host), &slot.port)) {
    slot.unsupported = "no-tls";
  }
}

void MQTTBridge::setSlotPreset(int slot_index, const char* preset_name) {
  (void)preset_name;  // the CLI already stored it in MQTTPrefs
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return;
  // IATA/origin may have changed together with the slot settings
  strncpy(_iata, _obs->mqtt_iata, sizeof(_iata) - 1);
  _iata[sizeof(_iata) - 1] = '\0';
  for (int i = 0; _iata[i]; i++) _iata[i] = toupper(_iata[i]);
  configureSlot(slot_index);
  MQTT_DEBUG_PRINTLN("MQTT%d reconfigured: %s", slot_index + 1, _obs->mqtt_slot_preset[slot_index]);
}

void MQTTBridge::teardownSlot(int index) {
  MQTTSlot& slot = _slots[index];
  if (slot.client && slot.client->connected()) slot.client->disconnect();
  if (slot.net) slot.net->stop();
  slot.connected = false;
  slot.connected_at_ms = 0;
}

bool MQTTBridge::isIATAValid() const {
  return _iata[0] != '\0' && strcmp(_iata, "XXX") != 0;
}

bool MQTTBridge::isSlotReady(int index) const {
  const MQTTSlot& slot = _slots[index];
  if (!slot.enabled) return true;
  if (slot.preset) {
    if (slot.preset->topic_style == MQTT_TOPIC_MESHRANK) {
      if (_obs->mqtt_slot_token[index][0] == '\0') return false;
    } else if (!isIATAValid()) {
      return false;
    }
    if (mqttPresetNeedsSlotUsername(slot.preset) && _obs->mqtt_slot_username[index][0] == '\0') return false;
    if (mqttPresetNeedsSlotPassword(slot.preset) && _obs->mqtt_slot_password[index][0] == '\0') return false;
  } else if (_obs->mqtt_slot_topic[index][0] == '\0' && !isIATAValid()) {
    return false;  // default meshcore/{iata}/... topics need an IATA code
  }
  return true;
}

int MQTTBridge::connectedSlotCount() const {
  int n = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && _slots[i].connected) n++;
  }
  return n;
}

uint8_t MQTTBridge::candidateSlotCount() const {
  uint8_t n = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (_slots[i].enabled && isSlotReady(i)) n++;
  }
  return n;
}

void MQTTBridge::formatMqttStacksReply(char* buf, size_t bufsize) {
  if (buf == nullptr || bufsize == 0) return;
  snprintf(buf, bufsize, "> n/a (Ethernet bridge runs on the main loop, no MQTT task)");
}

// ---------------------------------------------------------------------------
// Connection maintenance
// ---------------------------------------------------------------------------

void MQTTBridge::markSlotDown(int index, unsigned long now) {
  MQTTSlot& slot = _slots[index];
  if (slot.connected) {
    slot.disconnect_count++;
    if (slot.first_disconnect_time == 0) slot.first_disconnect_time = now;
    if (slot.current_outage_started_ms == 0) slot.current_outage_started_ms = now;
    MQTT_DEBUG_PRINTLN("MQTT%d disconnected (state %d)", index + 1, slot.client ? slot.client->state() : 0);
  }
  if (slot.client) slot.last_state = slot.client->state();
  slot.last_error_time = now;
  if (slot.net) slot.net->stop();
  slot.connected = false;
  slot.connected_at_ms = 0;
  slot.next_attempt_ms = now + RECONNECT_BACKOFF_MS[0];
}

bool MQTTBridge::connectSlot(int index) {
  MQTTSlot& slot = _slots[index];
  if (!slot.net) slot.net = new EthernetClient();
  if (!slot.client && slot.net) slot.client = new PubSubClient(*slot.net);
  if (!slot.net || !slot.client) return false;

  slot.net->setConnectionTimeout(3000);
  slot.client->setServer(slot.host, slot.port);
  slot.client->setBufferSize(PUBLISH_JSON_BUFFER_SIZE + 256);
  slot.client->setKeepAlive(slot.preset && slot.preset->keepalive ? slot.preset->keepalive : 60);
  slot.client->setSocketTimeout(5);

  const char* user = nullptr;
  const char* pass = nullptr;
  if (slot.preset) {
    if (slot.preset->auth_type == MQTT_AUTH_USERPASS) {
      if (mqttPresetUsesDevicePubkeyUsername(slot.preset)) {
        user = _device_id;
      } else {
        user = slot.preset->userpass_username ? slot.preset->userpass_username : _obs->mqtt_slot_username[index];
      }
      pass = slot.preset->userpass_password ? slot.preset->userpass_password : _obs->mqtt_slot_password[index];
    }
  } else {
    if (_obs->mqtt_slot_username[index][0]) user = _obs->mqtt_slot_username[index];
    if (_obs->mqtt_slot_password[index][0]) pass = _obs->mqtt_slot_password[index];
  }
  if (user && user[0] == '\0') user = nullptr;
  if (!user) pass = nullptr;  // PubSubClient only sends a password with a username

  char client_id[24];
  snprintf(client_id, sizeof(client_id), "mc-%.16s-%d", _device_id, index + 1);

  MQTT_DEBUG_PRINTLN("MQTT%d connecting to %s:%u", index + 1, slot.host, (unsigned)slot.port);
  slot.initial_connect_done = true;
  unsigned long now = millis();
  if (slot.client->connect(client_id, user, pass)) {
    slot.connected = true;
    slot.connected_at_ms = now;
    slot.current_outage_started_ms = 0;
    slot.backoff = 0;
    slot.last_state = 0;
    MQTT_DEBUG_PRINTLN("MQTT%d connected", index + 1);
    if (_obs->mqtt_status_enabled) publishStatusToSlot(index);
    return true;
  }

  slot.last_state = slot.client->state();
  slot.last_error_time = now;
  slot.connect_failures++;
  if (slot.current_outage_started_ms == 0) slot.current_outage_started_ms = now;
  slot.net->stop();
  slot.next_attempt_ms = now + RECONNECT_BACKOFF_MS[slot.backoff];
  if (slot.backoff < RECONNECT_BACKOFF_STEPS - 1) slot.backoff++;
  MQTT_DEBUG_PRINTLN("MQTT%d connect failed (state %d), retry in %lus", index + 1, slot.last_state,
                     (slot.next_attempt_ms - now) / 1000);
  return false;
}

void MQTTBridge::maintainSlots(unsigned long now) {
  int active = 0;
  bool attempted = false;  // one blocking connect per loop pass keeps the mesh responsive
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    MQTTSlot& slot = _slots[i];
    if (!slot.enabled || slot.unsupported || !isSlotReady(i) || active >= getMaxActiveSlots()) {
      if (slot.connected) teardownSlot(i);
      continue;
    }
    active++;

    if (slot.connected) {
      if (slot.client->loop()) continue;
      markSlotDown(i, now);
    }
    if (!attempted && (long)(now - slot.next_attempt_ms) >= 0) {
      attempted = true;
      connectSlot(i);
    }
  }
}

void MQTTBridge::loop() {
  if (!_initialized) return;
  unsigned long now = millis();

  static unsigned long last_link_check = 0;
  static bool link_up = false;
  if (now - last_link_check >= LINK_CHECK_INTERVAL_MS || last_link_check == 0) {
    last_link_check = now;
    bool up = isNetworkUp();
    if (up && !link_up) {
      s_net_connected_at = now;
      s_net_disconnect_reason = 0;
      MQTT_DEBUG_PRINTLN("Ethernet link up");
    } else if (!up && link_up) {
      s_net_connected_at = 0;
      s_net_disconnect_time = now;
      s_net_disconnect_reason = s_network_ready ? NET_REASON_LINK_DOWN : NET_REASON_NO_LEASE;
      for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
        if (_slots[i].connected) markSlotDown(i, now);
      }
      MQTT_DEBUG_PRINTLN("Ethernet link down");
    }
    link_up = up;
  }

  if (link_up) {
    syncNtpStep(false);
    // Like the ESP32 bridge, brokers are only set up after the first NTP sync so
    // nothing is ever published with an unsynced timestamp.
    if (_ntp_synced) maintainSlots(now);
  }

  if (connectedSlotCount() == 0) {
    _last_status_retry = 0;
  } else if (_obs->mqtt_status_enabled) {
    unsigned long interval = _obs->mqtt_status_interval ? _obs->mqtt_status_interval : 300000UL;
    bool due = _last_status_retry != 0 ? (now - _last_status_retry >= STATUS_RETRY_INTERVAL_MS)
                                       : (now - _last_status_publish >= interval);
    if (due) {
      if (publishStatus()) {
        _last_status_publish = now;
        _last_status_retry = 0;
      } else {
        _last_status_retry = now;
        MQTT_DEBUG_PRINTLN("Status publish failed, will retry in %lu ms", STATUS_RETRY_INTERVAL_MS);
      }
    }
  }

#if defined(WITH_MQTT_NEIGHBORS)
  if (_neighbors_publish_pending) {
    bool ok = publishNeighbors();
    _neighbors_last_result = ok ? NBR_RESULT_OK : NBR_RESULT_FAIL;
    _neighbors_publish_pending = false;
    MQTT_DEBUG_PRINTLN("Neighbors publish %s (%u bytes)", ok ? "ok" : "failed", (unsigned)_neighbors_publish_len);
  }
#endif

  processQueue(now);
}

// ---------------------------------------------------------------------------
// Topics and publishing
// ---------------------------------------------------------------------------

bool MQTTBridge::buildTopicForSlot(int index, MQTTMessageType type, char* topic_buf, size_t buf_size) const {
  if (!mqttTopicSlotIndexValid(index, RUNTIME_MQTT_SLOTS)) return false;
  const MQTTSlot& slot = _slots[index];
  if (slot.preset) {
    MQTTTopicRouteStyle style = (slot.preset->topic_style == MQTT_TOPIC_MESHRANK)
        ? MQTT_ROUTE_MESHRANK : MQTT_ROUTE_MESHCORE;
    return mqttBuildPublicationTopic(style, (int)type, nullptr, _iata, _device_id,
                                     _obs->mqtt_slot_token[index], topic_buf, buf_size);
  }
  if (_obs->mqtt_slot_topic[index][0] != '\0') {
    return mqttBuildPublicationTopic(MQTT_ROUTE_CUSTOM, (int)type, _obs->mqtt_slot_topic[index],
                                     _iata, _device_id, _obs->mqtt_slot_token[index], topic_buf, buf_size);
  }
  return mqttBuildPublicationTopic(MQTT_ROUTE_MESHCORE, (int)type, nullptr, _iata, _device_id,
                                   _obs->mqtt_slot_token[index], topic_buf, buf_size);
}

uint8_t MQTTBridge::eligiblePacketSlots(uint8_t packet_type, MQTTMessageType type) const {
  if (type != MSG_PACKETS && type != MSG_RAW) return 0;
  uint8_t eligible = 0;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; ++i) {
    const bool usable = _slots[i].enabled && !_slots[i].unsupported;
    const uint16_t mask = _obs->mqtt_slot_packet_filter[i];
    if (!MQTTPacketFilter::slotCandidate(usable, mask, packet_type)) continue;
    const bool topic_ok = buildTopicForSlot(i, type, topic, sizeof(topic));
    if (MQTTPacketFilter::slotEligible(usable, topic_ok, mask, packet_type)) {
      eligible |= (uint8_t)(1u << i);
    }
  }
  return eligible;
}

bool MQTTBridge::shouldQueuePacketType(uint8_t packet_type, bool& filtered) const {
  filtered = false;
  uint16_t masks[RUNTIME_MQTT_SLOTS];
  bool enabled[RUNTIME_MQTT_SLOTS];
  bool any_enabled = false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; ++i) {
    masks[i] = _obs->mqtt_slot_packet_filter[i];
    enabled[i] = _slots[i].enabled && !_slots[i].unsupported;
    any_enabled = any_enabled || enabled[i];
  }
  if (!any_enabled) return false;
  if (MQTTPacketFilter::allows(MQTTPacketFilter::enabledUnion(masks, enabled, RUNTIME_MQTT_SLOTS),
                               packet_type)) {
    return true;
  }
  filtered = true;
  return false;
}

bool MQTTBridge::publishToSlot(int index, const char* topic, const char* payload, size_t len, bool retained) {
  MQTTSlot& slot = _slots[index];
  if (!slot.client || !slot.connected) return false;
  bool ok = slot.client->publish(topic, (const uint8_t*)payload, (unsigned int)len, retained);
  if (ok) {
    slot.publish_ok++;
  } else {
    slot.publish_err++;
    if (!slot.client->connected()) markSlotDown(index, millis());
  }
  return ok;
}

bool MQTTBridge::publishLargeToSlot(int index, const char* topic, const char* payload, size_t len,
                                    bool retained) {
  MQTTSlot& slot = _slots[index];
  if (!slot.client || !slot.connected) return false;
  bool ok = slot.client->beginPublish(topic, (unsigned int)len, retained) &&
            slot.client->write((const uint8_t*)payload, len) == len &&
            slot.client->endPublish() == 1;
  if (ok) {
    slot.publish_ok++;
  } else {
    slot.publish_err++;
    if (!slot.client->connected()) markSlotDown(index, millis());
  }
  return ok;
}

void MQTTBridge::refreshOrigin() {
  applyEffectiveOrigin(_prefs, _obs, _origin, sizeof(_origin));
}

void MQTTBridge::currentTimestamp(char* buf, size_t buf_size) const {
  time_t now = _rtc ? (time_t)_rtc->getCurrentTime() : 0;
  MQTTMessageBuilder::formatIsoTimestampForMqtt(now, 0, nullptr, buf, buf_size);
}

int MQTTBridge::buildStatusJson(char* buf, size_t buf_size) {
  refreshOrigin();
  char timestamp[40];
  currentTimestamp(timestamp, sizeof(timestamp));
  char radio_info[64];
  snprintf(radio_info, sizeof(radio_info), "%.6f,%.1f,%d,%d",
           _prefs->freq, _prefs->bw, _prefs->sf, _prefs->cr);
  char client_version[80];
  snprintf(client_version, sizeof(client_version), "meshcore/%s", _firmware_version);

  int battery_mv = -1, uptime_secs = -1, errors = -1, noise_floor = -999;
  int tx_air_secs = -1, rx_air_secs = -1, recv_errors = -1, packets_sent = -1, packets_received = -1;
  if (_board) battery_mv = _board->getBattMilliVolts();
  if (_ms) uptime_secs = _ms->getMillis() / 1000;
  if (_dispatcher) {
    errors = _dispatcher->getErrFlags();
    tx_air_secs = _dispatcher->getTotalAirTime() / 1000;
    rx_air_secs = _dispatcher->getReceiveAirTime() / 1000;
    packets_sent = (int)(_dispatcher->getNumSentFlood() + _dispatcher->getNumSentDirect());
    packets_received = (int)(_dispatcher->getNumRecvFlood() + _dispatcher->getNumRecvDirect());
  }
  if (_radio) {
    noise_floor = (int16_t)_radio->getNoiseFloor();
    recv_errors = (int)_radio->getPacketsRecvErrors();
  }

  return MQTTMessageBuilder::buildStatusMessage(
    _json_doc, _origin, _device_id, _board_model, _firmware_version, radio_info,
    client_version, "online", timestamp, buf, buf_size,
    battery_mv, uptime_secs, errors, _queue_count, noise_floor,
    tx_air_secs, rx_air_secs, recv_errors, dbgHeapFree(),
    packets_sent, packets_received,
    _prefs->disable_fwd ? "off" : "on", collectConnHealth());
}

// Same contract as the ESP32 bridge: slots_up/slots_total over enabled, ready
// slots, the longest timed outage, and lifetime connect failures. There is no
// circuit breaker here (slots_breaker 0) and no internal/PSRAM split to report
// a largest block for, so heap_largest is omitted.
MQTTConnHealth MQTTBridge::collectConnHealth() const {
  MQTTConnHealth health;
  health.slots_up = 0;
  health.slots_total = 0;
  const unsigned long now = millis();
  unsigned long worst_outage_ms = 0;
  bool any_outage_timed = false;
  uint32_t connect_failures = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const MQTTSlot& slot = _slots[i];
    connect_failures += slot.connect_failures;   // summed before the skip: never goes backwards
    if (!slot.enabled || !isSlotReady(i)) continue;
    health.slots_total++;
    if (slot.connected) {
      health.slots_up++;
      continue;
    }
    if (slot.current_outage_started_ms != 0) {
      const unsigned long outage_ms = now - slot.current_outage_started_ms;
      if (!any_outage_timed || outage_ms > worst_outage_ms) {
        worst_outage_ms = outage_ms;
        any_outage_timed = true;
      }
    }
  }
  if (any_outage_timed) health.worst_outage_secs = (int)(worst_outage_ms / 1000UL);
  health.connect_failures = connect_failures > (uint32_t)INT32_MAX ? INT32_MAX : (int)connect_failures;
  health.slots_breaker = 0;
  return health;
}

void MQTTBridge::publishStatusToSlot(int index) {
  char topic[128];
  if (!buildTopicForSlot(index, MSG_STATUS, topic, sizeof(topic))) return;
  int len = buildStatusJson(_json_buffer, STATUS_JSON_BUFFER_SIZE);
  if (len <= 0) return;
  bool retain = _slots[index].preset ? _slots[index].preset->allow_retain : false;
  if (!publishToSlot(index, topic, _json_buffer, (size_t)len, retain)) {
    MQTT_DEBUG_PRINTLN("MQTT%d status publish failed", index + 1);
  }
}

bool MQTTBridge::publishStatus() {
  int len = buildStatusJson(_json_buffer, STATUS_JSON_BUFFER_SIZE);
  if (len <= 0) return false;
  bool published = false;
  bool wanted = false;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!_slots[i].connected) continue;
    if (!buildTopicForSlot(i, MSG_STATUS, topic, sizeof(topic))) continue;
    wanted = true;
    bool retain = _slots[i].preset ? _slots[i].preset->allow_retain : false;
    if (publishToSlot(i, topic, _json_buffer, (size_t)len, retain)) published = true;
  }
  if (published) MQTT_DEBUG_PRINTLN("Status published");
  return published || !wanted;
}

bool MQTTBridge::publishPacket(QueuedPacket& item, bool& has_eligible_target) {
  mesh::Packet* packet = &item.packet_copy;
  const uint8_t eligible = eligiblePacketSlots(packet->getPayloadType(), MSG_PACKETS);
  has_eligible_target = eligible != 0;
  if (!eligible) return false;
  refreshOrigin();

  int len;
  if (item.raw_len > 0) {
    float score = (_radio && !item.is_tx) ? _radio->packetScore(item.snr, item.raw_len) : NAN;
    len = MQTTMessageBuilder::buildPacketJSONFromRaw(
        _json_doc, item.raw_data, item.raw_len, packet, item.is_tx, _origin, _device_id,
        item.snr, item.rssi, score, nullptr, _json_buffer, sizeof(_json_buffer));
  } else {
    uint8_t wire[MQTTMessageBuilder::WIRE_SCRATCH_SIZE];
    uint8_t wire_len = 0;
    if (MQTTMessageBuilder::canSerializePacket(packet, sizeof(wire))) wire_len = packet->writeTo(wire);
    if (wire_len > 0) {
      float score = (_radio && !item.is_tx) ? _radio->packetScore(item.snr, wire_len) : NAN;
      len = MQTTMessageBuilder::buildPacketJSONFromRaw(
          _json_doc, wire, wire_len, packet, item.is_tx, _origin, _device_id,
          item.snr, item.rssi, score, nullptr, _json_buffer, sizeof(_json_buffer));
    } else {
      len = MQTTMessageBuilder::buildPacketJSON(
          _json_doc, packet, item.is_tx, _origin, _device_id, nullptr, _json_buffer, sizeof(_json_buffer));
    }
  }
  if (len <= 0) return false;

  bool published = false;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!(eligible & (1u << i)) || !_slots[i].connected) continue;
    if (buildTopicForSlot(i, MSG_PACKETS, topic, sizeof(topic)) &&
        publishToSlot(i, topic, _json_buffer, (size_t)len, false)) {
      published = true;
    }
  }
  MQTT_DEBUG_PRINTLN("%s packet type=%d len=%d -> %s", item.is_tx ? "TX" : "RX",
                     packet->getPayloadType(), len, published ? "published" : "publish FAILED");
  return published;
}

bool MQTTBridge::publishRaw(QueuedPacket& item, bool& has_eligible_target) {
  mesh::Packet* packet = &item.packet_copy;
  const uint8_t eligible = eligiblePacketSlots(packet->getPayloadType(), MSG_RAW);
  has_eligible_target = eligible != 0;
  if (!eligible) return false;
  refreshOrigin();
  int len = MQTTMessageBuilder::buildRawJSON(_json_doc, packet, _origin, _device_id, nullptr,
                                             _json_buffer, sizeof(_json_buffer));
  if (len <= 0) return false;
  bool published = false;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!(eligible & (1u << i)) || !_slots[i].connected) continue;
    if (buildTopicForSlot(i, MSG_RAW, topic, sizeof(topic)) &&
        publishToSlot(i, topic, _json_buffer, (size_t)len, false)) {
      published = true;
    }
  }
  return published;
}

// ---------------------------------------------------------------------------
// Packet queue (single-threaded: logRx/logTx and loop() all run on the loop task)
// ---------------------------------------------------------------------------

void MQTTBridge::queuePacket(mesh::Packet* packet, bool is_tx) {
  if (_queue_count == MAX_QUEUE_SIZE) {  // keep the newest traffic
    _queue_head = (_queue_head + 1) % MAX_QUEUE_SIZE;
    _queue_count--;
    _dropped_packets++;
  }
  QueuedPacket& item = _queue[(_queue_head + _queue_count) % MAX_QUEUE_SIZE];
  memcpy(&item.packet_copy, packet, sizeof(mesh::Packet));
  item.is_tx = is_tx;
  item.retry_attempts = 0;
  item.next_retry_ms = 0;
  item.raw_len = 0;
  item.snr = 0;
  item.rssi = 0;
  if (!is_tx && _staged_raw_valid) {
    memcpy(item.raw_data, _staged_raw, _staged_raw_len);
    item.raw_len = (uint8_t)_staged_raw_len;
    item.snr = _staged_snr;
    item.rssi = _staged_rssi;
  }
  _staged_raw_valid = false;
  _queue_count++;
}

// Same drain/retry/flush rules as the ESP32 bridge (MQTTPacketQueuePolicy):
// a small per-pass budget, up to 3 delayed resends of a failed QoS0 publish,
// and a flush of the backlog once no broker has been connected for 5 minutes.
void MQTTBridge::processQueue(unsigned long now) {
  if (_queue_count == 0) {
    _queue_disconnected_since = 0;
    return;
  }
  if (connectedSlotCount() == 0) {
    if (_queue_disconnected_since == 0) {
      _queue_disconnected_since = now ? now : 1;
    } else if (MQTTPacketQueuePolicy::shouldFlushDisconnected((uint32_t)now,
                                                              (uint32_t)_queue_disconnected_since)) {
      MQTT_DEBUG_PRINTLN("Flushed %d stale queued packets after %lu ms disconnected", _queue_count,
                         now - _queue_disconnected_since);
      _dropped_packets += _queue_count;
      _queue_head = _queue_count = 0;
      _queue_disconnected_since = now ? now : 1;
    }
    return;
  }
  _queue_disconnected_since = 0;

  const MQTTPacketQueuePolicy::DrainBudget budget =
      MQTTPacketQueuePolicy::drainBudget((size_t)_queue_count);
  const unsigned long start = millis();
  for (int processed = 0; _queue_count > 0 && processed < budget.max_packets; processed++) {
    if (!MQTTPacketQueuePolicy::drainTimeAvailable((uint32_t)millis(), (uint32_t)start, budget.max_time_ms)) break;
    QueuedPacket& item = _queue[_queue_head];
    const uint32_t now_ms = (uint32_t)millis();
    if (!MQTTPacketQueuePolicy::retryReady(now_ms, item.next_retry_ms, item.retry_attempts)) break;

    bool packet_eligible = false, raw_eligible = false, raw_published = false;
    bool packet_published = publishPacket(item, packet_eligible);
    if (_obs->mqtt_raw_enabled) raw_published = publishRaw(item, raw_eligible);

    const bool complete = MQTTPacketFilter::publishComplete(
        packet_eligible || raw_eligible,
        MQTTPacketQueuePolicy::queuedPacketPublished(packet_published, raw_published));
    const MQTTPacketQueuePolicy::RetryDecision retry =
        MQTTPacketQueuePolicy::retryDecision(complete, item.retry_attempts, now_ms);
    if (retry.action == MQTTPacketQueuePolicy::RetryAction::Schedule) {
      item.retry_attempts = retry.retry_attempts;
      item.next_retry_ms = retry.next_retry_ms;
      break;  // stays at the head; FIFO order is kept
    }
    if (retry.action == MQTTPacketQueuePolicy::RetryAction::Drop) _dropped_packets++;
    _queue_head = (_queue_head + 1) % MAX_QUEUE_SIZE;
    _queue_count--;
  }
}

void MQTTBridge::storeRawRadioData(const uint8_t* raw_data, int len, float snr, float rssi) {
  if (len > 0 && len <= (int)sizeof(_staged_raw)) {
    memcpy(_staged_raw, raw_data, len);
    _staged_raw_len = len;
    _staged_snr = snr;
    _staged_rssi = rssi;
    _staged_raw_valid = true;
  }
}

void MQTTBridge::onPacketReceived(mesh::Packet* packet) {
  if (!_initialized || !_obs->mqtt_packets_enabled || !_obs->mqtt_rx_enabled) {
    _staged_raw_valid = false;
    return;
  }
  bool filtered = false;
  if (!shouldQueuePacketType(packet->getPayloadType(), filtered)) {
    if (filtered) _filtered_packets++;
    _staged_raw_valid = false;
    return;
  }
  // Opt-in (mqtt.advert.verify): drop adverts whose Ed25519 signature fails -
  // RF corruption that still passed the LoRa CRC - before they are published.
  if (_obs->mqtt_advert_verify && packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    uint8_t message[AdvertSignature::kMaxMessageLen];
    const uint8_t* sig = nullptr;
    int msg_len = AdvertSignature::buildMessage(packet->payload, packet->payload_len, message, &sig);
    if (msg_len < 0 || !mesh::Identity(packet->payload).verify(sig, message, msg_len)) {
      _bad_sig_adverts++;
      _staged_raw_valid = false;
      return;
    }
  }
  queuePacket(packet, false);
}

void MQTTBridge::sendPacket(mesh::Packet* packet) {
  uint8_t tx_mode = _obs->mqtt_tx_enabled;
  if (!_initialized || !_obs->mqtt_packets_enabled || tx_mode == 0) return;
  if (tx_mode == 2) {  // self-advert only
    if (packet->getPayloadType() != PAYLOAD_TYPE_ADVERT) return;
    if (packet->payload_len < PUB_KEY_SIZE) return;
    if (!_identity || memcmp(_identity->pub_key, packet->payload, PUB_KEY_SIZE) != 0) return;
  }
  bool filtered = false;
  if (!shouldQueuePacketType(packet->getPayloadType(), filtered)) {
    if (filtered) _filtered_packets++;
    MQTT_DEBUG_PRINTLN("TX packet type=%d not queued (%s)", packet->getPayloadType(),
                       filtered ? "packet filter" : "no usable slot");
    return;
  }
  MQTT_DEBUG_PRINTLN("TX packet type=%d queued (q=%d)", packet->getPayloadType(), _queue_count + 1);
  queuePacket(packet, true);
}

// ---------------------------------------------------------------------------
// Periodic neighbors publication (snapshot built by MyMesh)
// ---------------------------------------------------------------------------

#if defined(WITH_MQTT_NEIGHBORS)
void MQTTBridge::setNeighborsSchedule(NeighborsPhase phase, uint32_t secs_until_next) {
  _neighbors_phase = (uint8_t)phase;
  _neighbors_secs_until_next = secs_until_next;
}

void MQTTBridge::requestPublishNeighbors(const char* json, size_t len, uint8_t slot_mask) {
  if (!json || len == 0 || slot_mask == 0) return;
  if (_neighbors_publish_pending) return;  // previous snapshot not sent yet
  if (!_neighbors_json_buffer) {
    _neighbors_json_buffer = (char*)malloc(NEIGHBORS_JSON_BUFFER_SIZE);
    if (!_neighbors_json_buffer) {
      MQTT_DEBUG_PRINTLN("Neighbors buffer allocation failed");
      _neighbors_last_result = NBR_RESULT_FAIL;
      return;
    }
  }
  if (len >= NEIGHBORS_JSON_BUFFER_SIZE) len = NEIGHBORS_JSON_BUFFER_SIZE - 1;
  memcpy(_neighbors_json_buffer, json, len);
  _neighbors_json_buffer[len] = '\0';
  _neighbors_publish_len = len;
  _neighbors_publish_slots = slot_mask;
  _neighbors_publish_pending = true;
}

bool MQTTBridge::publishNeighbors() {
  if (!_neighbors_json_buffer || _neighbors_publish_len == 0) return false;
  bool published = false;
  char topic[128];
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!(_neighbors_publish_slots & (1u << i))) continue;
    if (!_slots[i].connected) continue;
    if (!buildTopicForSlot(i, MSG_NEIGHBORS, topic, sizeof(topic))) continue;
    // Snapshots are refreshed periodically: retain where the broker allows (as ESP32).
    bool retain = _slots[i].preset ? _slots[i].preset->allow_retain : false;
    if (publishLargeToSlot(i, topic, _neighbors_json_buffer, _neighbors_publish_len, retain)) {
      published = true;
    }
  }
  return published;
}

// Compact "time remaining" for the `get mqtt.status` nbr field: "3h12m" / "12m" / "45s".
static void formatDuration(char* buf, size_t len, uint32_t secs) {
  uint32_t h = secs / 3600;
  uint32_t m = (secs % 3600) / 60;
  if (h > 0) {
    snprintf(buf, len, "%uh%um", (unsigned)h, (unsigned)m);
  } else if (m > 0) {
    snprintf(buf, len, "%um", (unsigned)m);
  } else {
    snprintf(buf, len, "%us", (unsigned)secs);
  }
}
#endif

// ---------------------------------------------------------------------------
// NTP
// ---------------------------------------------------------------------------

bool MQTTBridge::ntpQuery(const char* server, uint32_t& epoch_out) {
  // Resolve before opening the NTP socket: the W5100S has only 4 sockets, and
  // EthernetUDP::beginPacket(host) would hold a second one for the DNS query.
  IPAddress addr;
  DNSClient dns;
  dns.begin(Ethernet.dnsServerIP());
  if (dns.inet_aton(server, addr) != 1 && dns.getHostByName(server, addr, 3000) != 1) return false;

  EthernetUDP udp;
  if (!udp.begin(8123)) return false;
  uint8_t pkt[48];
  memset(pkt, 0, sizeof(pkt));
  pkt[0] = 0x1B;  // LI=0, VN=3, Mode=3 (client)
  bool sent = udp.beginPacket(addr, 123) && udp.write(pkt, sizeof(pkt)) == sizeof(pkt) && udp.endPacket();
  bool ok = false;
  if (sent) {
    unsigned long start = millis();
    while (millis() - start < NTP_REPLY_TIMEOUT_MS) {
      if (udp.parsePacket() >= (int)sizeof(pkt)) {
        udp.read(pkt, sizeof(pkt));
        uint32_t secs1900 = ((uint32_t)pkt[40] << 24) | ((uint32_t)pkt[41] << 16) |
                            ((uint32_t)pkt[42] << 8) | (uint32_t)pkt[43];
        if (secs1900 > NTP_UNIX_OFFSET && secs1900 - NTP_UNIX_OFFSET >= NTP_MIN_VALID_EPOCH) {
          epoch_out = secs1900 - NTP_UNIX_OFFSET;
          ok = true;
        }
        break;
      }
      delay(10);
    }
  }
  udp.stop();
  return ok;
}

// Tries one server per call so a pass blocks for at most one DNS lookup plus
// NTP_REPLY_TIMEOUT_MS; the next attempt continues down the list.
bool MQTTBridge::syncNtpStep(bool force) {
  unsigned long now = millis();
  if (_ntp_force_requested) {
    _ntp_force_requested = false;
    force = true;
    _ntp_next_server = 0;
  }
  unsigned long interval = _ntp_synced ? NTP_RESYNC_INTERVAL_MS : NTP_RETRY_INTERVAL_MS;
  if (!force && _last_ntp_attempt != 0 && now - _last_ntp_attempt < interval) return false;
  _last_ntp_attempt = now;

  const char* servers[kMaxNtpServers];
  int count = fillNtpServerList(_obs, servers);
  if (count > 0) {
    if (_ntp_next_server >= count) _ntp_next_server = 0;
    const char* server = servers[_ntp_next_server];
    uint32_t epoch = 0;
    if (ntpQuery(server, epoch)) {
      if (_rtc) _rtc->setCurrentTime(epoch);
      _ntp_synced = true;
      _last_ntp_sync = millis();
      _ntp_next_server = 0;
      MQTT_DEBUG_PRINTLN("NTP sync ok via %s (epoch %lu)", server, (unsigned long)epoch);
      return true;
    }
    MQTT_DEBUG_PRINTLN("NTP sync via %s failed", server);
    _ntp_next_server++;
  }
  return false;
}

bool MQTTBridge::requestForcedNtpSync(uint32_t timeout_ms) {
  (void)timeout_ms;
  if (!_initialized) return false;
  _ntp_force_requested = true;
  return true;
}

bool MQTTBridge::ntpDiag(char* reply, size_t reply_size, bool verbose) {
  if (!_initialized || !reply || reply_size == 0) return false;
  if (!isNetworkUp()) {
    snprintf(reply, reply_size, "Error: Ethernet not connected");
    return true;
  }
  const char* servers[kMaxNtpServers];
  int count = fillNtpServerList(_obs, servers);
  _ntp_diag_count = 0;
  for (int i = 0; i < count; i++) {
    NtpDiagResult& r = _ntp_diag_results[_ntp_diag_count++];
    StrHelper::strncpy(r.server, servers[i], sizeof(r.server));
    r.epoch = 0;
    r.ok = ntpQuery(servers[i], r.epoch);
  }

  int pos = 0;
  int ok_count = 0;
  reply[0] = '\0';
  for (int i = 0; i < _ntp_diag_count; i++) {
    const NtpDiagResult& r = _ntp_diag_results[i];
    if (r.ok) ok_count++;
    if (verbose) {
      Serial.printf("  %-28s %s", r.server, r.ok ? "ok  " : "FAIL");
      if (r.ok) Serial.printf("  epoch %lu", (unsigned long)r.epoch);
      Serial.println();
    } else {
      replyAppendf(reply, reply_size, &pos, "%s%s %s", i ? ", " : "", r.server, r.ok ? "ok" : "fail");
    }
  }
  if (verbose) {
    snprintf(reply, reply_size, "> %d/%d NTP servers reachable (details above)", ok_count, _ntp_diag_count);
  }
  return true;
}

const char* MQTTBridge::effectiveNtpPrimary(const MQTTPrefs* obs) {
  if (obs && obs->mqtt_ntp_server[0] != '\0') return obs->mqtt_ntp_server;
  return kNtpBuiltinFallbacks[0];
}

// ---------------------------------------------------------------------------
// Setters / accessors
// ---------------------------------------------------------------------------

void MQTTBridge::setDeviceID(const char* device_id) {
  StrHelper::strncpy(_device_id, device_id, sizeof(_device_id));
}

void MQTTBridge::setFirmwareVersion(const char* firmware_version) {
  StrHelper::strncpy(_firmware_version, firmware_version, sizeof(_firmware_version));
}

void MQTTBridge::setBoardModel(const char* board_model) {
  StrHelper::strncpy(_board_model, board_model, sizeof(_board_model));
}

void MQTTBridge::setBuildDate(const char* build_date) {
  StrHelper::strncpy(_build_date, build_date, sizeof(_build_date));
}

void MQTTBridge::setStatsSources(mesh::Dispatcher* dispatcher, mesh::Radio* radio,
                                 mesh::MainBoard* board, mesh::MillisecondClock* ms) {
  _dispatcher = dispatcher;
  _radio = radio;
  _board = board;
  _ms = ms;
}

unsigned long MQTTBridge::getSlotCurrentOutageStartMs(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return 0;
  return _slots[slot_index].current_outage_started_ms;
}

bool MQTTBridge::isSlotEnabledAndAttempted(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return false;
  const MQTTSlot& s = _slots[slot_index];
  return s.enabled && !s.unsupported && s.initial_connect_done;
}

const char* MQTTBridge::getSlotPresetName(int slot_index) const {
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return "?";
  const MQTTSlot& s = _slots[slot_index];
  if (s.preset && s.preset->name) return s.preset->name;
  return s.enabled ? MQTT_PRESET_CUSTOM : MQTT_PRESET_NONE;
}

void MQTTBridge::getEffectiveMqttOrigin(const NodePrefs* np, const MQTTPrefs* obs, char* buf, size_t buf_size) {
  if (!buf || buf_size == 0) return;
  buf[0] = '\0';
  applyEffectiveOrigin(np, obs, buf, buf_size);
}

bool MQTTBridge::isConfigValid(const MQTTPrefs* obs) {
  if (!obs) return false;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const char* name = obs->mqtt_slot_preset[i];
    if (name[0] == '\0' || strcmp(name, MQTT_PRESET_NONE) == 0) continue;
    char host[64];
    uint16_t port = 1883;
    if (strcmp(name, MQTT_PRESET_CUSTOM) == 0) {
      if (obs->mqtt_slot_host[i][0] && parseBrokerEndpoint(obs->mqtt_slot_host[i], host, sizeof(host), &port)) {
        return true;
      }
    } else {
      const MQTTPresetDef* p = findMQTTPreset(name);
      if (p && p->auth_type != MQTT_AUTH_JWT && parseBrokerEndpoint(p->server_url, host, sizeof(host), &port)) {
        return true;
      }
    }
  }
  return false;
}

AlertFaultPolicy::OutageSnapshot MQTTBridge::getNetworkOutageSnapshot() const {
  // An outage starts when a link that was up goes down (or DHCP is lost); a node
  // that never had a link is not reported, matching the ESP32 alert semantics.
  AlertFaultPolicy::OutageSnapshot snap{};
  snap.down = s_net_disconnect_time != 0 && s_net_connected_at == 0;
  if (snap.down) {
    snap.started_ms = (uint32_t)s_net_disconnect_time;
    snap.reason = s_net_disconnect_reason;
  }
  return snap;
}

unsigned long MQTTBridge::getWifiConnectedAtMillis() { return s_net_connected_at; }
uint8_t MQTTBridge::getLastWifiDisconnectReason() { return s_net_disconnect_reason; }
unsigned long MQTTBridge::getLastWifiDisconnectTime() { return s_net_disconnect_time; }

const char* MQTTBridge::wifiReasonStr(uint8_t reason) {
  switch (reason) {
    case NET_REASON_LINK_DOWN: return "Ethernet link down";
    case NET_REASON_NO_LEASE:  return "no DHCP lease";
    default:                   return nullptr;
  }
}

// ---------------------------------------------------------------------------
// CLI formatters
// ---------------------------------------------------------------------------

static const char* slotStateStr(const char* unsupported, bool ready, bool capped, bool connected) {
  if (unsupported) return unsupported;
  if (!ready) return "wait";
  if (capped) return "cap";
  return connected ? "ok" : "disc";
}

void MQTTBridge::formatMqttStatusReply(char* buf, size_t bufsize, const MQTTPrefs* obs) {
  if (!buf || bufsize == 0) return;
  const char* msgs = (obs && obs->mqtt_status_enabled) ? "on" : "off";
  if (!s_instance || !s_instance->_initialized) {
    snprintf(buf, bufsize, "> msgs: %s (bridge not running)", msgs);
    return;
  }
  MQTTBridge* b = s_instance;
  int pos = 0;
  replyAppendf(buf, bufsize, &pos, "> msgs: %s, eth: %s", msgs, s_net_connected_at ? "up" : "down");
  if (!b->_ntp_synced) replyAppendf(buf, bufsize, &pos, ", ntp: wait");
  int active = 0;
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    const MQTTSlot& slot = b->_slots[i];
    if (!slot.enabled) continue;
    bool ready = b->isSlotReady(i);
    bool capped = false;
    if (!slot.unsupported && ready) {
      capped = active >= getMaxActiveSlots();
      if (!capped) active++;
    }
    const char* state = slotStateStr(slot.unsupported, ready, capped, slot.connected);
    replyAppendf(buf, bufsize, &pos, ", %d: %s (%s)", i + 1, b->getSlotPresetName(i), state);
  }
  replyAppendf(buf, bufsize, &pos, ", q:%d", b->_queue_count);

#if defined(WITH_MQTT_NEIGHBORS)
  if (obs && obs->mqtt_neighbors_enabled) {
    char when[16];
    switch (b->_neighbors_phase) {
      case NBR_ACTIVE: strcpy(when, "active"); break;
      case NBR_DUE:    strcpy(when, "due"); break;
      default:         formatDuration(when, sizeof(when), b->_neighbors_secs_until_next); break;
    }
    const char* last = b->_neighbors_last_result == NBR_RESULT_OK   ? "ok"
                     : b->_neighbors_last_result == NBR_RESULT_FAIL ? "failed" : "none";
    replyAppendf(buf, bufsize, &pos, ", nbr: %s/%s", when, last);
  }
#endif
}

void MQTTBridge::formatMqttStatsReply(char* buf, size_t bufsize) {
  if (!buf || bufsize == 0) return;
  if (!s_instance || !s_instance->_initialized) {
    snprintf(buf, bufsize, "> (bridge not running)");
    return;
  }
  MQTTBridge* b = s_instance;
  int pos = 0;
  replyAppendf(buf, bufsize, &pos, "> HeapFree=%d q:%d/%d drops=%lu", dbgHeapFree(), b->_queue_count,
               MAX_QUEUE_SIZE, b->_dropped_packets);
  if (b->_filtered_packets > 0) replyAppendf(buf, bufsize, &pos, " filt=%lu", b->_filtered_packets);
  if (b->_bad_sig_adverts > 0) replyAppendf(buf, bufsize, &pos, " badsig=%lu", b->_bad_sig_adverts);
  // Minimum free stack of the Arduino loop task (bytes) since boot; the bridge,
  // mesh and CLI all share its 4 KB.
  replyAppendf(buf, bufsize, &pos, " stk=%u ntp:%s |",
               (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
               b->_ntp_synced ? "ok" : "no");
  for (int i = 0; i < RUNTIME_MQTT_SLOTS; i++) {
    if (!b->_slots[i].enabled) continue;
    replyAppendf(buf, bufsize, &pos, " s%d=%lu/%lu", i + 1, b->_slots[i].publish_ok, b->_slots[i].publish_err);
  }
}

bool MQTTBridge::getSlotStatusSnapshot(int slot_index, SlotStatusSnapshot* out) {
  if (!out || slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) return false;
  if (!s_instance || !s_instance->_initialized) return false;
  MQTTBridge* b = s_instance;
  const MQTTSlot& slot = b->_slots[slot_index];
  if (!slot.enabled) return false;
  out->name = b->getSlotPresetName(slot_index);
  out->state = slotStateStr(slot.unsupported, b->isSlotReady(slot_index), false,
                            slot.connected);
  out->publish_ok = slot.publish_ok;
  out->publish_err = slot.publish_err;
  out->filter_mask = b->_obs->mqtt_slot_packet_filter[slot_index];
  return true;
}

void MQTTBridge::formatSlotDiagReply(char* buf, size_t bufsize, int slot_index) {
  if (!buf || bufsize == 0) return;
  if (!s_instance || !s_instance->_initialized) {
    snprintf(buf, bufsize, "> mqtt%d: bridge not running", slot_index + 1);
    return;
  }
  if (slot_index < 0 || slot_index >= RUNTIME_MQTT_SLOTS) {
    snprintf(buf, bufsize, "> invalid slot");
    return;
  }
  MQTTBridge* b = s_instance;
  const MQTTSlot& slot = b->_slots[slot_index];
  if (!slot.enabled) {
    snprintf(buf, bufsize, "> mqtt%d: not configured", slot_index + 1);
    return;
  }
  int pos = 0;
  const char* state = slotStateStr(slot.unsupported, b->isSlotReady(slot_index), false,
                                   slot.connected);
  replyAppendf(buf, bufsize, &pos, "> mqtt%d: %s", slot_index + 1, state);
  if (slot.unsupported && strcmp(slot.unsupported, "no-tls") == 0) {
    replyAppendf(buf, bufsize, &pos, " (TLS/WSS not available on this board, use mqtt://)");
    return;
  }
  if (slot.host[0]) replyAppendf(buf, bufsize, &pos, ", %s:%u", slot.host, (unsigned)slot.port);
  if (!b->_ntp_synced) {
    replyAppendf(buf, bufsize, &pos, ", waiting for NTP sync (get mqtt.ntp.diag)");
    return;
  }
  if (slot.connected) {
    replyAppendf(buf, bufsize, &pos, ", up %lus", (millis() - slot.connected_at_ms) / 1000);
  }
  if (slot.disconnect_count > 0) {
    replyAppendf(buf, bufsize, &pos, ", dc:%lu", (unsigned long)slot.disconnect_count);
  }
  if (!slot.connected && slot.last_error_time > 0) {
    const char* desc = mqttStateStr(slot.last_state);
    if (desc) {
      replyAppendf(buf, bufsize, &pos, ", %s", desc);
    } else {
      replyAppendf(buf, bufsize, &pos, ", state %d", slot.last_state);
    }
    replyAppendf(buf, bufsize, &pos, " (%lus ago)", (millis() - slot.last_error_time) / 1000);
    if ((long)(slot.next_attempt_ms - millis()) > 0) {
      replyAppendf(buf, bufsize, &pos, ", retry in %lus", (slot.next_attempt_ms - millis()) / 1000);
    }
  }
  // cf: connect attempts that never reached CONNACK (as on ESP32).
  if (slot.connect_failures > 0) {
    replyAppendf(buf, bufsize, &pos, ", cf:%lu", (unsigned long)slot.connect_failures);
  }
}

void MQTTBridge::formatNetworkStatusReply(char* buf, size_t bufsize) {
  if (!buf || bufsize == 0) return;
  int pos = 0;
  if (!s_network_ready) {
    replyAppendf(buf, bufsize, &pos, "> ethernet: no DHCP lease yet");
    return;
  }
  IPAddress ip = Ethernet.localIP();
  bool link = Ethernet.linkStatus() != LinkOFF;
  replyAppendf(buf, bufsize, &pos, "> ethernet: %s, IP: %u.%u.%u.%u", link ? "connected" : "link down",
               ip[0], ip[1], ip[2], ip[3]);
  if (link && s_net_connected_at) {
    unsigned long secs = (millis() - s_net_connected_at) / 1000;
    replyAppendf(buf, bufsize, &pos, ", uptime: %lud %luh %lum", secs / 86400, (secs % 86400) / 3600,
                 (secs % 3600) / 60);
  }
}

#endif // WITH_MQTT_BRIDGE && !ESP_PLATFORM
