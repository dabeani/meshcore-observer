#pragma once

#include "helpers/ChipInsight.h"
#include "CustomLR2021.h"
#include "RadioLibWrappers.h"
#include "helpers/CadGuard.h"
#include "helpers/MultiSF.h"

#ifndef USE_LR2021
#define USE_LR2021
#endif

#ifndef LR2021_RX_BOOST_LEVEL
#define LR2021_RX_BOOST_LEVEL 7
#endif

class CustomLR2021Wrapper : public RadioLibWrapper {
public:
  CustomLR2021Wrapper(CustomLR2021& radio, mesh::MainBoard& board) : RadioLibWrapper(radio, board) { }

  void setParams(float freq, float bw, uint8_t sf, uint8_t cr) override {
    auto r = (CustomLR2021 *)_radio;
    _mainCR = 0;
    _mainSF = _nextTxSF = 0;   // cuts off a transmission on another SF; do not return to the old main SF
    // LR2021 only accepts RF/modulation config commands while in STANDBY mode.
    // Re-configuring while in continuous RX gets silently rejected (-706),
    // which broke hot frequency changes over BLE.
    int16_t status = r->standby();
    if (status != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: standby() -> %d", status); }
    if ((status = r->setFrequency(freq)) != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: setFrequency() -> %d", status); }
    if ((status = r->setSpreadingFactor(sf)) != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: setSpreadingFactor() -> %d", status); }
    if ((status = r->setBandwidth(bw)) != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: setBandwidth() -> %d", status); }
    if ((status = r->setCodingRate(cr)) != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: setCodingRate() -> %d", status); }
    updatePreamble(sf);
    // internal idle() sets STATE_IDLE, which triggers a startReceive() on the next loop
    status = applySideDetectorConfig();
    if (status != RADIOLIB_ERR_NONE) { MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: applySideDetectorConfig() -> %d", status); }
    PacketMillis pm = calcMaxPacketMillis(sf, bw, cr, preambleLengthForSF(sf));
    r->setPreambleMillis(pm.preambleMillis);      // pure in-memory setters, no standby needed
    r->setMaxPayloadMillis(pm.payloadMillis);
    allowForExtraSFs();
  }

  // A packet on an extra SF lasts longer. With the main SF's times, isReceivingPacket()
  // gives it up halfway through its preamble, and the node may send into it.
  void allowForExtraSFs() {
    auto r = (CustomLR2021 *)_radio;
    const uint8_t main = getSpreadingFactor();
    PacketMillis longest = calcMaxPacketMillis(main, r->getBandwidthKhz(), r->getCodingRateDenom(), preambleLengthForSF(main));
    const uint8_t cr = r->getCodingRateDenom();   // the longest packet is allowed for in calcMaxPacketMillis()
    const uint32_t payload = longest.payloadMillis, air = getEstAirtimeOnSF(main, MAX_TRANS_UNIT, cr);
    for (size_t i = 0; i < _numSideDet; i++) {
      const uint8_t sf = _sideDet[i].sf;
      const uint32_t pre = (preambleLengthForSF(sf) + 13) * ((uint32_t)1000 << sf) / (uint32_t)(r->getBandwidthKhz() * 1000) + 1;
      const uint32_t pay = (uint32_t)((uint64_t)payload * getEstAirtimeOnSF(sf, MAX_TRANS_UNIT, cr) / (air ? air : 1));
      if (pre > longest.preambleMillis) longest.preambleMillis = pre;
      if (pay > longest.payloadMillis) longest.payloadMillis = pay;
    }
    r->setPreambleMillis(longest.preambleMillis);
    r->setMaxPayloadMillis(longest.payloadMillis);
  }

  bool configSideDetectors(const uint8_t* sideDetSFs, uint8_t num, float bw) override {
    LR2021LoRaSideDetector_t tmp[3];
    uint8_t sf = getSpreadingFactor();

    if (sf >= 10 && num > 1) { return false; }  // only 1 side detector allowed when primary SF >= 10
    for (int i = 0; i < num; i++) {
      if (sideDetSFs[i] > 12 || sideDetSFs[i] < 5) { return false; }  // must be valid SF
      if (sideDetSFs[i] <= sf) { return false; }  // must be < primary SF
      if (sideDetSFs[i] > sf + 4) { return false; }  // span must not be > 4

      tmp[i].sf = sideDetSFs[i];
      float tSym = calcTsym(tmp[i].sf, bw);
      if (tSym >= 16.0f) {
        tmp[i].ldro = true;
      } else {
        tmp[i].ldro = false; 
      }
      tmp[i].invertIQ = false;
      tmp[i].syncWord = 0x12;
    }
    int16_t status = ((CustomLR2021 *)_radio)->setSideDetector(tmp, num);
    RadioLibWrapper::idle(); // trigger startReceive()
    MESH_DEBUG_PRINTLN("setSideDetector() returned %d", status);

    if (status == RADIOLIB_ERR_NONE) {
      for (int i = 0; i < num; i++) { _sideDet[i] = tmp[i]; }
      _numSideDet = num;
      allowForExtraSFs();
    } else {
      return false;
    }
    
    return true;
  }

  // SF of the last received packet: the main SF, or the side detector's. 0 = unknown.
  uint8_t getLastRxSF() const { return _rxSF; }

#ifdef WITH_STATISTICS
  uint8_t rxFlags() override {
    const uint32_t irq = ((CustomLR2021 *)_radio)->getIrqStatus();
    // Once the chip's own counter is read (ChipInsight.h), header errors are no longer counted by polling the flag.
    return (irq & RADIOLIB_LR2021_IRQ_LORA_HEADER_VALID ? RX_HEADER : 0) | (!chipCounters.reads && (irq & RADIOLIB_LR2021_IRQ_LORA_HDR_CRC_ERROR) ? RX_HEADER_FAILED : 0);
  }
  void failed(int err, int len) override {
    auto r = (CustomLR2021 *)_radio;
    uint8_t b[10] = {0};
    const uint8_t sf = r->readPacketStatus(b, sizeof(b)) == RADIOLIB_ERR_NONE ? detectorSF(b[5]) : 0;
    const uint32_t us = chipPayloadMicros();
    rxTiming.exact(us);
    if (r->failKind == RxFail::REJECTED) r->rxCheck.rej_all++;
    if (r->failKind == RxFail::EMPTY) {         // kept for `get rx.empty`: what do they have in common?
      Empty& e = _empties[_nEmpties++ % 6];
      e.len = (uint16_t)len; e.sf = sf; e.gain = b[9]; e.snr4 = (int8_t)b[2]; e.ms_after_header = (uint16_t)(us / 1000 > 65535 ? 65535 : us / 1000);
      e.freq_hz = (int32_t)((uint32_t)b[6] << 24 | (uint32_t)b[7] << 16 | (uint32_t)b[8] << 8) >> 8;
    }
    noteFail(r->failKind, sf, r->getBandwidthKhz(), len);
  }
#endif

  int recvRaw(uint8_t* bytes, int sz) override {
    int len = RadioLibWrapper::recvRaw(bytes, sz);
    if (len > 0) { _rxSF = readRxSF(); statusBits.add(_rxStatus, bytes[0]); }   // at once: the chip keeps it for the latest packet only
#ifdef WITH_STATISTICS
    if (len > 0) {
      const uint32_t us = chipPayloadMicros();
      rxTiming.exact(us);
      crcFit.add(us, _rxSF, ((CustomLR2021 *)_radio)->getBandwidthKhz(), len, bytes[0]);
    }
    timed(len, _rxSF, ((CustomLR2021 *)_radio)->getBandwidthKhz());
#endif
    return len;
  }

  // LOCAL ADDITION: what the chip knows by itself, see helpers/ChipInsight.h. Reads only.
  ChipInsight::Counters chipCounters;
  ChipInsight::Sense chipSense;
  ChipInsight::Gain chipGain;
  ChipInsight::Clock chipClock;
  ChipInsight::StatusBits statusBits;
  ChipInsight::CrcFit crcFit;
  uint32_t chipStampsBad = 0;

  void loop() override {
    RadioLibWrapper::loop();
    if (getRadioState() != 1 /* STATE_RX */) return;
    auto r = (CustomLR2021 *)_radio;
    const uint32_t ms = millis();
    if (!_stampsSet) {     // slot 0: end of the header, slot 1: end of the packet
      _stampsSet = r->setTimestampSource(0, RADIOLIB_LR2021_TIMESTAMP_SOURCE_HEADER) == RADIOLIB_ERR_NONE
                && r->setTimestampSource(1, RADIOLIB_LR2021_TIMESTAMP_SOURCE_RX_DONE) == RADIOLIB_ERR_NONE;
    }
    if (_stampsSet && chipClock.due(ms)) {   // slot 2: end of the last transmission, see ChipInsight::Clock
      if (!_clockSet) _clockSet = r->setTimestampSource(2, RADIOLIB_LR2021_TIMESTAMP_SOURCE_TX_DONE) == RADIOLIB_ERR_NONE;
      uint32_t ago = 0;
      const uint32_t asked = micros();
      const bool ok = _clockSet && r->getTimestampValue(2, &ago) == RADIOLIB_ERR_NONE;
      chipClock.look(ok ? ago : 0, asked, micros() - asked, ms);
    }
    if (chipGain.due(ms)) {
      uint32_t reg = 0;
      if (r->readRegMem32(0xF30154, &reg, 1) == RADIOLIB_ERR_NONE) chipGain.look(reg, ms); else chipGain.skip(ms);
    }
    if ((uint32_t)(ms - _countersAt) >= 5000) {
      _countersAt = ms;
      uint8_t b[8] = {0};
      if (r->readRxCounters(b, sizeof(b)) == RADIOLIB_ERR_NONE) {
        const uint32_t fresh = chipCounters.update(b);
#ifdef WITH_STATISTICS
        rxFail.addUnread(fresh);
#endif
      }
    }
  }
  // The chip refuses these two while it receives: call in standby only.
  void readChipSense() {
    auto r = (CustomLR2021 *)_radio;
    const uint32_t ms = millis();
    if (!chipSense.due(ms)) return;
    uint8_t t[2] = {0}; uint16_t mv = 0;
    const bool ok = r->readTempRaw(t) == RADIOLIB_ERR_NONE && r->getVbat(13, &mv) == RADIOLIB_ERR_NONE;
    chipSense.set(ok ? ChipInsight::tempTenths(t[0], t[1]) : ChipInsight::kNone, mv, ms);
  }
  // From the end of the header to the end of the packet that has just ended, in us; 0 = unknown.
  uint32_t chipPayloadMicros() {
    if (!_stampsSet) return 0;
    auto r = (CustomLR2021 *)_radio;
    uint32_t ago[2] = {0, 0}, asked[2];
    bool ok = true;
    for (int i = 0; i < 2; i++) { asked[i] = micros(); ok = r->getTimestampValue(i, &ago[i]) == RADIOLIB_ERR_NONE && ok; }
    const uint32_t us = ok ? ChipInsight::payloadMicros(ago[0], ago[1], asked[0], asked[1]) : 0;
    if (!us) chipStampsBad++;
    return us;
  }
  struct Empty { uint16_t len, ms_after_header; int32_t freq_hz; int8_t snr4; uint8_t sf, gain; };
  Empty _empties[6] = {}; uint32_t _nEmpties = 0;
  // The latest receptions the chip ended without data, newest first: length, SNR, ms from the header's end to the reported end, frequency error, gain step.
  void formatEmpties(char* out, size_t size) const {
    size_t n = (size_t)snprintf(out, size, "%lu", (unsigned long)_nEmpties);
    for (uint32_t i = 0; i < 6 && i < _nEmpties && n < size; i++) {
      const Empty& e = _empties[(_nEmpties - 1 - i) % 6];
      n += snprintf(out + n, size - n, "%s SF%u %uB snr %d %ums %+ldHz g%u", i ? "," : ":", e.sf, e.len, e.snr4 / 4, e.ms_after_header, (long)e.freq_hz, e.gain);
    }
  }
  void formatChip(char* out, size_t size) {
    auto r = (CustomLR2021 *)_radio;
    uint8_t major = 0, minor = 0; uint16_t errors = 0;
    r->getVersion(&major, &minor); r->getErrors(&errors);
    chipSense.format(out, size, major, minor, errors, millis());
  }

  // Reads the packet status once. The coding rate in byte 0 is wrong
  // (see helpers/RxTiming.h). Of the 10 bytes RadioLib uses 6. Bytes 6 to 8 are the
  // sender's frequency error in Hz (datasheet rev. 2.2), byte 9 the gain step the receiver
  // had chosen, 1 to 13 (undocumented, https://github.com/beala/lr2021-re docs/agc-gain.md).
  uint8_t readRxSF() {
    uint8_t* b = _rxStatus;
    memset(_rxStatus, 0, sizeof(_rxStatus));
    _rxGain = 0; _rxFreqKnown = false;
    if (((CustomLR2021 *)_radio)->readPacketStatus(b, sizeof(_rxStatus)) != RADIOLIB_ERR_NONE) return 0;
    if (b[9] >= 1 && b[9] <= 13) {     // otherwise not a chip that reports it
      _rxGain = b[9];
      _rxFreqHz = (int32_t)((uint32_t)b[6] << 24 | (uint32_t)b[7] << 16 | (uint32_t)b[8] << 8) >> 8;
      _rxFreqKnown = true;
    }
    return detectorSF(b[5]);
  }
  uint8_t detectorSF(uint8_t b5) const {
    switch ((b5 >> 2) & 0x0F) {        // the detector that received it
      case 1: return getSpreadingFactor();
      case 2: return _numSideDet > 0 ? _sideDet[0].sf : 0;
      case 4: return _numSideDet > 1 ? _sideDet[1].sf : 0;
      case 8: return _numSideDet > 2 ? _sideDet[2].sf : 0;
      default: return 0;
    }
  }
  uint8_t getLastRxGain() const { return _rxGain; }                 // 1 (strong signals) to 13 (full gain), 0 = unknown
  bool getLastRxFreqError(int32_t& hz) const { hz = _rxFreqHz; return _rxFreqKnown; }
  void formatRxWipe(char* out, size_t size) const { ((CustomLR2021 *)_radio)->rxCheck.formatWipe(out, size); }
  void formatRxStats(char* out, size_t size) const { ((CustomLR2021 *)_radio)->rxCheck.format(out, size, _rxGain, _rxFreqKnown, _rxFreqHz); }

  // Send the next packet on another SF, once. 0 = the main SF.
  void setNextTxSF(uint8_t sf) { _nextTxSF = sf == getSpreadingFactor() ? 0 : sf; }

  uint32_t getEstAirtimeFor(int len_bytes) override {
    return _nextTxSF ? getEstAirtimeOnSF(_nextTxSF, len_bytes) : RadioLibWrapper::getEstAirtimeFor(len_bytes);
  }

  uint32_t getRxAirtimeFor(int len_bytes) override {
    return _rxSF ? getEstAirtimeOnSF(_rxSF, len_bytes, rxCR()) : getEstAirtimeFor(len_bytes);
  }

  // The coding rate for sending on each extra SF, see MultiSF::crFor(). Applies from the next packet on.
  void setExtraCR(const uint8_t* table) { memcpy(_txCR, table, sizeof(_txCR)); }

  // The coding rate this node sends with on `sf`: 5 to 8.
  uint8_t txCR(uint8_t sf) const {
    const uint8_t main_sf = _mainSF ? _mainSF : getSpreadingFactor();
    const uint8_t main_cr = _mainCR ? _mainCR : ((CustomLR2021 *)_radio)->getCodingRateDenom();
    return sf == main_sf ? main_cr : MultiSF::crFor(_txCR, sf, main_cr);
  }

  // With the settings the radio runs on right now, also during `tempradio`.
  // cr: 5 to 8 for 4/5 to 4/8, 0 = what this node sends with on that SF.
  uint32_t getEstAirtimeOnSF(uint8_t sf, int len_bytes, uint8_t cr = 0) const {
    auto r = (CustomLR2021 *)_radio;
    return MultiSF::airtimeMs(sf, r->getBandwidthKhz(), cr ? cr : txCR(sf), preambleLengthForSF(sf), len_bytes);
  }

  bool startSendRaw(const uint8_t* bytes, int len) override {
    if (_mainSF && !restoreMainSF()) return false;   // still on another SF: rather lose a packet than mix SFs
    if (!_nextTxSF) return RadioLibWrapper::startSendRaw(bytes, len);
    auto r = (CustomLR2021 *)_radio;
    const uint8_t cr = txCR(_nextTxSF), main_cr = r->getCodingRateDenom();
    _mainSF = getSpreadingFactor();
    r->standby();
    int16_t status = r->setSpreadingFactor(_nextTxSF);
    if (status == RADIOLIB_ERR_NONE && cr != main_cr) {
      _mainCR = main_cr;
      status = r->setCodingRate(cr);
    }
    updatePreamble(_nextTxSF);
    MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: sending on SF%d (%d)", _nextTxSF, status);
    if (status == RADIOLIB_ERR_NONE && RadioLibWrapper::startSendRaw(bytes, len)) return true;
    _nextTxSF = 0;
    restoreMainSF();
    return false;
  }

  bool restoreMainSF() {
    if (!_mainSF) return true;
    auto r = (CustomLR2021 *)_radio;
    int16_t status = RADIOLIB_ERR_UNKNOWN;
    for (int i = 0; i < 3 && status != RADIOLIB_ERR_NONE; i++) {
      r->standby();
      status = r->setSpreadingFactor(_mainSF);
      if (status == RADIOLIB_ERR_NONE && _mainCR) status = r->setCodingRate(_mainCR);
    }
    if (status != RADIOLIB_ERR_NONE) {
      MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: back to SF%d -> %d", _mainSF, status);
      return false;              // startSendRaw() tries again
    }
    updatePreamble(_mainSF);
    _mainSF = _mainCR = 0;
    applySideDetectorConfig();   // the extra SFs are relative to the main one; also returns to receiving
    return true;
  }

  int16_t applySideDetectorConfig() {
    int16_t status = ((CustomLR2021 *)_radio)->setSideDetector(_sideDet, _numSideDet);
    RadioLibWrapper::idle(); // trigger startReceive()
    return status;
  }

  float calcTsym(uint8_t sf, float bw) {
    float tSym = (float)(uint32_t(1) << sf) / (float)bw;
    return tSym;
  }

  bool lastRxHadCRC() override {
    bool crc = true;
    ((CustomLR2021 *)_radio)->getLoRaRxHeaderInfo(NULL, &crc);
    return crc;
  }
  // A packet that has arrived but was not read yet: a scan would erase it.
  bool isReceiving() override {
    return (getRadioState() & 16 /* STATE_INT_READY */) || RadioLibWrapper::isReceiving();
  }

  // The SF the next packet will be sent on, for the channel check. 0 = the main SF.
  void setScanSF(uint8_t sf) { _scanSF = sf; }
  const CadGuard& cadGuard() const { return _cad; }

  // `cad`: is somebody sending on the SF of the next packet? See helpers/CadGuard.h.
  // The side detectors are off meanwhile: while they are set, the chip needs the largest SF
  // as the main one for CAD, but the smallest one for receiving (datasheet rev. 2.2, 9.3).
  int16_t performChannelScan() override {
    if (_mainSF && !restoreMainSF()) return RADIOLIB_CHANNEL_FREE;
    auto r = (CustomLR2021 *)_radio;
    const uint8_t main = getSpreadingFactor(), sf = _scanSF ? _scanSF : main;
    const bool change = _numSideDet > 0 || sf != main;
    int16_t status = RADIOLIB_ERR_NONE;
    if (change) {
      _mainSF = main;
      r->standby();
      status = r->setSpreadingFactor(sf);   // also switches the side detectors off
    }
    for (int i = 0; i < 2 && (status == RADIOLIB_ERR_NONE || status == RADIOLIB_LORA_DETECTED); i++) {
      status = r->scanOnce(_cad.threshold(sf));   // "busy" is asked twice
    }
    if (change) restoreMainSF();
    if (status != RADIOLIB_LORA_DETECTED && status != RADIOLIB_CHANNEL_FREE) {
      MESH_DEBUG_PRINTLN("CustomLR2021Wrapper: channel scan -> %d", status);
      return RADIOLIB_CHANNEL_FREE;         // no answer is no reason to stay silent
    }
    return _cad.hold(sf, status == RADIOLIB_LORA_DETECTED, millis(), getEstAirtimeOnSF(sf, MAX_TRANS_UNIT))
        ? RADIOLIB_LORA_DETECTED : RADIOLIB_CHANNEL_FREE;
  }

  bool isReceivingPacket() override {
    return ((CustomLR2021 *)_radio)->isReceiving();
  }

  float getCurrentRSSI() override {
    float rssi = -110;
    ((CustomLR2021 *)_radio)->getRssiInst(&rssi);
    return rssi;
  }

  bool tuning(Tuning& t) const override {
    auto r = (CustomLR2021 *)_radio;
    t = tuningOf(r->getFreqMHz(), r->getBandwidthKhz(), r->getSpreadingFactor());   // the main SF is the fastest one
    return true;
  }

  bool hasSecondBand() const override { return !((CustomLR2021 *)_radio)->isHighFreqPath(); }

  bool peek(uint32_t first_hz, uint32_t step_hz, int n, int8_t* dbm, uint32_t settle_us) override {
    auto r = (CustomLR2021 *)_radio;
    const uint32_t home = (uint32_t)((double)r->getFreqMHz() * 1e6 + 0.5);
    // The chip takes a new frequency only in standby; on the crystal, it is back at once.
    // Below 1 GHz and at 2.4 GHz the chip has a receive path each (helpers/BandNoise.h).
    bool high = r->isHighFreqPath();
    auto tune = [&](uint32_t hz) {
      int16_t status = r->standby(RADIOLIB_LR2021_STANDBY_XOSC, false);
      const bool wanted = hz > (uint32_t)(RADIOLIB_LR2021_LF_CUTOFF_FREQ * 1e6f);
      if (status == RADIOLIB_ERR_NONE && wanted != high) { status = r->rxPath(wanted); if (status == RADIOLIB_ERR_NONE) high = wanted; }
      if (status == RADIOLIB_ERR_NONE) status = r->setRfFrequency(hz);
      if (hz == home && status == RADIOLIB_ERR_NONE) { r->emptyRxFifo(); status = r->clearIrqState(RADIOLIB_LR2021_IRQ_ALL); }
      r->rfSwitchToRx();
      if (status == RADIOLIB_ERR_NONE) status = r->setRx(RADIOLIB_LR2021_RX_TIMEOUT_INF);
      return status == RADIOLIB_ERR_NONE;
    };
    // Until its filters have settled, about 1 ms, the chip reports -255 dBm.
    auto level = [&]() {
      float v = -255;
      for (const uint32_t began = micros(); micros() - began < 4000; delayMicroseconds(50)) {
        if (r->getRssiInst(&v) != RADIOLIB_ERR_NONE) return -255.0f;
        if (v <= -200) continue;
        delayMicroseconds(settle_us);
        r->getRssiInst(&v);
        break;
      }
      return v;
    };
    const bool other = (first_hz > (uint32_t)(RADIOLIB_LR2021_LF_CUTOFF_FREQ * 1e6f)) != high;
    uint16_t before = 0xFFFF;
    if (other) r->getErrors(&before);
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
      ok = tune(first_hz + (uint32_t)i * step_hz);
      const float v = ok ? level() : -255.0f;
      if (v <= -200) ok = false;
      dbm[i] = toDbm(v);
    }
    if (!tune(home)) {
      r->rxPath(r->isHighFreqPath());
      r->setFrequency(r->getFreqMHz());
      RadioLibWrapper::idle();   // the next loop starts receiving anew
      return false;
    }
    level();                     // the noise floor is measured from the same values
    // Receiving on the other band without a front-end calibration for it leaves a note in the
    // chip's error word. It is cleared only when nothing else is in there, before or now.
    uint16_t now = 0;
    if (other && before == 0 && r->getErrors(&now) == RADIOLIB_ERR_NONE && now == RADIOLIB_LR2021_RXFREQ_NO_FE_CAL_ERR) r->clearErrors();
    return ok;
  }

  void onSendFinished() override {
    RadioLibWrapper::onSendFinished();
    _nextTxSF = 0;
    restoreMainSF();
    _radio->setPreambleLength(preambleLengthForSF(getSpreadingFactor())); // overcomes weird issues with small and big pkts
    readChipSense();   // LOCAL ADDITION: the chip is in standby here
  }

  float getLastRSSI() const override { return ((CustomLR2021 *)_radio)->getRSSI(); }
  float getLastSNR() const override { return ((CustomLR2021 *)_radio)->getSNR(); }

  uint8_t getSpreadingFactor() const override { return ((CustomLR2021 *)_radio)->getSpreadingFactor(); }
  
  bool supportsRxBoostedGain() const override { return true; }
  bool setRxBoostedGainMode(bool en) override {
    ((CustomLR2021 *)_radio)->standby(); // LR2021 must be in standby to accept setRxBoostedGainMode
    int16_t status = ((CustomLR2021 *)_radio)->setRxBoostedGainMode(en ? LR2021_RX_BOOST_LEVEL: 0);
    RadioLibWrapper::idle(); // trigger startReceive()
    return status == RADIOLIB_ERR_NONE;
  }

  bool getRxBoostedGainMode() const override {
    return ((CustomLR2021 *)_radio)->getRxBoostedGainMode();
  }

  protected:
    LR2021LoRaSideDetector_t _sideDet[3];
    size_t _numSideDet = 0;


  private:
  uint8_t _rxStatus[10] = {0};   // packet status of the last received packet
  uint8_t _rxSF = 0;       // of the last received packet, like the next three
  uint8_t _rxGain = 0;
  bool _rxFreqKnown = false;
  int32_t _rxFreqHz = 0;
  uint8_t _nextTxSF = 0;   // SF for the next transmission only, 0 = main
  uint8_t _mainSF = 0;     // set while a transmission or a channel scan on another SF is running
  uint8_t _mainCR = 0;     // set while a transmission runs with the coding rate of an extra SF
  uint8_t _txCR[MultiSF::kCrCount] = {0};   // see setExtraCR()
  uint8_t _scanSF = 0;     // SF for the next channel scan, 0 = main
  bool _stampsSet = false; // ChipInsight.h
  bool _clockSet = false;
  uint32_t _countersAt = 0;
  CadGuard _cad;
};
