#pragma once

#include <stdint.h>

// The web page runs commands through one slot: a client posts a batch, the main loop works it
// off, the client fetches the result. Without this, a second client that posted at that moment
// took over the finished slot before the first had fetched its result, and the first got
// "404 unknown request". With two clients sending at once, 42 of 60 commands ended that way.
//
// A finished batch is therefore kept for its owner until the result was fetched, but for
// kHoldMs at most, so a client that went away cannot block the others. Meanwhile another
// client gets "409 busy": nothing of its request was carried out, so it can simply try again.
namespace WebConfigHold {

static const uint32_t kHoldMs = 3000;

static inline bool held(bool done, bool fetched, uint32_t now, uint32_t done_at) {
  return done && !fetched && (uint32_t)(now - done_at) < kHoldMs;
}

}
