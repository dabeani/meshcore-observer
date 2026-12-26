#pragma once

#include <helpers/ConfigSerializer.h>
#include <helpers/MQTTPrefsStorage.h>
#include <helpers/MultiSF.h>

// LOCAL ADDITION (not in upstream): stores MQTTPrefs::mqtt_slot_sf as its own
// "multi_sf" group in /mqtt.json, so upstream's slot groups stay untouched.
class MultiSFPrefsSerializer : public ConfigSerializer {
  MQTTPrefs* _prefs;
  int32_t _route[MQTT_PREFS_SLOT_COUNT];
  bool _seen[MQTT_PREFS_SLOT_COUNT] = {};
  static_assert(MQTT_PREFS_SLOT_COUNT == 6, "one key per slot below");
protected:
  void structure() override {
    defStrict("slot1", _route[0], _seen[0]);
    defStrict("slot2", _route[1], _seen[1]);
    defStrict("slot3", _route[2], _seen[2]);
    defStrict("slot4", _route[3], _seen[3]);
    defStrict("slot5", _route[4], _seen[4]);
    defStrict("slot6", _route[5], _seen[5]);
  }
public:
  explicit MultiSFPrefsSerializer(MQTTPrefs* prefs) : _prefs(prefs) {
    for (int i = 0; i < MQTT_PREFS_SLOT_COUNT; ++i) _route[i] = prefs->mqtt_slot_sf[i];
  }
  void apply(bool* repaired) {
    for (int i = 0; i < MQTT_PREFS_SLOT_COUNT; ++i) {
      if (_route[i] < 0 || _route[i] > 0xFFFF || !MultiSF::isValid(static_cast<uint16_t>(_route[i]))) {
        _route[i] = MultiSF::kAll;
        *repaired = true;
      }
      _prefs->mqtt_slot_sf[i] = static_cast<uint16_t>(_route[i]);
    }
  }
};
