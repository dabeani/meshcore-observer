#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// LOCAL ADDITION (not in upstream): per-broker spreading-factor routing for
// radios that receive several SFs at once (LR2021, `set extra.sf`).
//
// `set mqttN.sf 9,10` sends only packets received on SF9 or SF10 to broker N;
// `all` (the default) sends every packet.
//
// The node's own adverts go out on the main SF and then once on every extra SF, so
// that nodes on those SFs learn about it: MyMesh::logTx() queues the copies,
// Dispatcher::beforeSend() announces them and CustomLR2021Wrapper switches the SF
// for that one transmission.
//
// Every SF is a mesh of its own; traffic never crosses from one to another:
//  - MyMesh::logRx() notes the SF in Packet::_sf, and a repeat goes out on that SF;
//  - a packet whose SF is unknown is not repeated (MyMesh::allowPacketForward());
//  - "already seen" is kept per SF (MultiSFMeshTables.h);
//  - answers go out on the SF of the request (Dispatcher::_reply_sf);
//  - `cad` listens on the SF of the packet to be sent (CadGuard.h).
//
// Other nodes may bridge SFs. That does no harm here: a bridged packet is repeated once
// on each SF it arrives on, never more, so this node cannot keep a loop going; and a
// direct route such as "us, bridge, us" works, as both passes count separately.
//
// Anything else this node starts by itself goes out on the main SF.
//
// An extra SF may be sent with a coding rate of its own (`set extra.cr`, see crFor()
// below), as meshes on different SFs use different ones.
//
// The feature is compiled in by
// -D WITH_MULTI_SF=1. To find every hook in upstream files after a merge:
//   grep -rn "MULTI_SF\|MultiSF\|NodeMeshTables\|mqtt_slot_sf" src examples variants webui scripts
//
// Pure logic, host-tested in test/test_multi_sf.
namespace MultiSF {

static const uint8_t kMinSF = 5;
static const uint8_t kMaxSF = 12;
static const uint16_t kAll = 0;            // no restriction; also what a missing setting reads as
static const uint16_t kValidMask = 0x1FE0; // bits 5..12, bit n = SFn
static const uint8_t kUnknownSF = 0xFF;    // Packet::_sf when the radio did not tell
static const size_t kTextSize = 24;        // "5,6,7,8,9,10,11,12" plus the terminator

inline bool isValid(uint16_t route) { return (route & ~kValidMask) == 0; }

// Accepts "", "all" or a list such as "8, 9,10".
inline bool parse(const char* text, uint16_t* route_out) {
  if (text == nullptr || route_out == nullptr) return false;
  while (*text == ' ') text++;
  if (*text == '\0' || strcmp(text, "all") == 0) {
    *route_out = kAll;
    return true;
  }
  uint16_t route = 0;
  for (;;) {
    while (*text == ' ') text++;
    if (*text < '0' || *text > '9') return false;
    unsigned sf = 0;
    while (*text >= '0' && *text <= '9') {
      sf = sf * 10u + static_cast<unsigned>(*text++ - '0');
      if (sf > kMaxSF) return false;
    }
    if (sf < kMinSF) return false;
    route |= static_cast<uint16_t>(1u << sf);
    while (*text == ' ') text++;
    if (*text == '\0') break;
    if (*text++ != ',') return false;
  }
  *route_out = route;
  return true;
}

// Writes "all" or an ascending list. `out` must hold kTextSize bytes.
inline void format(uint16_t route, char* out) {
  if ((route & kValidMask) == 0) {
    strcpy(out, "all");
    return;
  }
  size_t pos = 0;
  for (uint8_t sf = kMinSF; sf <= kMaxSF; ++sf) {
    if ((route & (1u << sf)) == 0) continue;
    if (pos > 0) out[pos++] = ',';
    if (sf >= 10) out[pos++] = '1';
    out[pos++] = static_cast<char>('0' + sf % 10);
  }
  out[pos] = '\0';
}

// Same, for a zero-terminated list such as NodePrefs::extra_sf. "off" when empty.
inline void formatExtra(const uint8_t* extra_sf, char* out) {
  uint16_t mask = 0;
  for (int i = 0; i < 3 && extra_sf[i] != 0; ++i) {
    if (extra_sf[i] >= kMinSF && extra_sf[i] <= kMaxSF) mask |= static_cast<uint16_t>(1u << extra_sf[i]);
  }
  if (mask == 0) strcpy(out, "off");
  else format(mask, out);
}

// sf 0 = unknown: publish rather than lose the packet.
inline bool allows(uint16_t route, uint8_t sf) {
  return route == kAll || sf == 0 || (sf <= kMaxSF && (route & (1u << sf)) != 0);
}

// Packet::_sf for a packet received on `rx_sf` (0 = the radio did not tell).
inline uint8_t packetSF(uint8_t rx_sf, uint8_t main_sf) {
  return rx_sf < kMinSF || rx_sf > kMaxSF ? kUnknownSF : rx_sf == main_sf ? 0 : rx_sf;
}

// The SF to send on. An own answer to a packet of unknown SF takes the main one.
inline uint8_t sendSF(uint8_t packet_sf, uint8_t main_sf) {
  return packet_sf < kMinSF || packet_sf > kMaxSF ? main_sf : packet_sf;
}

// The coding rate this node sends with on an extra SF (`set extra.cr 8:8,9:6`).
// Receiving needs no setting: every packet tells its coding rate in its header.
// A table has one entry per SF, 5 to 12: 5..8 for 4/5..4/8, 0 = like the main SF.
static const size_t kCrCount = 8;
static const size_t kCrTextSize = 40;      // "5:8,6:8,7:8,8:8,9:8,10:8,11:8,12:8" plus the terminator

inline uint8_t crFor(const uint8_t* table, uint8_t sf, uint8_t main_cr) {
  if (sf < kMinSF || sf > kMaxSF) return main_cr;
  const uint8_t cr = table[sf - kMinSF];
  return cr >= 5 && cr <= 8 ? cr : main_cr;
}

// Accepts "", "off" or a list such as "8:8, 9:6". "8:0" means like the main SF.
inline bool parseCr(const char* text, uint8_t* table_out) {
  if (text == nullptr || table_out == nullptr) return false;
  uint8_t table[kCrCount] = {0};
  while (*text == ' ') text++;
  if (*text != '\0' && strcmp(text, "off") != 0) {
    for (;;) {
      while (*text == ' ') text++;
      if (*text < '0' || *text > '9') return false;
      unsigned sf = 0;
      while (*text >= '0' && *text <= '9') {
        sf = sf * 10u + static_cast<unsigned>(*text++ - '0');
        if (sf > kMaxSF) return false;
      }
      if (sf < kMinSF || *text++ != ':') return false;
      const char cr = *text++;
      if (cr != '0' && (cr < '5' || cr > '8')) return false;
      table[sf - kMinSF] = static_cast<uint8_t>(cr - '0');
      while (*text == ' ') text++;
      if (*text == '\0') break;
      if (*text++ != ',') return false;
    }
  }
  memcpy(table_out, table, kCrCount);
  return true;
}

// Writes "off" or an ascending list. `out` must hold kCrTextSize bytes.
inline void formatCr(const uint8_t* table, char* out) {
  size_t pos = 0;
  for (uint8_t sf = kMinSF; sf <= kMaxSF; ++sf) {
    const uint8_t cr = table[sf - kMinSF];
    if (cr < 5 || cr > 8) continue;
    if (pos > 0) out[pos++] = ',';
    if (sf >= 10) out[pos++] = '1';
    out[pos++] = static_cast<char>('0' + sf % 10);
    out[pos++] = ':';
    out[pos++] = static_cast<char>('0' + cr);
  }
  if (pos == 0) strcpy(out, "off");
  else out[pos] = '\0';
}

// LoRa time on air in ms (explicit header, CRC on). cr = 5..8, bw in kHz.
inline uint32_t airtimeMs(uint8_t sf, float bw, uint8_t cr, uint16_t preamble, uint16_t len) {
  if (sf < 5 || sf > 12 || bw <= 0) return 0;
  float sym = (float)(1UL << sf) / bw;
  int de = sym >= 16.0f ? 1 : 0;                // low data rate optimisation
  int bits = 8 * len + 16 - 4 * sf + 20 + (sf >= 7 ? 8 : 0);
  int per = 4 * (sf - 2 * de);
  int blocks = bits > 0 ? (bits + per - 1) / per : 0;
  return (uint32_t)((preamble + (sf >= 7 ? 4.25f : 6.25f) + 8 + blocks * cr) * sym + 0.5f);
}

}  // namespace MultiSF
