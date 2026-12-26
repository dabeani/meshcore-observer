#pragma once

#include <new>
#include <helpers/MultiSF.h>
#include <helpers/SimpleMeshTables.h>

// LOCAL ADDITION (not in upstream): the "already seen" filter for Multi SF nodes.
//
// Every SF is a mesh of its own, so each gets an unchanged upstream filter to itself:
// a packet seen on one SF is still repeated on another, once, and a busy SF cannot
// push the packets of a quiet one out of the memory. About 1.3 KB per SF.
//
// It is itself the filter of the main SF, so upstream code that casts getTables() to
// SimpleMeshTables stays valid; such code only misses the counts of the extra SFs.
//
// Pure logic, host-tested in test/test_multi_sf.
class MultiSFMeshTables : public SimpleMeshTables {
  static const int kExtra = 4;    // three extra SFs at most, and MultiSF::kUnknownSF

  SimpleMeshTables _extra[kExtra];
  uint8_t _sf[kExtra] = {0};      // the SF each one serves, 0 = free
  uint32_t _used[kExtra] = {0}, _tick = 0;

  SimpleMeshTables* find(uint8_t sf) {
    for (int i = 0; i < kExtra; i++) {
      if (_sf[i] == sf) { _used[i] = ++_tick; return &_extra[i]; }
    }
    return nullptr;
  }

  // After extra.sf was changed, a new SF takes the filter that was idle the longest.
  SimpleMeshTables* add(uint8_t sf) {
    int k = 0;
    for (int i = 1; i < kExtra; i++) if (_used[i] < _used[k]) k = i;
    new (&_extra[k]) SimpleMeshTables();   // in place: 1.3 KB would be a lot for the stack
    _sf[k] = sf;
    _used[k] = ++_tick;
    return &_extra[k];
  }

public:
  bool wasSeen(const mesh::Packet* packet) override {
    if (packet->_sf == 0) return SimpleMeshTables::wasSeen(packet);
    SimpleMeshTables* t = find(packet->_sf);
    return t && t->wasSeen(packet);
  }
  void markSeen(const mesh::Packet* packet) override {
    if (packet->_sf == 0) return SimpleMeshTables::markSeen(packet);
    SimpleMeshTables* t = find(packet->_sf);
    (t ? t : add(packet->_sf))->markSeen(packet);
  }
  void clear(const mesh::Packet* packet) override {
    if (packet->_sf == 0) return SimpleMeshTables::clear(packet);
    if (SimpleMeshTables* t = find(packet->_sf)) t->clear(packet);
  }

  uint32_t getNumDirectDups() const {
    uint32_t n = SimpleMeshTables::getNumDirectDups();
    for (const SimpleMeshTables& t : _extra) n += t.getNumDirectDups();
    return n;
  }
  uint32_t getNumFloodDups() const {
    uint32_t n = SimpleMeshTables::getNumFloodDups();
    for (const SimpleMeshTables& t : _extra) n += t.getNumFloodDups();
    return n;
  }
  void resetStats() {
    SimpleMeshTables::resetStats();
    for (SimpleMeshTables& t : _extra) t.resetStats();
  }
};

#ifdef WITH_MULTI_SF
using NodeMeshTables = MultiSFMeshTables;
#else
using NodeMeshTables = SimpleMeshTables;
#endif
