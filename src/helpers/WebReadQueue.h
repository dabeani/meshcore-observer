#pragma once

#include <stdint.h>
#include <string.h>

// The web page runs commands through one slot shared by all clients (WebConfigBatch.h): while
// one client's command runs or its result waits to be fetched, the others get "busy". Most
// commands a page sends only read something. Those go through this small queue instead: each
// client's reads wait in line and nobody is refused. Commands that change something stay on the
// guarded path of the slot.
//
// A result is kept after it was fetched, so a client that lost the answer can ask again. When
// the queue is full, the oldest fetched result makes room, then the oldest unfetched one older
// than kKeepMs. Not thread safe: the caller locks.
struct WebReadQueue {
  static const int kSlots = 8;
  static const uint32_t kKeepMs = 5000;
  enum State : uint8_t { FREE = 0, WAITING = 1, DONE = 2, FETCHED = 3 };
  enum Post { QUEUED = 0, KNOWN = 1, FULL = 2, REFUSED = 3 };

  struct Entry {
    char reqid[24];
    char cmd[64];
    char reply[160];
    uint8_t state;
    uint32_t at;        // posted, then finished
    uint32_t order;     // of posting
  };
  Entry e[kSlots] = {};
  uint32_t posted = 0;

  // Only what reads: "get ..." and the "stats-..." read-outs.
  static bool readOnly(const char* cmd) {
    return strncmp(cmd, "get ", 4) == 0 || strncmp(cmd, "stats-", 6) == 0;
  }

  Entry* find(const char* reqid) {
    for (Entry& x : e) if (x.state != FREE && strcmp(x.reqid, reqid) == 0) return &x;
    return NULL;
  }

  Post post(const char* reqid, const char* cmd, uint32_t now) {
    if (!readOnly(cmd) || strlen(cmd) >= sizeof(e[0].cmd) || !reqid[0] || strlen(reqid) >= sizeof(e[0].reqid)) return REFUSED;
    if (find(reqid)) return KNOWN;
    Entry* to = NULL;
    for (Entry& x : e) if (x.state == FREE) { to = &x; break; }
    if (!to) for (Entry& x : e) if (x.state == FETCHED && (!to || x.order < to->order)) to = &x;
    if (!to) for (Entry& x : e) if (x.state == DONE && (uint32_t)(now - x.at) >= kKeepMs && (!to || x.order < to->order)) to = &x;
    if (!to) return FULL;
    strcpy(to->reqid, reqid); strcpy(to->cmd, cmd);
    to->reply[0] = 0; to->state = WAITING; to->at = now; to->order = posted++;
    return QUEUED;
  }

  // The one that waited longest, or NULL. The caller runs it into reply and calls done().
  Entry* next() {
    Entry* n = NULL;
    for (Entry& x : e) if (x.state == WAITING && (!n || (int32_t)(x.order - n->order) < 0)) n = &x;
    return n;
  }
  void done(Entry* x, uint32_t now) { x->state = DONE; x->at = now; }

  // FREE = not known, WAITING, or DONE with the reply in *reply.
  State result(const char* reqid, const char** reply) {
    Entry* x = find(reqid);
    if (!x) return FREE;
    if (x->state == WAITING) return WAITING;
    x->state = FETCHED;
    *reply = x->reply;
    return DONE;
  }

  void clear() { for (Entry& x : e) x.state = FREE; }
};
