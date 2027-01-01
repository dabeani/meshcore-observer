#pragma once

#include <RadioLib.h>
#include "MeshCore.h"
#include "helpers/RxCheck.h"
#include "helpers/RxFail.h"

class CustomLR2021 : public LR2021 {
  uint32_t _preambleMillis = 66;
  uint32_t _maxPayloadMillis = 3934;
  uint32_t _activityAt = 0;
  bool _headerSeen = false;
  // last applied gain level per RX path, mirroring RadioLib's gainModeLf/gainModeHf defaults
  uint8_t _rx_gain_lf = RADIOLIB_LR2021_RX_BOOST_LF;
  uint8_t _rx_gain_hf = RADIOLIB_LR2021_RX_BOOST_HF;

  public:
    CustomLR2021(Module *mod) : LR2021(mod) { irqDioNum = LR2021_IRQ_DIO; }

    bool std_init(SPIClass* spi = NULL)
    {
      
  #ifdef LR2021_TCXO_VOLTAGE
      float tcxo = LR2021_TCXO_VOLTAGE;
  #else
      float tcxo = 1.6f;
  #endif

  #ifdef LORA_CR
      uint8_t cr = LORA_CR;
  #else
      uint8_t cr = 5;
  #endif

  #if defined(P_LORA_SCLK)
    #ifdef NRF52_PLATFORM
      if (spi) { spi->setPins(P_LORA_MISO, P_LORA_SCLK, P_LORA_MOSI); spi->begin(); }
    #elif defined(RP2040_PLATFORM)
      if (spi) {
        spi->setMISO(P_LORA_MISO);
        //spi->setCS(P_LORA_NSS); // Setting CS results in freeze
        spi->setSCK(P_LORA_SCLK);
        spi->setMOSI(P_LORA_MOSI);
        spi->begin();
      }
    #else
      if (spi) spi->begin(P_LORA_SCLK, P_LORA_MISO, P_LORA_MOSI);
    #endif
  #endif
      int status = begin(LORA_FREQ, LORA_BW, LORA_SF, cr, RADIOLIB_LR2021_LORA_SYNC_WORD_PRIVATE, LORA_TX_POWER, 16, tcxo);
      // if radio init fails with -707/-706, try again with tcxo voltage set to 0.0f
      if (status == RADIOLIB_ERR_SPI_CMD_FAILED || status == RADIOLIB_ERR_SPI_CMD_INVALID) {
        tcxo = 0.0f;
        status = begin(LORA_FREQ, LORA_BW, LORA_SF, cr, RADIOLIB_LR2021_LORA_SYNC_WORD_PRIVATE, LORA_TX_POWER, 16, tcxo);
      }
      if (status != RADIOLIB_ERR_NONE) {
        Serial.print("ERROR: radio init failed: ");
        Serial.println(status);
        return false;  // fail
      }
    
      setCRC(2);
      explicitHeader();

      
    #ifdef LR2021_RX_BOOSTED_GAIN
      setRxBoostedGainMode(LR2021_RX_BOOSTED_GAIN);
    #endif

      return true;  // success
    }
    
    // Channel activity detection on the SF that is set, for 2 symbols. RadioLib's scanChannel()
    // waits for the chip without a time limit; this gives up and returns an error.
    int16_t scanOnce(uint8_t det_peak) {
      ChannelScanConfig_t cfg = {};
      cfg.cad.symNum = 2;
      cfg.cad.detPeak = det_peak;
      cfg.cad.detMin = cfg.cad.exitMode = RADIOLIB_LR2021_CAD_PARAM_DEFAULT;
      cfg.cad.irqFlags = RADIOLIB_IRQ_CAD_DEFAULT_FLAGS;
      cfg.cad.irqMask = RADIOLIB_IRQ_CAD_DEFAULT_MASK;
      int16_t status = startChannelScan(cfg);
      if (status != RADIOLIB_ERR_NONE) return status;
      const uint32_t limit = 10 + (uint32_t)(4.0f * (float)(1UL << spreadingFactor) / bandwidthKhz);   // twice as long as needed
      for (const uint32_t began = millis(); !mod->hal->digitalRead(mod->getIrq()); mod->hal->yield()) {
        if (millis() - began > limit) return RADIOLIB_ERR_RX_TIMEOUT;
      }
      return getChannelScanResult();
    }

