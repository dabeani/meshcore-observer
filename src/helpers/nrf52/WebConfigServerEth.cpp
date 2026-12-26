#if defined(WITH_MQTT_BRIDGE) && !defined(ESP_PLATFORM) && defined(ETHERNET_ENABLED)

#include "WebConfigServerEth.h"

#include <RAK13800_W5100S.h>
#include <ArduinoJson.h>
#include <SHA256.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>
#include <math.h>
#include <string.h>
#include <strings.h>

#include <helpers/CommonCLI.h>
#include <helpers/MQTTPacketFilter.h>
#include <helpers/MQTTPresets.h>
#include <helpers/WebConfigKeys.h>
#include <helpers/WifiPowerSavePolicy.h>
#include <helpers/bridges/MQTTBridge.h>

// Same gzipped page the ESP32 portal serves (generated from webui/index.html).
#include <helpers/esp32/WebConfigHtml.h>

// ---------------------------------------------------------------------------
// Helpers shared in spirit with helpers/esp32/WebConfigServer.cpp. They are
// file-static there, so the small pure ones are repeated here verbatim; the
// security-relevant classification lives in WebConfigKeys.h/WebConfigBatch.h
// and is shared, not copied.
// ---------------------------------------------------------------------------

static const char SECRET_SENTINEL[] = "********";
static const uint16_t kHttpPort = 80;
static const uint8_t kChipSockets = 4;      // W5100S
static const size_t kWriteChunk = 1024;     // per tick; socketSend() clips at the 2 KB TX buffer

// W5100 socket status register values (utility/w5100.h SnSR).
static const uint8_t kSockClosed = 0x00;
static const uint8_t kSockListen = 0x14;
static const uint8_t kSockSynRecv = 0x16;
static const uint8_t kSockEstablished = 0x17;
static const uint8_t kSockCloseWait = 0x1C;
static const uint8_t kSockHttpReserve = 2;  // re-arm port 80 only with this many sockets free

static EthernetServer s_http(kHttpPort);

// nRF52840 hardware RNG. With the SoftDevice enabled the RNG peripheral is
// owned by it and must be read through sd_rand_*; otherwise read it directly
// with bias correction enabled.
static bool fillRandomBytes(uint8_t* output, size_t byte_count) {
  if (!output || byte_count == 0) return false;
  uint8_t sd_enabled = 0;
  sd_softdevice_is_enabled(&sd_enabled);
  const uint32_t deadline = millis() + 1000;
  if (sd_enabled) {
    size_t got = 0;
    while (got < byte_count) {
      uint8_t avail = 0;
      sd_rand_application_bytes_available_get(&avail);
      if (avail > 0) {
        uint8_t take = (uint8_t)((byte_count - got) < avail ? (byte_count - got) : avail);
        if (sd_rand_application_vector_get(output + got, take) == NRF_SUCCESS) got += take;
      } else if ((int32_t)(millis() - deadline) > 0) {
        return false;
      } else {
        delay(1);
      }
    }
    return true;
  }
  NRF_RNG->CONFIG = RNG_CONFIG_DERCEN_Msk;
  NRF_RNG->EVENTS_VALRDY = 0;
  NRF_RNG->TASKS_START = 1;
  bool ok = true;
  for (size_t i = 0; i < byte_count && ok; i++) {
    while (NRF_RNG->EVENTS_VALRDY == 0) {
      if ((int32_t)(millis() - deadline) > 0) { ok = false; break; }
    }
    if (!ok) break;
    output[i] = (uint8_t)NRF_RNG->VALUE;
    NRF_RNG->EVENTS_VALRDY = 0;
  }
  NRF_RNG->TASKS_STOP = 1;
  return ok;
}

static void bytesToHex(char* output, const uint8_t* bytes, size_t byte_count) {
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  for (size_t i = 0; i < byte_count; ++i) {
    output[i * 2] = HEX_DIGITS[bytes[i] >> 4];
    output[i * 2 + 1] = HEX_DIGITS[bytes[i] & 0x0f];
  }
  output[byte_count * 2] = '\0';
}

// CommonCLI dispatches reboot on a 6-byte prefix; intercept the same set.
static inline bool wcIsDeferredReboot(const char* cmd) {
  return strncmp(cmd, "reboot", 6) == 0;
}

static const char* const WC_BOARD_CMDS[] = {
  "radio.fem.rxgain",
  "radio.fem.txgain",
  "fan",
};
static const size_t WC_BOARD_CMD_COUNT = sizeof(WC_BOARD_CMDS) / sizeof(WC_BOARD_CMDS[0]);

static const char* wcCliUnavailable(const char* cmd) {
  if (strncmp(cmd, "clock sync", 10) == 0) {
    return "clock sync takes its time from the caller, which a web request has "
           "no way to supply. Use `time <epoch-seconds>` instead.";
  }
  if (strcmp(cmd, "log") == 0) {
    return "log writes the packet log to the serial console, not here, and "
           "blocks the radio while it does. Use `log start` / `log stop`.";
  }
  if (strcmp(cmd, "get acl") == 0) {
    return "get acl writes to the serial console, not here.";
  }
  return NULL;
}

static inline bool wcCliEchoesSecret(const char* cmd) {
  return strncmp(cmd, "password ", 9) == 0;
}

static void wcMaskSecretReply(char* reply) {
  const char* val = reply;
  if (val[0] == '>' && val[1] == ' ') val += 2;
  const bool unset = (val[0] == 0 || strcmp(val, "(not set)") == 0);
  strcpy(reply, unset ? "> (not set)" : "> ******** (serial only)");
}

static bool fixedTimeEquals(const char* a, const char* b, size_t max_len) {
  size_t la = strnlen(a, max_len), lb = strnlen(b, max_len);
  uint8_t diff = (la == lb) ? 0 : 1;
  for (size_t i = 0; i < max_len; i++) {
    char ca = (i < la) ? a[i] : 0;
    char cb = (i < lb) ? b[i] : 0;
    diff |= (uint8_t)(ca ^ cb);
  }
  return diff == 0;
}

