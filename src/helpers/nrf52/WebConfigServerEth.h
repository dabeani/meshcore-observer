#pragma once
// Web config portal for nRF52 MQTT observer builds with a RAK13800 (W5100S)
// Ethernet module.
//
// This is the SAME portal as the ESP32 one (src/helpers/esp32/WebConfigServer.*):
// the same page (webui/index.html, embedded by scripts/generate_webconfig_html.py),
// the same /api/* routes and JSON shapes, the same allowlist (WebConfigKeys.h) and
// the same batch/reboot rules (WebConfigBatch.h). Only the transport differs, so
// it is included in place of the ESP32 class by helpers/esp32/WebConfigServer.h
// and MyMesh/UITask use one class name and one API on every observer build.
//
// Differences from the ESP32 server:
//  - LAN mode only. There is no WiFi radio, so there is no setup AP, no captive
//    portal and no WiFi scan; first-run onboarding uses the Ethernet LAN flow
//    (one-time login code on serial and display, then a new admin password).
//  - Loop-driven HTTP/1.1 server on EthernetServer(80), no FreeRTOS task: tick()
//    accepts, parses and answers requests. Handlers therefore run on the loop
//    task already, so config writes still go through the same deferred batch
//    (one command per tick) but need no mutex.
//  - Every response is `Connection: close`. The W5100S has 4 sockets shared with
//    the telnet CLI, MQTT, DHCP/DNS and NTP; idle keep-alive connections would
//    starve them. At most WEBCONFIG_ETH_MAX_CLIENTS requests are served at once,
//    and the port-80 listener is only re-armed while two sockets are free, so
//    one always stays for DNS/NTP/DHCP/MQTT reconnects.
//  - Nothing here blocks the loop on a peer: responses are queued and written a
//    chunk per tick once earlier data is ACKed, and every phase has a deadline.
#if defined(WITH_MQTT_BRIDGE) && !defined(ESP_PLATFORM) && defined(ETHERNET_ENABLED)
#define WITH_WEBCONFIG 1

#include <Arduino.h>
#include <helpers/WebConfigBatch.h>
#include <helpers/WebSessions.h>

class EthernetClient;
struct NodePrefs;
struct MQTTPrefs;

#ifndef WEBCONFIG_SESSION_TTL_MS
  #define WEBCONFIG_SESSION_TTL_MS      (20UL * 60UL * 1000UL)
#endif
#ifndef WEBCONFIG_ETH_MAX_CLIENTS
  #define WEBCONFIG_ETH_MAX_CLIENTS     2
#endif
// A connection that has not delivered a complete request by then is dropped,
// so a browser's speculative pre-connect cannot hold a W5100S socket.
#ifndef WEBCONFIG_ETH_REQUEST_TIMEOUT_MS
  #define WEBCONFIG_ETH_REQUEST_TIMEOUT_MS  5000UL
#endif
// A connection that has sent nothing at all by then is a pre-connect: drop it
// quickly so it does not hold one of the four sockets.
#ifndef WEBCONFIG_ETH_IDLE_TIMEOUT_MS
  #define WEBCONFIG_ETH_IDLE_TIMEOUT_MS     1000UL
#endif
// Whole response, including the final ACK; past it the socket is reset.
#ifndef WEBCONFIG_ETH_SEND_TIMEOUT_MS
  #define WEBCONFIG_ETH_SEND_TIMEOUT_MS     10000UL
#endif

class WebConfigServer {
public:
  enum Mode : uint8_t { MODE_OFF = 0, MODE_SETUP, MODE_LAN };

  class Callbacks {
  public:
    virtual void execCommand(char* cmd, char* reply) = 0;
    virtual void rebootNow() = 0;
    virtual void onConfigBatchStart() {}
    virtual void onConfigBatchEnd() {}
    virtual bool onInitialSetupComplete() { return false; }
    virtual void buildStatsJson(char* buf, size_t buf_size) = 0;
    virtual void onWebConfigStopped() {}
  };

  WebConfigServer(NodePrefs* prefs, MQTTPrefs* obs, Callbacks* callbacks,
                  const uint8_t* pub_key, const char* fw_ver, const char* build_date,
                  const char* role, const char* board_name);
  ~WebConfigServer();

  static bool getSetupInfo(char* ssid, size_t ssid_len, char* ip, size_t ip_len);
  static bool isLanSetup();
  static bool isRebootPending();

  bool startSetupMode(char reply[]);   // always refused: no WiFi AP on this board
  bool startLanMode(bool initial_setup, char reply[]);
  void requestStop();
  void tick(uint32_t now);

  Mode mode() const { return _mode; }
  bool isRunning() const { return _mode != MODE_OFF; }
  bool isStopping() const { return _stopping; }

  /** Ethernet link up with a DHCP lease (the portal's only network). */
  static bool networkReady();

private:
  static const int MAX_BATCH = WebConfigBatch::kMaxBatch;
  static const size_t MAX_BODY = 4096;
  static const size_t MAX_HEADER = 1536;

  enum BatchState : uint8_t { BATCH_IDLE = 0, BATCH_PENDING, BATCH_DONE };
  enum BatchKind : uint8_t { BATCH_CONFIG = 0, BATCH_CLI };
  static WebConfigBatch::State toSpecState(BatchState s) {
    switch (s) {
      case BATCH_PENDING: return WebConfigBatch::State::Pending;
      case BATCH_DONE:    return WebConfigBatch::State::Done;
      default:            return WebConfigBatch::State::Idle;
    }
  }