    // for the wrapper's peek(): the receive path of the other band, with the gain set for it
    int16_t rxPath(bool high) { return setRxPath(high ? RADIOLIB_LR2021_RX_PATH_HF : RADIOLIB_LR2021_RX_PATH_LF, high ? _rx_gain_hf : _rx_gain_lf); }
    void rfSwitchToRx() { mod->setRfSwitchState(Module::MODE_RX); }   // for the wrapper's peek()
    float getFreqMHz() const { return freqMHz; }
    float getBandwidthKhz() const { return bandwidthKhz; }
    uint8_t getCodingRateDenom() const { return codingRate + 4; }   // 5..8

    bool isHighFreqPath() const { return freqMHz > RADIOLIB_LR2021_LF_CUTOFF_FREQ; }

    int16_t setRxBoostedGainMode(uint8_t level) {
      uint8_t& applied = isHighFreqPath() ? _rx_gain_hf : _rx_gain_lf;
      int16_t status = LR2021::setRxBoostedGainMode(level);
      if (status == RADIOLIB_ERR_NONE) {
        applied = level;
      } else {
        // RadioLib caches the level before sending it; restore it so the next startReceive keeps the old gain
        LR2021::setRxBoostedGainMode(applied);
      }
      return status;
    }

    bool getRxBoostedGainMode() const { return (isHighFreqPath() ? _rx_gain_hf : _rx_gain_lf) != 0; }

    // LOCAL ADDITION: see helpers/RxCheck.h
    RxCheck rxCheck;
    RxFail::Kind failKind = RxFail::DAMAGED;    // of the last packet, if readData() returned an error
    int16_t readPacketStatus(uint8_t* b, size_t n) { return SPIcommand(RADIOLIB_LR2021_CMD_GET_LORA_PACKET_STATUS, false, b, n); }
    // LOCAL ADDITION: see helpers/ChipInsight.h
    int16_t readRxCounters(uint8_t* b, size_t n) { return SPIcommand(RADIOLIB_LR2021_CMD_GET_LORA_RX_STATS, false, b, n); }
    int16_t readTempRaw(uint8_t b[2]) {   // sensor on the chip, raw, 13 bits
      uint8_t req[] = { (uint8_t)(RADIOLIB_LR2021_TEMP_SOURCE_VBE | RADIOLIB_LR2021_TEMP_FORMAT_RAW | (13 - RADIOLIB_LR2021_MEAS_RESOLUTION_OFFSET)) };
      return SPIcommand(RADIOLIB_LR2021_CMD_GET_TEMP, false, b, 2, req, sizeof(req));
    }
    void emptyRxFifo() {
      uint16_t held = 0;
      if (getRxFifoLevel(&held) == RADIOLIB_ERR_NONE) rxCheck.started(held);
      clearRxFifo();
    }
    int16_t readData(uint8_t* data, size_t len) override {
      const uint32_t irq = getIrqStatus();
      const size_t length = getPacketLength();
      uint16_t held = 0;
      failKind = RxFail::REJECTED;
      if (!(irq & RADIOLIB_LR2021_IRQ_LORA_HEADER_VALID) || (irq & RADIOLIB_LR2021_IRQ_CRC_ERROR)) {
        if (irq & RADIOLIB_LR2021_IRQ_CRC_ERROR) failKind = RxFail::DAMAGED;
        else if (getRxFifoLevel(&held) == RADIOLIB_ERR_NONE && held < length) { failKind = RxFail::EMPTY; rxCheck.emptied(); }
        else rxCheck.rejected();
        rxCheck.ended();
        return LR2021::readData(data, len);     // reports the error itself
      }
      if (getRxFifoLevel(&held) == RADIOLIB_ERR_NONE && !rxCheck.complete(held, length)) {
        clearRxFifo();
        clearIrqState(RADIOLIB_LR2021_IRQ_ALL);
        failKind = RxFail::EMPTY;
        rxCheck.emptied(); rxCheck.ended();
        return RADIOLIB_ERR_LORA_HEADER_DAMAGED;
      }
      rxCheck.ended();
      int16_t status = LR2021::readData(data, len);
      if (status == RADIOLIB_ERR_NONE) rxCheck.content(data, len < length ? len : length);
      return status;
    }