static void formatIp(char* out, size_t out_len, const IPAddress& ip) {
  snprintf(out, out_len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static const char* statusText(int code) {
  switch (code) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 503: return "Service Unavailable";
    default:  return "Error";
  }
}

WebConfigServer* WebConfigServer::_active = NULL;

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

WebConfigServer::WebConfigServer(NodePrefs* prefs, MQTTPrefs* obs, Callbacks* callbacks,
                                 const uint8_t* pub_key, const char* fw_ver,
                                 const char* build_date, const char* role,
                                 const char* board_name)
    : _prefs(prefs), _obs(obs), _cb(callbacks), _pub_key(pub_key), _fw_ver(fw_ver),
      _build_date(build_date), _role(role), _board_name(board_name) {
  for (int i = 0; i < WEBCONFIG_ETH_MAX_CLIENTS; i++) {
    Conn& c = _conns[i];
    c.state = CONN_FREE;
    c.client = nullptr;
    c.len = c.header_len = c.content_length = 0;
    c.tx_buf = nullptr;
    c.tx_len = c.tx_cap = c.tx_off = 0;
    c.tx_body = nullptr;
    c.tx_body_len = c.tx_body_off = 0;
  }
}

WebConfigServer::~WebConfigServer() {
  if (_mode != MODE_OFF || _stopping || _listening) finalizeTeardown();
  if (_active == this) _active = NULL;
}

bool WebConfigServer::networkReady() {
  return MQTTBridge::networkReady();
}

bool WebConfigServer::isRebootPending() {
  WebConfigServer* w = _active;
  return w != NULL && WebConfigBatch::isConfigRebootPending(
                          w->_reboot_at, w->_batch_reboot, toSpecState(w->_batch_state));
}

bool WebConfigServer::getSetupInfo(char* ssid, size_t ssid_len, char* ip, size_t ip_len) {
  WebConfigServer* w = _active;
  if (w == NULL || w->_stopping || !(w->_mode == MODE_LAN && w->_initial_setup)) return false;
  if (ssid && ssid_len > 0) {
    strncpy(ssid, w->_setup_code, ssid_len - 1);
    ssid[ssid_len - 1] = 0;
  }
  if (ip && ip_len > 0) formatIp(ip, ip_len, Ethernet.localIP());
  return true;
}

bool WebConfigServer::isLanSetup() {
  WebConfigServer* w = _active;
  return w != NULL && !w->_stopping && w->_initial_setup && w->_mode == MODE_LAN;
}

bool WebConfigServer::startSetupMode(char reply[]) {
  strcpy(reply, "Err: no WiFi on this board - use 'start webconfig' (Ethernet LAN)");
  return false;
}

bool WebConfigServer::startLanMode(bool initial_setup, char reply[]) {
  if (_mode != MODE_OFF || _stopping) {
    strcpy(reply, "Err: webconfig busy");
    return false;
  }
  if (!networkReady()) {
    strcpy(reply, "Err: Ethernet not connected");
    return false;
  }
  _initial_setup = initial_setup;
  uint8_t session_entropy[sizeof(_session_secret) + 6];
  const size_t entropy_size = sizeof(_session_secret) + (_initial_setup ? 6 : 0);
  if (!fillRandomBytes(session_entropy, entropy_size)) {
    strcpy(reply, "Err: secure random source unavailable");
    return false;
  }
  memcpy(_session_secret, session_entropy, sizeof(_session_secret));
  _session_generation = 0;
  if (_initial_setup) {
    bytesToHex(_setup_code, session_entropy + sizeof(_session_secret), 6);
  } else {
    _setup_code[0] = 0;
  }
  memset(session_entropy, 0, sizeof(session_entropy));

  _mode = MODE_LAN;
  _active = this;
  listen();

  char ip[16];
  formatIp(ip, sizeof(ip), Ethernet.localIP());
  if (_initial_setup) {
    snprintf(reply, 160, "WebConfig Ethernet setup: http://%s/ code %s", ip, _setup_code);
    _setup_reminder_at = millis() + 60000;
    if (_setup_reminder_at == 0) _setup_reminder_at = 1;
  } else {
    snprintf(reply, 160, "WebConfig started: http://%s/ (admin password login)", ip);
  }
  return true;
}

void WebConfigServer::requestStop() {
  if (_mode == MODE_OFF && !_stopping) return;
  if (_active == this) _active = NULL;
  _mode = MODE_OFF;
  _stopping = true;   // tick() finalizes; handlers never outlive a tick here
}

void WebConfigServer::finalizeTeardown() {
  for (int i = 0; i < WEBCONFIG_ETH_MAX_CLIENTS; i++) closeConn(_conns[i]);
  closeListeners();
  _initial_setup = false;
  _stopping = false;
  _reboot_at = 0;
  _batch_state = BATCH_IDLE;
  _batch_next = 0;
  _batch_reboot_armed = false;
  memset(_session_secret, 0, sizeof(_session_secret));
  _session_generation = 0;
  _sessions.clear();
  _stats_json[0] = 0;
  _setup_code[0] = 0;
  _setup_reminder_at = 0;
  if (_cb) _cb->onWebConfigStopped();
}

// ---------------------------------------------------------------------------
// Sockets
// ---------------------------------------------------------------------------

void WebConfigServer::listen() {
  s_http.begin();
  _listening = true;
}

void WebConfigServer::closeListeners() {
  for (uint8_t i = 0; i < kChipSockets; i++) {
    if (EthernetServer::server_port[i] != kHttpPort) continue;
    EthernetServer::server_port[i] = 0;
    EthernetClient sock(i);
    const uint8_t st = sock.status();
    if (st != kSockListen && st != kSockSynRecv) continue;   // index reused by someone else
    sock.setConnectionTimeout(1);
    sock.stop();
  }
  _listening = false;
}

// Manual accept, mirroring EthernetServer::accept(): adopt every connected
// port-80 socket. The listener is re-armed only while a connection slot is free
// and at least kSockHttpReserve sockets are CLOSED, so the portal never takes
// the last socket DNS/NTP/DHCP and MQTT reconnects need.
void WebConfigServer::acceptClients() {
  bool listening = false;
  const uint32_t now = millis();
  for (uint8_t i = 0; i < kChipSockets; i++) {
    if (EthernetServer::server_port[i] != kHttpPort) continue;
    EthernetClient sock(i);
    const uint8_t st = sock.status();
    if (st == kSockEstablished || st == kSockCloseWait) {
      EthernetServer::server_port[i] = 0;   // ours now, like accept()
      Conn* slot = nullptr;
      for (int k = 0; k < WEBCONFIG_ETH_MAX_CLIENTS; k++) {
        if (_conns[k].state == CONN_FREE) { slot = &_conns[k]; break; }
      }
      if (slot == nullptr) {
        sock.setConnectionTimeout(1);
        sock.stop();   // reset: the browser retries
        continue;
      }
      Conn& c = *slot;
      c.client = new EthernetClient(sock);
      if (c.client == nullptr) {
        sock.setConnectionTimeout(1);
        sock.stop();
        continue;
      }
      const IPAddress rip = c.client->remoteIP();
      for (int b = 0; b < 4; b++) c.remote_ip[b] = rip[b];
      c.remote_port = c.client->remotePort();
      const int room = c.client->availableForWrite();
      c.tx_full = (uint16_t)(room > 0 ? room : 2048);
      c.state = CONN_READING;
      c.started_ms = now;
      c.deadline_ms = now + WEBCONFIG_ETH_REQUEST_TIMEOUT_MS;
      c.len = c.header_len = c.content_length = 0;
      c.buf[0] = 0;
    } else if (st == kSockListen || st == kSockSynRecv) {
      listening = true;
    } else {
      EthernetServer::server_port[i] = 0;   // closed (or taken over): no longer ours
    }
  }
  if (listening) return;
  bool slot_free = false;
  for (int k = 0; k < WEBCONFIG_ETH_MAX_CLIENTS; k++) {
    if (_conns[k].state == CONN_FREE) slot_free = true;
  }
  uint8_t closed = 0;
  for (uint8_t i = 0; i < kChipSockets; i++) {
    EthernetClient sock(i);
    if (sock.status() == kSockClosed) closed++;
  }
  if (slot_free && closed >= kSockHttpReserve) s_http.begin();
}

// The socket index still belongs to this connection: same peer, still a TCP
// connection. If the peer reset it, the index may already serve MQTT or DNS.
bool WebConfigServer::connStillOurs(Conn& c) {
  if (c.client == nullptr) return false;
  const uint8_t st = c.client->status();
  if (st != kSockEstablished && st != kSockCloseWait) return false;
  if (c.client->remotePort() != c.remote_port) return false;
  const IPAddress rip = c.client->remoteIP();
  for (int b = 0; b < 4; b++) {
    if (rip[b] != c.remote_ip[b]) return false;
  }
  return true;
}

// graceful: every byte was ACKed, so a FIN exchange is quick; otherwise reset.
// A socket that is no longer ours is only forgotten, never stopped.
void WebConfigServer::closeConn(Conn& c, bool graceful) {
  if (c.client != nullptr) {
    if (connStillOurs(c)) {
      c.client->setConnectionTimeout(graceful ? 20 : 1);
      c.client->stop();
    }
    delete c.client;
  }
  c.client = nullptr;
  c.state = CONN_FREE;
  c.len = c.header_len = c.content_length = 0;
  free(c.tx_buf);
  c.tx_buf = nullptr;
  c.tx_len = c.tx_cap = c.tx_off = 0;
  c.tx_body = nullptr;
  c.tx_body_len = c.tx_body_off = 0;
}

void WebConfigServer::beginResponse(Conn& c, uint32_t now) {
  c.state = CONN_SENDING;
  c.deadline_ms = now + WEBCONFIG_ETH_SEND_TIMEOUT_MS;
}

void WebConfigServer::serviceClient(Conn& c, uint32_t now) {
  if (c.state == CONN_FREE) return;
  if (!connStillOurs(c)) {
    // Peer closed early, reset, or the index was reassigned. A CLOSE_WAIT peer
    // that sent its whole request and half-closed stays ours (handled above).
    closeConn(c);
    return;
  }
  if ((int32_t)(now - c.deadline_ms) > 0) {
    closeConn(c);   // request never completed, or the peer stopped reading
    return;
  }

  if (c.state == CONN_SENDING) {
    // Write only what fits in free TX space right now, so socketSend() never
    // spins waiting for room. Two 1 KB segments stay in flight, which keeps the
    // peer from sitting on a delayed ACK; a peer that stops reading just leaves
    // the buffer full until the send deadline resets the connection.
    if (c.client->availableForWrite() < (int)kWriteChunk) return;
    const uint8_t* src;
    size_t left;
    size_t* off;
    if (c.tx_off < c.tx_len) {
      src = c.tx_buf + c.tx_off; left = c.tx_len - c.tx_off; off = &c.tx_off;
    } else if (c.tx_body && c.tx_body_off < c.tx_body_len) {
      src = c.tx_body + c.tx_body_off; left = c.tx_body_len - c.tx_body_off; off = &c.tx_body_off;
    } else {
      c.state = CONN_DRAINING;
      return;
    }
    const size_t n = left < kWriteChunk ? left : kWriteChunk;
    if (c.client->write(src, n) != n) {
      closeConn(c);
      return;
    }
    *off += n;
    return;
  }

  if (c.state == CONN_DRAINING) {
    if (c.client->availableForWrite() >= (int)c.tx_full) closeConn(c, true);
    return;
  }

  // CONN_READING
  const size_t cap = sizeof(c.buf) - 1;
  int avail = c.client->available();
  while (avail > 0 && c.len < cap) {
    size_t want = (size_t)avail;
    if (want > cap - c.len) want = cap - c.len;
    int n = c.client->read((uint8_t*)c.buf + c.len, want);
    if (n <= 0) break;
    c.len += (size_t)n;
    avail = c.client->available();
  }
  c.buf[c.len] = 0;
  if (c.len == 0) {
    if ((uint32_t)(now - c.started_ms) > WEBCONFIG_ETH_IDLE_TIMEOUT_MS) closeConn(c);   // pre-connect
    return;
  }

  if (c.header_len == 0) {
    char* end = strstr(c.buf, "\r\n\r\n");
    if (end == nullptr) {
      if (c.len >= MAX_HEADER) {
        sendError(c, 431, "headers too large");
        beginResponse(c, now);
      }
      return;
    }
    c.header_len = (size_t)(end - c.buf) + 4;
    if (c.header_len > MAX_HEADER) {
      sendError(c, 431, "headers too large");
      beginResponse(c, now);
      return;
    }
    c.content_length = 0;
    for (char* p = c.buf; p < end; p++) {
      if ((p == c.buf || p[-1] == '\n') && strncasecmp(p, "Content-Length:", 15) == 0) {
        c.content_length = (size_t)strtoul(p + 15, nullptr, 10);
        break;
      }
    }
    if (c.content_length > MAX_BODY) {
      sendError(c, 413, "body too large");
      beginResponse(c, now);
      return;
    }
  }

  if (c.len >= c.header_len + c.content_length) {
    Request r;
    if (parseRequest(c, r)) {
      dispatch(c, r);
    } else {
      sendError(c, 400, "bad request");
    }
    beginResponse(c, now);
  }
}

bool WebConfigServer::parseRequest(Conn& c, Request& r) {
  memset(&r, 0, sizeof(r));
  r.query = "";
  // Body: NUL-terminate right after Content-Length bytes (buf has room).
  if (c.content_length > 0) {
    c.buf[c.header_len + c.content_length] = 0;
    r.body = c.buf + c.header_len;
    r.body_len = c.content_length;
  }
  // Split header lines in place.
  c.buf[c.header_len - 4] = 0;
  char* line = c.buf;
  char* eol = strstr(line, "\r\n");
  if (eol) *eol = 0;
  // Request line: METHOD SP target SP version
  char* sp1 = strchr(line, ' ');
  if (!sp1) return false;
  *sp1 = 0;
  char* target = sp1 + 1;
  char* sp2 = strchr(target, ' ');
  if (sp2) *sp2 = 0;
  strncpy(r.method, line, sizeof(r.method) - 1);
  char* q = strchr(target, '?');
  if (q) {
    *q = 0;
    r.query = q + 1;
  }
  strncpy(r.path, target, sizeof(r.path) - 1);

  char* h = eol ? eol + 2 : nullptr;
  while (h && *h) {
    char* next = strstr(h, "\r\n");
    if (next) { *next = 0; next += 2; }
    char* colon = strchr(h, ':');
    if (colon) {
      *colon = 0;
      char* val = colon + 1;
      while (*val == ' ' || *val == '\t') val++;
      if (strcasecmp(h, "Cookie") == 0) r.cookie = val;
      else if (strcasecmp(h, "If-None-Match") == 0) r.if_none_match = val;
    }
    h = next;
  }
  return r.method[0] != 0 && r.path[0] == '/';
}

bool WebConfigServer::queryParam(const char* query, const char* name, char* out, size_t out_len) {
  if (!query || !*query || out_len == 0) return false;
  const size_t nlen = strlen(name);
  const char* p = query;
  while (*p) {
    const char* amp = strchr(p, '&');
    const size_t seg = amp ? (size_t)(amp - p) : strlen(p);
    if (seg >= nlen && strncmp(p, name, nlen) == 0 && (seg == nlen || p[nlen] == '=')) {
      const char* v = (seg == nlen) ? p + nlen : p + nlen + 1;
      size_t vlen = (size_t)(p + seg - v);
      if (vlen >= out_len) vlen = out_len - 1;
      memcpy(out, v, vlen);
      out[vlen] = 0;
      return true;
    }
    if (!amp) break;
    p = amp + 1;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Responses
// ---------------------------------------------------------------------------

bool WebConfigServer::txAppend(Conn& c, const void* data, size_t len) {
  if (len == 0) return true;
  if (c.tx_len + len > c.tx_cap) {
    size_t cap = c.tx_cap ? c.tx_cap : 512;
    while (cap < c.tx_len + len) cap *= 2;
    uint8_t* grown = (uint8_t*)realloc(c.tx_buf, cap);
    if (grown == nullptr) return false;
    c.tx_buf = grown;
    c.tx_cap = cap;
  }
  memcpy(c.tx_buf + c.tx_len, data, len);
  c.tx_len += len;
  return true;
}

void WebConfigServer::sendHead(Conn& c, int code, const char* type, size_t len,
                               const char* extra_headers) {
  char head[384];
  int n = snprintf(head, sizeof(head),
                   "HTTP/1.1 %d %s\r\n"
                   "Content-Type: %s\r\n"
                   "Content-Length: %u\r\n"
                   "Cache-Control: no-store\r\n"
                   "Connection: close\r\n"
                   "%s\r\n",
                   code, statusText(code), type ? type : "text/plain", (unsigned)len,
                   extra_headers ? extra_headers : "");
  if (n <= 0 || (size_t)n >= sizeof(head)) {
    static const char fallback[] =
        "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    txAppend(c, fallback, sizeof(fallback) - 1);
    return;
  }
  txAppend(c, head, (size_t)n);
}

void WebConfigServer::sendJson(Conn& c, int code, const char* json, const char* extra_headers) {
  const size_t len = json ? strlen(json) : 0;
  sendHead(c, code, "application/json", len, extra_headers);
  if (len) txAppend(c, json, len);
}

template <typename TDoc>
void WebConfigServer::sendDoc(Conn& c, int code, const TDoc& doc) {
  const size_t len = measureJson(doc);
  char* out = (char*)malloc(len + 1);
  if (out == nullptr) {
    sendJson(c, 503, "{\"error\":\"out of memory\"}");
    return;
  }
  serializeJson(doc, out, len + 1);
  sendHead(c, code, "application/json", len);
  txAppend(c, out, len);
  free(out);
}

void WebConfigServer::sendError(Conn& c, int code, const char* error) {
  JsonDocument d;
  d["error"] = error;
  sendDoc(c, code, d);
}

static bool sessionCookie(const char* cookie, char* token) {
  const char* idx = cookie ? strstr(cookie, "wcs=") : NULL;
  if (!idx || strlen(idx + 4) < WebSessions::kTokenLen) return false;
  memcpy(token, idx + 4, WebSessions::kTokenLen);
  token[WebSessions::kTokenLen] = 0;
  return true;
}

bool WebConfigServer::checkAuth(const Request& r) {
  if (_mode != MODE_LAN) return false;
  char token[WebSessions::kTokenLen + 1];
  return sessionCookie(r.cookie, token) && _sessions.touch(token, millis(), WEBCONFIG_SESSION_TTL_MS);
}

void WebConfigServer::dispatch(Conn& c, const Request& r) {
  Serial.printf("WC: http %s %s\n", r.method, r.path);
  if (_mode == MODE_OFF) {
    sendJson(c, 503, "{\"error\":\"webconfig stopped\"}");
    return;
  }
  const bool get = strcmp(r.method, "GET") == 0;
  const bool post = strcmp(r.method, "POST") == 0;
  const char* p = r.path;
  if (get && strcmp(p, "/") == 0) handleRoot(c, r);
  else if (get && strcmp(p, "/api/status") == 0) handleStatus(c, r);
  else if (get && strcmp(p, "/api/presets") == 0) handlePresets(c, r);
  else if (post && strcmp(p, "/api/login") == 0) handleLogin(c, r);
  else if (post && strcmp(p, "/api/logout") == 0) handleLogout(c, r);
  else if (get && strcmp(p, "/api/config/result") == 0) handleConfigResult(c, r);
  else if (get && strcmp(p, "/api/config") == 0) handleConfigGet(c, r);
  else if (post && strcmp(p, "/api/config") == 0) handleConfigPost(c, r);
  else if (get && strcmp(p, "/api/cli/result") == 0) handleCliResult(c, r);
  else if (post && strcmp(p, "/api/cli") == 0) handleCliPost(c, r);
  else if (get && strcmp(p, "/api/stats") == 0) handleStats(c, r);
  else if (get && strcmp(p, "/api/scan") == 0) handleScan(c, r);
  else if (post && strcmp(p, "/api/reboot") == 0) handleReboot(c, r);
  else sendHead(c, 404, "text/plain", 0);
}

// ---------------------------------------------------------------------------
// tick (loop task)
// ---------------------------------------------------------------------------

void WebConfigServer::probeBoardCommands() {
  char cmd[48], reply[160];
  uint8_t mask = 0;
  for (size_t i = 0; i < WC_BOARD_CMD_COUNT; i++) {
    snprintf(cmd, sizeof(cmd), "get %s", WC_BOARD_CMDS[i]);
    reply[0] = 0;
    _cb->execCommand(cmd, reply);
    if (reply[0] == '>') mask |= (uint8_t)(1 << i);
  }
  _board_cmds = mask;
  _board_cmds_probed = true;
}

void WebConfigServer::tick(uint32_t now) {
  if (_stopping) {
    finalizeTeardown();
    return;
  }
  if (_mode == MODE_OFF) return;

  if (!_board_cmds_probed) probeBoardCommands();

  if (_initial_setup && _setup_reminder_at != 0 &&
      (int32_t)(now - _setup_reminder_at) >= 0) {
    char ip[16];
    formatIp(ip, sizeof(ip), Ethernet.localIP());
    Serial.printf("WC: Ethernet setup http://%s/ code %s\n", ip, _setup_code);
    _setup_reminder_at = now + 60000;
    if (_setup_reminder_at == 0) _setup_reminder_at = 1;
  }

  // Socket status polls are SPI transactions; the mesh loop spins fast, so
  // look for new connections every few ms rather than on every pass.
  // Existing connections first: one the peer reset is released before any
  // socketBegin() below could hand its index to someone else.
  for (int i = 0; i < WEBCONFIG_ETH_MAX_CLIENTS; i++) serviceClient(_conns[i], now);
  if (networkReady() && (uint32_t)(now - _last_accept_ms) >= 10) {
    _last_accept_ms = now;
    acceptClients();
  }

  if (_batch_state == BATCH_PENDING) drainBatch(now);

  if (WebConfigBatch::rebootDue(_reboot_at, now)) {
    Serial.printf("WC: rebooting now (%s)\n", _batch_reboot_armed ? "confirmed" : "fallback");
    _cb->rebootNow();
  }

  if ((int32_t)(_stats_wanted_until - now) > 0 && (now - _stats_built_at) >= 2000) {
    _cb->buildStatsJson(_stats_json, sizeof(_stats_json));
    _stats_built_at = now;
  }
}

void WebConfigServer::drainBatch(uint32_t now) {
  if (_batch_next == 0) {
    _cb->onConfigBatchStart();
  } else if (WebConfigBatch::drainMustWait(_batch_next, _batch_count, now, _batch_last_cmd)) {
    return;
  }
  if (_batch_next < _batch_count) {
    BatchEntry& e = _batch[_batch_next++];
    e.reply[0] = 0;
    const uint32_t t0 = millis();
    if (_batch_kind == BATCH_CLI && wcIsDeferredReboot(e.cmd)) {
      strcpy(e.reply, "OK - reboot queued");
    } else {
      _cb->execCommand(e.cmd, e.reply);
    }
    if (e.reply[0] == 0) strcpy(e.reply, "OK");
    const bool set_admin_pwd = wcIsAdminPasswordKey(e.key) || wcCliEchoesSecret(e.cmd);
    if (set_admin_pwd) strcpy(e.reply, "OK");
    if (set_admin_pwd) _admin_pwd_set = true;
    if (_batch_kind == BATCH_CLI && wcIsSecretReadCommand(e.cmd)) wcMaskSecretReply(e.reply);
    if (_batch_kind != BATCH_CLI || WebConfigBatch::cliReplyGatesReboot(e.cmd)) {
      _batch_all_ok = WebConfigBatch::nextAllOk(
          _batch_all_ok, WebConfigBatch::cliWriteSucceeded(e.reply));
    }
    _batch_last_cmd = millis();
    if (_batch_kind == BATCH_CLI) {
      Serial.printf("WC: cli %d/%d took %lums\n", (int)_batch_next, (int)_batch_count,
                    (unsigned long)(_batch_last_cmd - t0));
    } else {
      Serial.printf("WC: cmd %d/%d '%s' took %lums\n", (int)_batch_next, (int)_batch_count,
                    e.key, (unsigned long)(_batch_last_cmd - t0));
    }
    if (!WebConfigBatch::drainFinished(_batch_next, _batch_count)) return;
  }
  if (_initial_setup && _admin_pwd_set && _batch_all_ok && _mode == MODE_LAN) {
    if (_cb->onInitialSetupComplete()) {
      _initial_setup = false;
      _setup_code[0] = 0;
    } else {
      _batch_all_ok = false;
    }
  }
  _cb->onConfigBatchEnd();
  _batch_state = BATCH_DONE;
  if (WebConfigBatch::finishRebootAt(_batch_reboot, _batch_all_ok, now) != 0) {
    _reboot_at = WebConfigBatch::finishRebootAt(_batch_reboot, _batch_all_ok, now);
  }
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------

void WebConfigServer::handleRoot(Conn& c, const Request& r) {
  if (r.if_none_match && strcmp(r.if_none_match, WEBCONFIG_HTML_ETAG) == 0) {
    char extra[64];
    snprintf(extra, sizeof(extra), "ETag: %s\r\n", WEBCONFIG_HTML_ETAG);
    sendHead(c, 304, "text/html", 0, extra);
    return;
  }
  char extra[96];
  snprintf(extra, sizeof(extra), "Content-Encoding: gzip\r\nETag: %s\r\n", WEBCONFIG_HTML_ETAG);
  sendHead(c, 200, "text/html", WEBCONFIG_HTML_GZ_LEN, extra);
  c.tx_body = WEBCONFIG_HTML_GZ;   // streamed from flash by serviceClient()
  c.tx_body_len = WEBCONFIG_HTML_GZ_LEN;
  c.tx_body_off = 0;
}

void WebConfigServer::handleStatus(Conn& c, const Request& r) {
  const bool authed = checkAuth(r);
  JsonDocument doc;
  doc["mode"] = "lan";
  doc["auth"] = authed;
  doc["needs_setup"] = !mqttNetworkSetupComplete(_obs);
  doc["name"] = (const char*)_prefs->node_name;
  char node_id[17];
  for (int i = 0; i < 8; i++) sprintf(&node_id[i * 2], "%02x", _pub_key[i]);
  doc["node_id"] = node_id;
  doc["fw"] = _fw_ver;
  doc["build_date"] = _build_date;
  doc["role"] = _role;
  doc["board"] = _board_name;
  if (_board_cmds_probed) {
    char board_cmds[80];
    size_t n = 0;
    board_cmds[0] = 0;
    for (size_t i = 0; i < WC_BOARD_CMD_COUNT && n < sizeof(board_cmds) - 1; i++) {
      if (!(_board_cmds & (1 << i))) continue;
      int w = snprintf(&board_cmds[n], sizeof(board_cmds) - n, "%s%s", n ? "," : "",
                       WC_BOARD_CMDS[i]);
      if (w < 0) break;
      n += (size_t)w;
    }
    doc["board_cmds"] = board_cmds;
  }
  doc["uptime_s"] = millis() / 1000;
  doc["runtime_slots"] = RUNTIME_MQTT_SLOTS;
  doc["max_slots"] = MAX_MQTT_SLOTS;
  doc["active_slots"] = MQTTBridge::getMaxActiveSlots();
  doc["max_cmds"] = MAX_BATCH;
  doc["has_wifi"] = false;   // wired-only: the page hides the WiFi settings card
  sendDoc(c, 200, doc);
}

void WebConfigServer::handleLogin(Conn& c, const Request& r) {
  const uint32_t now = millis();
  if (_login_lock_until && (int32_t)(now - _login_lock_until) < 0) {
    sendJson(c, 429, "{\"error\":\"locked, retry in 30s\"}");
    return;
  }
  JsonDocument doc;
  if (!r.body || deserializeJson(doc, r.body, r.body_len) != DeserializationError::Ok) {
    sendJson(c, 400, "{\"error\":\"bad request\"}");
    return;
  }
  const char* pwd = doc["password"] | "";
  const char* expected = _initial_setup ? _setup_code : _prefs->password;
  const size_t expected_size = _initial_setup ? sizeof(_setup_code) : sizeof(_prefs->password);
  if (!fixedTimeEquals(pwd, expected, expected_size)) {
    if (++_login_fails >= 5) {
      _login_lock_until = now + 30000;
      if (_login_lock_until == 0) _login_lock_until = 1;
      _login_fails = 0;
    }
    sendJson(c, 401, "{\"error\":\"wrong password\"}");
    return;
  }
  _login_fails = 0;
  _login_lock_until = 0;
  uint32_t generation = ++_session_generation;
  if (generation == 0) generation = ++_session_generation;
  uint8_t token_bytes[16];
  SHA256 token_hmac;
  token_hmac.resetHMAC(_session_secret, sizeof(_session_secret));
  token_hmac.update(reinterpret_cast<const uint8_t*>(&generation), sizeof(generation));
  token_hmac.finalizeHMAC(_session_secret, sizeof(_session_secret), token_bytes,
                          sizeof(token_bytes));
  char session_token[WebSessions::kTokenLen + 1];
  bytesToHex(session_token, token_bytes, sizeof(token_bytes));
  memset(token_bytes, 0, sizeof(token_bytes));
  _sessions.add(session_token, now, WEBCONFIG_SESSION_TTL_MS);

  char cookie[96];
  snprintf(cookie, sizeof(cookie), "Set-Cookie: wcs=%s; HttpOnly; SameSite=Lax; Path=/\r\n",
           session_token);
  sendJson(c, 200, "{\"ok\":true}", cookie);
}

void WebConfigServer::handleLogout(Conn& c, const Request& r) {
  char token[WebSessions::kTokenLen + 1];
  if (sessionCookie(r.cookie, token)) _sessions.remove(token);
  sendJson(c, 200, "{\"ok\":true}", "Set-Cookie: wcs=; Max-Age=0; Path=/\r\n");
}

void WebConfigServer::handleConfigGet(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }

  JsonDocument doc;
  JsonObject radio = doc["radio"].to<JsonObject>();
  radio["freq"] = (double)roundf(_prefs->freq * 1000.0f) / 1000.0;
  radio["bw"] = (double)roundf(_prefs->bw * 100.0f) / 100.0;
  radio["sf"] = _prefs->sf;
  radio["cr"] = _prefs->cr;
  radio["tx"] = _prefs->tx_power_dbm;
  radio["af"] = _prefs->airtime_factor;
  radio["rxdelay"] = _prefs->rx_delay_base;
  radio["txdelay"] = _prefs->tx_delay_factor;
  radio["cad"] = (bool)_prefs->cad_enabled;
  radio["rxgain"] = (bool)_prefs->rx_boosted_gain;
  radio["fem_rxgain"] = (bool)_prefs->radio_fem_rxgain;
  radio["fem_txgain"] = (bool)_prefs->radio_fem_txgain;
  radio["repeat"] = !(bool)_prefs->disable_fwd;
  radio["flood_max"] = _prefs->flood_max;
  radio["flood_max_advert"] = _prefs->flood_max_advert;
  radio["flood_max_unscoped"] = _prefs->flood_max_unscoped;
  static const char* const LOOP_MODES[] = { "off", "minimal", "moderate", "strict" };
  radio["loop_detect"] = LOOP_MODES[_prefs->loop_detect <= LOOP_DETECT_STRICT ? _prefs->loop_detect : 0];
  radio["name"] = (const char*)_prefs->node_name;
  radio["lat"] = _prefs->node_lat;
  radio["lon"] = _prefs->node_lon;
  radio["advert_interval"] = _prefs->advert_interval * 2;
  radio["flood_advert_interval"] = _prefs->flood_advert_interval;

  JsonObject wifi = doc["wifi"].to<JsonObject>();
  wifi["ssid"] = (const char*)_obs->wifi_ssid;
  wifi["pwd"] = _obs->wifi_password[0] ? SECRET_SENTINEL : "";
  wifi["powersave"] = WifiPowerSavePolicy::nameFor(_obs->wifi_power_save);

  JsonObject mqtt = doc["mqtt"].to<JsonObject>();
  mqtt["origin"] = (const char*)_obs->mqtt_origin;
  mqtt["iata"] = (const char*)_obs->mqtt_iata;
  mqtt["status"] = (bool)_obs->mqtt_status_enabled;
  mqtt["packets"] = (bool)_obs->mqtt_packets_enabled;
  mqtt["raw"] = (bool)_obs->mqtt_raw_enabled;
  mqtt["tx"] = _obs->mqtt_tx_enabled == 2 ? "advert" : _obs->mqtt_tx_enabled == 1 ? "on" : "off";
  mqtt["rx"] = (bool)_obs->mqtt_rx_enabled;
  mqtt["advert_verify"] = (bool)_obs->mqtt_advert_verify;
  mqtt["interval"] = _obs->mqtt_status_interval / 60000;
  mqtt["neighbors"] = (bool)_obs->mqtt_neighbors_enabled;
  mqtt["neighbors_interval"] = _obs->mqtt_neighbors_interval / 3600000UL;
  mqtt["timezone"] = (const char*)_obs->timezone_string;
  mqtt["timezone_offset"] = _obs->timezone_offset;
  mqtt["ntp"] = (const char*)_obs->mqtt_ntp_server;
  mqtt["owner"] = (const char*)_obs->mqtt_owner_public_key;
  mqtt["email"] = (const char*)_obs->mqtt_email;
  mqtt["snmp"] = (bool)_obs->snmp_enabled;
  mqtt["snmp_community"] = (const char*)_obs->snmp_community;

  JsonObject webconfig = doc["webconfig"].to<JsonObject>();
  webconfig["autostart"] = (bool)_obs->webconfig_autostart;

  JsonArray slots = mqtt["slots"].to<JsonArray>();
  for (int i = 0; i < MAX_MQTT_SLOTS; i++) {
    JsonObject s = slots.add<JsonObject>();
    s["preset"] = (const char*)_obs->mqtt_slot_preset[i];
    s["server"] = (const char*)_obs->mqtt_slot_host[i];
    s["port"] = _obs->mqtt_slot_port[i];
    s["username"] = (const char*)_obs->mqtt_slot_username[i];
    s["password"] = _obs->mqtt_slot_password[i][0] ? SECRET_SENTINEL : "";
    s["token"] = _obs->mqtt_slot_token[i][0] ? SECRET_SENTINEL : "";
    s["topic"] = (const char*)_obs->mqtt_slot_topic[i];
    s["audience"] = (const char*)_obs->mqtt_slot_audience[i];
    char filter_text[MQTTPacketFilter::kFilterTextSize];
    if (MQTTPacketFilter::format(_obs->mqtt_slot_packet_filter[i], filter_text,
                                 sizeof(filter_text))) {
      s["filter"] = filter_text;   // mutable char[] is copied: buffer reused next slot
    } else {
      s["filter"] = "all";
    }
  }
  sendDoc(c, 200, doc);
}

void WebConfigServer::handleConfigPost(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  JsonDocument doc;
  if (!r.body || deserializeJson(doc, r.body, r.body_len) != DeserializationError::Ok) {
    sendJson(c, 400, "{\"error\":\"bad json\"}");
    return;
  }
  const bool reboot_after = doc["reboot"] | false;
  const char* reqid = doc["reqid"] | "";
  if (!wcIsValidReqId(reqid)) {
    sendJson(c, 400, "{\"error\":\"bad reqid\"}");
    return;
  }
  JsonObject set = doc["set"];

  const WebConfigBatch::State bstate = toSpecState(_batch_state);
  const bool reqid_matches = (strcmp(reqid, _batch_reqid) == 0);
  const WebConfigBatch::PostOutcome pre =
      WebConfigBatch::classifyPost(bstate, reqid_matches, 1, reboot_after);
  if (pre == WebConfigBatch::PostOutcome::Replay) {
    JsonDocument ack;
    ack["state"] = WebConfigBatch::replayStateName(bstate);
    ack["count"] = _batch_count;
    ack["reqid"] = (const char*)_batch_reqid;
    sendDoc(c, 202, ack);
    return;
  }
  if (pre == WebConfigBatch::PostOutcome::Busy) {
    JsonDocument bd;
    bd["error"] = "busy";
    bd["reqid"] = (const char*)_batch_reqid;
    sendDoc(c, 409, bd);
    return;
  }

  if (_initial_setup && set["password"].isNull() &&
      (reboot_after || !set["wifi.ssid"].isNull())) {
    sendJson(c, 400, "{\"error\":\"admin password required for initial setup\"}");
    return;
  }

  int count = 0;
  for (JsonPair kv : set) {
    const char* key = kv.key().c_str();
    const char* val = kv.value().as<const char*>();
    const bool admin_pwd = wcIsAdminPasswordKey(key);
    if (!val || (!wcIsAllowedSetKey(key) && !admin_pwd)) {
      char safe_key[33];
      strncpy(safe_key, key, sizeof(safe_key) - 1);
      safe_key[sizeof(safe_key) - 1] = 0;
      JsonDocument ed;
      ed["error"] = "bad key";
      ed["key"] = (const char*)safe_key;
      sendDoc(c, 400, ed);
      return;
    }
    if (admin_pwd && !wcIsValidAdminPassword(val)) {
      sendJson(c, 400,
               "{\"error\":\"admin password must be 1-15 characters with no line breaks\"}");
      return;
    }
    if (wcIsSecretKey(key) && strcmp(val, SECRET_SENTINEL) == 0) continue;
    if (count >= MAX_BATCH) {
      sendJson(c, 400, "{\"error\":\"too many changes\"}");
      return;
    }
    BatchEntry& e = _batch[count];
    strncpy(e.key, key, sizeof(e.key) - 1);
    e.key[sizeof(e.key) - 1] = 0;
    int pos = admin_pwd ? snprintf(e.cmd, sizeof(e.cmd), "password ")
                        : snprintf(e.cmd, sizeof(e.cmd), "set %s ", key);
    bool overflow = false;
    for (const char* p = val; *p; p++) {
      if (*p == '\r' || *p == '\n') continue;
      if (pos >= (int)sizeof(e.cmd) - 1) { overflow = true; break; }
      e.cmd[pos++] = *p;
    }
    e.cmd[pos] = 0;
    if (overflow) {
      char safe_key[33];
      strncpy(safe_key, key, sizeof(safe_key) - 1);
      safe_key[sizeof(safe_key) - 1] = 0;
      JsonDocument ed;
      ed["error"] = "value too long";
      ed["key"] = (const char*)safe_key;
      sendDoc(c, 400, ed);
      return;
    }
    count++;
  }
  if (WebConfigBatch::classifyPost(bstate, reqid_matches, count, reboot_after) ==
      WebConfigBatch::PostOutcome::NoChanges) {
    sendJson(c, 400, "{\"error\":\"no changes\"}");
    return;
  }
  _batch_kind = BATCH_CONFIG;
  _batch_count = count;
  _batch_next = 0;
  _batch_reboot = reboot_after;
  _batch_reboot_armed = false;
  _batch_all_ok = true;
  strncpy(_batch_reqid, reqid, sizeof(_batch_reqid) - 1);
  _batch_reqid[sizeof(_batch_reqid) - 1] = 0;
  _batch_state = BATCH_PENDING;
  Serial.printf("WC: config POST accepted, %d cmds, reboot=%d\n", count, (int)reboot_after);

  JsonDocument ack;
  ack["state"] = "pending";
  ack["count"] = count;
  ack["reqid"] = (const char*)_batch_reqid;
  sendDoc(c, 202, ack);
}

void WebConfigServer::handleConfigResult(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  char requested_reqid[24];
  if (!queryParam(r.query, "reqid", requested_reqid, sizeof(requested_reqid)) ||
      !wcIsValidReqId(requested_reqid)) {
    sendJson(c, 400, "{\"error\":\"bad reqid\"}");
    return;
  }
  const bool mine = (_batch_kind == BATCH_CONFIG) && (strcmp(requested_reqid, _batch_reqid) == 0);
  const WebConfigBatch::ResultOutcome outcome =
      WebConfigBatch::classifyResult(toSpecState(_batch_state), mine);
  if (outcome == WebConfigBatch::ResultOutcome::Idle) {
    JsonDocument idle;
    idle["state"] = "idle";
    idle["reqid"] = (const char*)requested_reqid;
    sendDoc(c, 200, idle);
    return;
  }
  if (outcome == WebConfigBatch::ResultOutcome::Unknown) {
    sendJson(c, 404, "{\"error\":\"unknown request\"}");
    return;
  }
  if (outcome == WebConfigBatch::ResultOutcome::Pending) {
    JsonDocument pd;
    pd["state"] = "pending";
    pd["reqid"] = (const char*)_batch_reqid;
    sendDoc(c, 200, pd);
    return;
  }
  JsonDocument doc;
  doc["state"] = "done";
  doc["reboot"] = WebConfigBatch::doneReportsReboot(_batch_reboot, _batch_all_ok);
  doc["all_ok"] = _batch_all_ok;
  doc["reqid"] = (const char*)_batch_reqid;
  JsonArray results = doc["results"].to<JsonArray>();
  for (int i = 0; i < _batch_count; i++) {
    JsonObject o = results.add<JsonObject>();
    o["key"] = (const char*)_batch[i].key;
    o["reply"] = (const char*)_batch[i].reply;
  }
  if (WebConfigBatch::shouldArmConfirmReboot(toSpecState(_batch_state), _batch_reboot,
                                             _batch_all_ok, _batch_reboot_armed)) {
    _batch_reboot_armed = true;
    _reboot_at = WebConfigBatch::confirmRebootAt(millis());
  }
  sendDoc(c, 200, doc);
}

void WebConfigServer::handleCliPost(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  JsonDocument doc;
  if (!r.body || deserializeJson(doc, r.body, r.body_len) != DeserializationError::Ok) {
    sendJson(c, 400, "{\"error\":\"bad json\"}");
    return;
  }
  const char* reqid = doc["reqid"] | "";
  if (!wcIsValidReqId(reqid)) {
    sendJson(c, 400, "{\"error\":\"bad reqid\"}");
    return;
  }
  JsonArray cmds = doc["cmds"];
  if (cmds.isNull()) {
    sendJson(c, 400, "{\"error\":\"no commands\"}");
    return;
  }

  const WebConfigBatch::State bstate = toSpecState(_batch_state);
  const bool reqid_matches = (strcmp(reqid, _batch_reqid) == 0);
  const WebConfigBatch::PostOutcome pre =
      WebConfigBatch::classifyPost(bstate, reqid_matches, 1, false);
  if (pre == WebConfigBatch::PostOutcome::Replay) {
    JsonDocument ack;
    ack["state"] = (bstate == WebConfigBatch::State::Done) ? "done" : "running";
    ack["total"] = _batch_count;
    ack["reqid"] = (const char*)_batch_reqid;
    sendDoc(c, 202, ack);
    return;
  }
  if (pre == WebConfigBatch::PostOutcome::Busy) {
    JsonDocument bd;
    bd["error"] = "busy";
    bd["reqid"] = (const char*)_batch_reqid;
    sendDoc(c, 409, bd);
    return;
  }

  int count = 0;
  bool defer_reboot = false, seq_sets_pwd = false, seq_sets_ssid = false;
  for (JsonVariant v : cmds) {
    const char* raw = v.as<const char*>();
    if (!raw) continue;
    if (count >= MAX_BATCH) {
      JsonDocument ed;
      ed["error"] = "too many commands";
      ed["max"] = MAX_BATCH;
      sendDoc(c, 413, ed);
      return;
    }
    BatchEntry& e = _batch[count];
    int pos = 0;
    for (const char* p = raw; *p; p++) {
      if (*p == '\r' || *p == '\n') continue;
      if (pos == 0 && (*p == ' ' || *p == '\t')) continue;
      if (pos >= (int)sizeof(e.cmd) - 1) {
        sendJson(c, 400, "{\"error\":\"command too long\"}");
        return;
      }
      e.cmd[pos++] = *p;
    }
    while (pos > 0 && (e.cmd[pos - 1] == ' ' || e.cmd[pos - 1] == '\t')) pos--;
    e.cmd[pos] = 0;
    if (pos == 0) continue;
    const char* why = wcCliUnavailable(e.cmd);
    if (why) {
      sendError(c, 400, why);
      return;
    }
    e.key[0] = 0;
    if (wcIsDeferredReboot(e.cmd)) defer_reboot = true;
    if (strncmp(e.cmd, "password ", 9) == 0) seq_sets_pwd = true;
    if (strncmp(e.cmd, "set wifi.ssid ", 14) == 0) seq_sets_ssid = true;
    count++;
  }
  if (count == 0) {
    sendJson(c, 400, "{\"error\":\"no commands\"}");
    return;
  }
  if (_initial_setup && !seq_sets_pwd && !_admin_pwd_set && (defer_reboot || seq_sets_ssid)) {
    sendJson(c, 400,
             "{\"error\":\"admin password required for initial setup — "
             "run `password <new-password>` first\"}");
    return;
  }

  _batch_kind = BATCH_CLI;
  _batch_count = count;
  _batch_next = 0;
  _batch_reboot = defer_reboot;
  _batch_reboot_armed = false;
  _batch_all_ok = true;
  strncpy(_batch_reqid, reqid, sizeof(_batch_reqid) - 1);
  _batch_reqid[sizeof(_batch_reqid) - 1] = 0;
  _batch_state = BATCH_PENDING;
  Serial.printf("WC: cli POST accepted, %d cmds, reboot=%d\n", count, (int)defer_reboot);

  JsonDocument ack;
  ack["state"] = "running";
  ack["total"] = count;
  ack["reqid"] = (const char*)_batch_reqid;
  sendDoc(c, 202, ack);
}

void WebConfigServer::handleCliResult(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  char requested_reqid[24];
  if (!queryParam(r.query, "reqid", requested_reqid, sizeof(requested_reqid)) ||
      !wcIsValidReqId(requested_reqid)) {
    sendJson(c, 400, "{\"error\":\"bad reqid\"}");
    return;
  }
  int from = 0;
  char from_text[12];
  if (queryParam(r.query, "from", from_text, sizeof(from_text))) {
    from = atoi(from_text);
    if (from < 0) from = 0;
  }
  const bool mine = (_batch_kind == BATCH_CLI) && (strcmp(requested_reqid, _batch_reqid) == 0);
  const WebConfigBatch::ResultOutcome outcome =
      WebConfigBatch::classifyResult(toSpecState(_batch_state), mine);
  if (outcome == WebConfigBatch::ResultOutcome::Idle) {
    JsonDocument idle;
    idle["state"] = "idle";
    idle["reqid"] = (const char*)requested_reqid;
    sendDoc(c, 200, idle);
    return;
  }
  if (outcome == WebConfigBatch::ResultOutcome::Unknown) {
    sendJson(c, 404, "{\"error\":\"unknown request\"}");
    return;
  }
  const int produced = _batch_next;
  const int page = WebConfigBatch::cliPageCount(from, produced, WebConfigBatch::kCliResultPage);
  const bool final_read =
      WebConfigBatch::cliReadIsFinal(toSpecState(_batch_state), from, page, _batch_count);
  JsonDocument doc;
  doc["state"] = final_read ? "done" : "running";
  doc["reqid"] = (const char*)_batch_reqid;
  doc["total"] = _batch_count;
  doc["from"] = from;
  JsonArray results = doc["results"].to<JsonArray>();
  for (int i = from; i < from + page; i++) {
    JsonObject o = results.add<JsonObject>();
    o["ok"] = !WebConfigBatch::cliReplyIsFailure(_batch[i].reply);
    o["reply"] = (const char*)_batch[i].reply;
  }
  if (final_read) {
    doc["all_ok"] = _batch_all_ok;
    doc["reboot"] = WebConfigBatch::cliRebootAllowed(_batch_reboot, _batch_all_ok);
    if (_batch_reboot && !_batch_all_ok) doc["reboot_withheld"] = true;
    if (WebConfigBatch::shouldArmConfirmReboot(toSpecState(_batch_state), _batch_reboot,
                                               _batch_all_ok, _batch_reboot_armed)) {
      _batch_reboot_armed = true;
      _reboot_at = WebConfigBatch::confirmRebootAt(millis());
    }
  }
  sendDoc(c, 200, doc);
}

void WebConfigServer::handleStats(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  uint32_t until = millis() + 15000;
  if (until == 0) until = 1;
  _stats_wanted_until = until;
  if (_stats_json[0] == 0) {
    sendJson(c, 200, "{\"state\":\"pending\"}");
    return;
  }
  sendJson(c, 200, _stats_json);
}

void WebConfigServer::handleScan(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  sendJson(c, 200, "{\"state\":\"done\",\"networks\":[]}");   // no WiFi radio
}

void WebConfigServer::handlePresets(Conn& c, const Request& r) {
  (void)r;
  JsonDocument doc;
  JsonArray arr = doc["presets"].to<JsonArray>();
  for (int i = 0; i < MQTT_PRESET_COUNT; i++) {
    const MQTTPresetDef& p = MQTT_PRESETS[i];
    JsonObject o = arr.add<JsonObject>();
    o["name"] = p.name;
    if (p.topic_style == MQTT_TOPIC_MESHRANK) {
      o["needs"] = "token";
    } else if (mqttPresetNeedsSlotUsername(&p) && mqttPresetNeedsSlotPassword(&p)) {
      o["needs"] = "userpass";
    } else if (mqttPresetNeedsSlotPassword(&p)) {
      o["needs"] = "password";
    } else if (mqttPresetNeedsSlotUsername(&p)) {
      o["needs"] = "userpass";
    } else {
      o["needs"] = "none";
    }
  }
  sendDoc(c, 200, doc);
}

void WebConfigServer::handleReboot(Conn& c, const Request& r) {
  if (!checkAuth(r)) { sendJson(c, 401, "{\"error\":\"auth\"}"); return; }
  _reboot_at = millis() + 1500;
  if (_reboot_at == 0) _reboot_at = 1;
  sendJson(c, 200, "{\"ok\":true}");
}

#endif  // WITH_MQTT_BRIDGE && !ESP_PLATFORM && ETHERNET_ENABLED
