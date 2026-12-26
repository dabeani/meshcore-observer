#pragma once

// Web portal logins (LOCAL ADDITION, not in upstream): several clients can be signed
// in at once. When the table is full, the one idle for the longest time makes room.
// Not thread-safe: callers hold their own lock. Host-tested in test/test_web_sessions.

#include <stdint.h>
#include <string.h>

class WebSessions {
public:
  static const int kMax = 8;
  static const int kTokenLen = 32;      // hex characters

  void clear() { memset(_s, 0, sizeof(_s)); }

  void add(const char* token, uint32_t now, uint32_t ttl) {
    Session* slot = &_s[0];
    for (Session& s : _s) {
      if (!live(s, now, ttl)) { slot = &s; break; }
      if ((uint32_t)(now - s.last_seen) > (uint32_t)(now - slot->last_seen)) slot = &s;
    }
    memcpy(slot->token, token, kTokenLen);
    slot->token[kTokenLen] = 0;
    slot->last_seen = now;
  }

  // True if the token belongs to a live login; its idle time starts over.
  bool touch(const char* token, uint32_t now, uint32_t ttl) {
    Session* found = find(token);
    if (!found || !live(*found, now, ttl)) return false;
    found->last_seen = now;
    return true;
  }

  void remove(const char* token) {
    Session* found = find(token);
    if (found) memset(found, 0, sizeof(*found));
  }

private:
  struct Session { char token[kTokenLen + 1]; uint32_t last_seen; };
  Session _s[kMax] = {};

  static bool live(const Session& s, uint32_t now, uint32_t ttl) {
    return s.token[0] && (uint32_t)(now - s.last_seen) <= ttl;
  }

  // Compares every entry in full, so the time taken says nothing about a token.
  Session* find(const char* token) {
    if (strlen(token) != (size_t)kTokenLen) return nullptr;
    Session* found = nullptr;
    for (Session& s : _s) {
      uint8_t diff = s.token[0] ? 0 : 1;
      for (int i = 0; i < kTokenLen; i++) diff |= (uint8_t)(s.token[i] ^ token[i]);
      if (!diff) found = &s;
    }
    return found;
  }
};