  struct BatchEntry {
    char key[24];
    char cmd[160];
    char reply[160];
  };

  // One HTTP connection, driven by tick() without ever blocking the loop:
  // READING collects the request; SENDING writes the queued response a chunk at
  // a time, only into free TX space (so socketSend() never waits for room on a
  // slow or stalled peer); DRAINING waits for the
  // last bytes' ACK, then closes. Deadlines bound every phase.
  enum ConnState : uint8_t { CONN_FREE = 0, CONN_READING, CONN_SENDING, CONN_DRAINING };
  struct Conn {
    ConnState state;
    EthernetClient* client;
    // Identity of the socket at accept time. A socket that the peer reset goes
    // CLOSED in hardware and can be handed to MQTT/DNS/NTP by the next
    // socketBegin(); it is only touched while it still matches this.
    uint8_t remote_ip[4];
    uint16_t remote_port;
    uint16_t tx_full;         // free TX space of an idle socket (all data ACKed)
    uint32_t started_ms;
    uint32_t deadline_ms;
    char buf[MAX_HEADER + MAX_BODY + 1];
    size_t len;
    size_t header_len;        // 0 until "\r\n\r\n" was seen
    size_t content_length;
    // Queued response: an owned head(+JSON) buffer, then an optional borrowed
    // body (the page in flash).
    uint8_t* tx_buf;
    size_t tx_len, tx_cap, tx_off;
    const uint8_t* tx_body;
    size_t tx_body_len, tx_body_off;
  };

  // Parsed view of a complete request (pointers into Conn::buf).
  struct Request {
    char method[8];
    char path[64];
    const char* query;        // after '?', or ""
    const char* cookie;       // Cookie header value, or nullptr
    const char* if_none_match;
    const char* body;         // NUL-terminated, or nullptr
    size_t body_len;
  };

  NodePrefs* _prefs;
  MQTTPrefs* _obs;
  Callbacks* _cb;
  const uint8_t* _pub_key;
  const char* _fw_ver;
  const char* _build_date;
  const char* _role;
  const char* _board_name;

  Mode _mode = MODE_OFF;
  bool _stopping = false;
  bool _listening = false;
  uint32_t _last_accept_ms = 0;
  bool _initial_setup = false;
  bool _admin_pwd_set = false;
  char _setup_code[13] = {0};

  static WebConfigServer* _active;

  volatile BatchState _batch_state = BATCH_IDLE;
  BatchKind _batch_kind = BATCH_CONFIG;
  uint8_t _batch_count = 0;
  uint8_t _batch_next = 0;
  uint32_t _batch_last_cmd = 0;
  bool _batch_reboot = false;
  bool _batch_reboot_armed = false;
  bool _batch_all_ok = true;
  char _batch_reqid[24] = {0};
  BatchEntry _batch[MAX_BATCH];

  uint8_t _session_secret[32] = {0};
  uint32_t _session_generation = 0;
  WebSessions _sessions;
  uint32_t _setup_reminder_at = 0;
  uint8_t _login_fails = 0;
  uint32_t _login_lock_until = 0;

  uint32_t _reboot_at = 0;
  uint32_t _stats_wanted_until = 0;
  uint32_t _stats_built_at = 0;
  char _stats_json[1024] = {0};

  uint8_t _board_cmds = 0;
  bool _board_cmds_probed = false;

  Conn _conns[WEBCONFIG_ETH_MAX_CLIENTS];

  // Server socket management
  void listen();
  void closeListeners();
  void acceptClients();
  void serviceClient(Conn& c, uint32_t now);
  bool connStillOurs(Conn& c);
  void closeConn(Conn& c, bool graceful = false);
  void beginResponse(Conn& c, uint32_t now);
  bool parseRequest(Conn& c, Request& r);
  void dispatch(Conn& c, const Request& r);

  // Response helpers: queue into the connection, sent by serviceClient().
  bool txAppend(Conn& c, const void* data, size_t len);
  void sendHead(Conn& c, int code, const char* type, size_t len,
                const char* extra_headers = nullptr);
  void sendJson(Conn& c, int code, const char* json, const char* extra_headers = nullptr);
  template <typename TDoc>
  void sendDoc(Conn& c, int code, const TDoc& doc);
  void sendError(Conn& c, int code, const char* error);

  bool checkAuth(const Request& r);
  static bool queryParam(const char* query, const char* name, char* out, size_t out_len);

  void drainBatch(uint32_t now);
  void probeBoardCommands();
  void finalizeTeardown();

  // Handlers (same contract as the ESP32 server)
  void handleRoot(Conn& c, const Request& r);
  void handleStatus(Conn& c, const Request& r);
  void handleLogin(Conn& c, const Request& r);
  void handleLogout(Conn& c, const Request& r);
  void handleConfigGet(Conn& c, const Request& r);
  void handleConfigPost(Conn& c, const Request& r);
  void handleConfigResult(Conn& c, const Request& r);
  void handleCliPost(Conn& c, const Request& r);
  void handleCliResult(Conn& c, const Request& r);
  void handleStats(Conn& c, const Request& r);
  void handleScan(Conn& c, const Request& r);
  void handlePresets(Conn& c, const Request& r);
  void handleReboot(Conn& c, const Request& r);
};

#endif  // WITH_MQTT_BRIDGE && !ESP_PLATFORM && ETHERNET_ENABLED