    int16_t startReceive() override {
      rxCheck.ended();
      emptyRxFifo();
      // include the PREAMBLE_DETECTED irq bit in reported flags
      return LR2021::startReceive(RADIOLIB_LR2021_RX_TIMEOUT_INF, RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED), RADIOLIB_IRQ_RX_DEFAULT_MASK, 0);
    }

    bool isReceiving() {
      uint32_t irq = getIrqStatus();
      bool preamble = irq & RADIOLIB_LR2021_IRQ_PREAMBLE_DETECTED;  // bit 5
      bool header   = irq & RADIOLIB_LR2021_IRQ_LORA_HEADER_VALID;  // bit 6
      bool hdrErr   = irq & RADIOLIB_LR2021_IRQ_LORA_HDR_CRC_ERROR; // bit 9
      uint32_t now  = millis();
      if (hdrErr) {
        // LOCAL ADDITION (same direction as upstream's draft PR #3512): a header error is often
        // left over from an earlier false start (about 34 a minute at a busy site). If a
        // packet's header has been read since, its "header valid" flag must stay: without it
        // readData() drops the packet although the chip found no fault. Measured on a
        // Wio-LR2021 on 2026-12-31: 22 of 22 "rejected" receptions in 25 minutes followed
        // such a clearing, about 2.5 % of the good ones. See RxCheck.h, `get rx.wipe`.
        rxCheck.wipe(header);
        if (header) {
          clearIrqFlags(RADIOLIB_LR2021_IRQ_LORA_HDR_CRC_ERROR);
        } else {
          clearIrqFlags(RADIOLIB_LR2021_IRQ_PREAMBLE_DETECTED | RADIOLIB_LR2021_IRQ_LORA_HEADER_VALID | RADIOLIB_LR2021_IRQ_LORA_HDR_CRC_ERROR);
          _activityAt = 0;
          _headerSeen = false;
          return false;
        }
      }
      if (!header && _headerSeen) {
        // something cleared the header flag, reset our state.
        _activityAt = 0; _headerSeen = false;
        return false;
      }

      if (header) {
        if (!_headerSeen) { _headerSeen = true; _activityAt = now; };
        if (now - _activityAt > _maxPayloadMillis) {
          MESH_DEBUG_PRINTLN("Clearing header IRQ after %ums", _maxPayloadMillis);
          clearIrqFlags(RADIOLIB_LR2021_IRQ_PREAMBLE_DETECTED | RADIOLIB_LR2021_IRQ_LORA_HEADER_VALID | RADIOLIB_LR2021_IRQ_LORA_HDR_CRC_ERROR);
          _activityAt = 0; _headerSeen = false;
          return false;
        }
        return true;
      }
      if (preamble) {
        if (_activityAt == 0) _activityAt = now;
        if (now - _activityAt > _preambleMillis) {
          clearIrqFlags(RADIOLIB_LR2021_IRQ_PREAMBLE_DETECTED);
          _activityAt = 0;
          MESH_DEBUG_PRINTLN("Clearing preamble IRQ after %ums", _preambleMillis);
          return false;
        }
        return true;
      }
      _activityAt = 0; _headerSeen = false;
      return false;
    }
    
    void setPreambleMillis(uint32_t preambleMillis) {
      _preambleMillis = preambleMillis;
      MESH_DEBUG_PRINTLN("Set _preambleMillis=%u", _preambleMillis);
    }
    void setMaxPayloadMillis(uint32_t payloadMillis) {
      _maxPayloadMillis = payloadMillis;
      MESH_DEBUG_PRINTLN("Set _maxPayloadMillis=%u", _maxPayloadMillis);
    }


    uint8_t getSpreadingFactor() const { return spreadingFactor; }
};