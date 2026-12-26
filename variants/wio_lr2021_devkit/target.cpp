#include <Arduino.h>
#include "target.h"

WioLR2021DevKitBoard board;

static SPIClass spi;
RADIO_CLASS radio = new Module(P_LORA_NSS, P_LORA_DIO_1, P_LORA_RESET, P_LORA_BUSY, spi);
WRAPPER_CLASS radio_driver(radio, board);

ESP32RTCClock fallback_clock;
AutoDiscoverRTCClock rtc_clock(fallback_clock);
EnvironmentSensorManager sensors;

#ifdef DISPLAY_CLASS
  DISPLAY_CLASS display;
  MomentaryButton user_btn(PIN_USER_BTN, 1000, false, false);   // pressed = HIGH, no internal pull
  UITask ui_task(&board, &display);
#endif

// No RF switch table: the module connects both antenna ports straight to the chip.
bool radio_init() {
  fallback_clock.begin();
  rtc_clock.begin(Wire);
  bool ok = radio.std_init(&spi);
  Serial.printf("[LR2021] init ok=%d tcxo=%.1fV\n", ok ? 1 : 0, (double)radio.tcxoVoltage);
  return ok;
}

mesh::LocalIdentity radio_new_identity() {
  RadioNoiseListener rng(radio);
  return mesh::LocalIdentity(&rng);
}
