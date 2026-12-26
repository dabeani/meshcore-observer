#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <helpers/ESP32Board.h>

#define EXP_PIN(n) ((uint8_t)(IO_EXPANDER + (n)))

class WioLR2021DevKitBoard : public ESP32Board {
  static void expOut(uint8_t n, uint8_t level) {   // level first, then direction: no glitch
    digitalWrite(EXP_PIN(n), level);
    pinMode(EXP_PIN(n), OUTPUT);
  }

public:
  void begin() {
    ESP32Board::begin();   // starts Wire on GPIO47/48, needed before any expander access

    expOut(6, HIGH);       // P06 user LED off (lit when LOW)
    expOut(8, HIGH);       // P10 battery divider on
    expOut(11, HIGH);      // P13 LR2021 reset released
    expOut(5, LOW);        // P05 OLED reset held
    expOut(3, HIGH);       // P03 OLED power on
    delay(10);
    digitalWrite(EXP_PIN(5), HIGH);
    delay(10);
  }

  const char* getManufacturerName() const override { return "Wio-LR2021 Dev Kit"; }
};
