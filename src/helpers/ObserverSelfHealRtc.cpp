#if defined(ESP_PLATFORM) && defined(WITH_MQTT_BRIDGE)

#include <Arduino.h>
#include <esp_attr.h>
#include "ObserverSelfHealRtc.h"

// Survives esp_restart(); a power-on leaves garbage that rtcValid() rejects.
static RTC_NOINIT_ATTR MQTTSelfHealPolicy::RtcRecord s_selfheal_rtc;

namespace ObserverSelfHealRtc {

MQTTSelfHealPolicy::RtcRecord load() { return s_selfheal_rtc; }

void store(const MQTTSelfHealPolicy::RtcRecord& rec) { s_selfheal_rtc = rec; }

}  // namespace ObserverSelfHealRtc

#elif defined(WITH_MQTT_BRIDGE)

#include "ObserverSelfHealRtc.h"

// nRF52 Ethernet observer: no RTC no-init memory, so the record lives for one
// boot only. None of the self-heal causes can fire on that bridge (no stop
// handshake, no client quarantine, no NTP evidence), so nothing is lost.
static MQTTSelfHealPolicy::RtcRecord s_selfheal_rtc = {};

namespace ObserverSelfHealRtc {

MQTTSelfHealPolicy::RtcRecord load() { return s_selfheal_rtc; }

void store(const MQTTSelfHealPolicy::RtcRecord& rec) { s_selfheal_rtc = rec; }

}  // namespace ObserverSelfHealRtc

#endif
