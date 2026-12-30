#pragma once

#include "CustomSX1262.h"
#include "RadioLibWrappers.h"
#include "SX126xReset.h"

#ifndef USE_SX1262
#define USE_SX1262
#endif

class CustomSX1262Wrapper : public RadioLibWrapper {
public:
  CustomSX1262Wrapper(CustomSX1262& radio, mesh::MainBoard& board) : RadioLibWrapper(radio, board) { }

  void setParams(float freq, float bw, uint8_t sf, uint8_t cr) override {
    idle();  // standby while reconfiguring; the next recvRaw() restarts Rx
    ((CustomSX1262 *)_radio)->setFrequency(freq);
    ((CustomSX1262 *)_radio)->setSpreadingFactor(sf);
    ((CustomSX1262 *)_radio)->setBandwidth(bw);
    ((CustomSX1262 *)_radio)->setCodingRate(cr);
    updatePreamble(sf);
    PacketMillis pm = calcMaxPacketMillis(sf, bw, cr, preambleLengthForSF(sf));
    ((CustomSX1262 *)_radio)->setPreambleMillis(pm.preambleMillis);
    ((CustomSX1262 *)_radio)->setMaxPayloadMillis(pm.payloadMillis);
  }

  bool lastRxHadCRC() override {
    bool crc = true;
    ((CustomSX1262 *)_radio)->getLoRaRxHeaderInfo(NULL, &crc);
    return crc;
  }
  bool isReceivingPacket() override { 
    return ((CustomSX1262 *)_radio)->isReceiving();
  }
  float getCurrentRSSI() override {
    return ((CustomSX1262 *)_radio)->getRSSI(false);
  }
  float getLastRSSI() const override { return ((CustomSX1262 *)_radio)->getRSSI(); }
  float getLastSNR() const override { return ((CustomSX1262 *)_radio)->getSNR(); }

  float packetScore(float snr, int packet_len) override {
    int sf = ((CustomSX1262 *)_radio)->spreadingFactor;
    return packetScoreInt(snr, sf, packet_len);
  }
  uint8_t getSpreadingFactor() const override { return ((CustomSX1262 *)_radio)->spreadingFactor; }
  virtual void powerOff() override {
    ((CustomSX1262 *)_radio)->sleep(false);
  }

  bool supportsRxBoostedGain() const override { return true; }
  bool setRxBoostedGainMode(bool en) override {
    return ((CustomSX1262 *)_radio)->setRxBoostedGainMode(en) == RADIOLIB_ERR_NONE;
  }
  bool getRxBoostedGainMode() const override {
    return ((CustomSX1262 *)_radio)->getRxBoostedGainMode();
  }

  void doResetAGC() override { sx126xResetAGC((SX126x *)_radio, getRxBoostedGainMode()); ((CustomSX1262 *)_radio)->applyAgcLockupFix(); }

#ifdef WITH_STATISTICS   // LOCAL ADDITION, see helpers/RxTiming.h
  uint8_t rxFlags() override {
    const uint32_t irq = ((CustomSX1262 *)_radio)->getIrqFlags();
    return (irq & RADIOLIB_SX126X_IRQ_HEADER_VALID ? RX_HEADER : 0) | (irq & RADIOLIB_SX126X_IRQ_HEADER_ERR ? RX_HEADER_FAILED : 0);
  }
  int recvRaw(uint8_t* bytes, int sz) override {
    return timed(RadioLibWrapper::recvRaw(bytes, sz), getSpreadingFactor(), ((CustomSX1262 *)_radio)->bandwidthKhz);
  }
  void failed(int err, int len) override {
    noteFail(err == RADIOLIB_ERR_CRC_MISMATCH ? RxFail::DAMAGED : RxFail::REJECTED, getSpreadingFactor(), ((CustomSX1262 *)_radio)->bandwidthKhz, len);
  }
  uint32_t getRxAirtimeFor(int len_bytes) override {
    const uint8_t sf = getSpreadingFactor(), cr = rxCR();
    return cr ? MultiSF::airtimeMs(sf, ((CustomSX1262 *)_radio)->bandwidthKhz, cr, preambleLengthForSF(sf), len_bytes)
              : getEstAirtimeFor(len_bytes);
  }
#endif

  bool tuning(Tuning& t) const override {
    auto r = (CustomSX1262 *)_radio;
    t = tuningOf(r->freqMHz, r->bandwidthKhz, r->spreadingFactor);
    return true;
  }

  bool peek(uint32_t first_hz, uint32_t step_hz, int n, int8_t* dbm, uint32_t settle_us) override {
    auto r = (CustomSX1262 *)_radio;
    auto tune = [&](uint32_t hz) {
      int16_t status = r->standby(RADIOLIB_SX126X_STANDBY_XOSC, false);
      if (status == RADIOLIB_ERR_NONE) status = r->setRfFrequency((uint32_t)(((uint64_t)hz << 25) / 32000000UL));
      if (status == RADIOLIB_ERR_NONE) status = r->clearIrqStatus();
      r->mod->setRfSwitchState(Module::MODE_RX);
      if (status == RADIOLIB_ERR_NONE) status = r->setRx(RADIOLIB_SX126X_RX_TIMEOUT_INF);
      return status == RADIOLIB_ERR_NONE;
    };
    // Until its filters have settled, about 2 ms, the chip reports -127.5 dBm.
    auto level = [&]() {
      float v = -127.5f;
      for (const uint32_t began = micros(); v < -127.0f && micros() - began < 5000;) {
        delayMicroseconds(50);
        v = r->getRSSI(false);
      }
      delayMicroseconds(settle_us);
      return r->getRSSI(false);
    };
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
      ok = tune(first_hz + (uint32_t)i * step_hz);
      dbm[i] = ok ? toDbm(level()) : -127;
    }
    if (!tune((uint32_t)((double)r->freqMHz * 1e6 + 0.5))) {
      r->setFrequency(r->freqMHz);
      RadioLibWrapper::idle();   // the next loop starts receiving anew
      return false;
    }
    level();                     // the noise floor is measured from the same values
    return ok;
  }
};
