#pragma once

#include <Mesh.h>
#include <RadioLib.h>
#ifdef WITH_STATISTICS
#include <helpers/RxTiming.h>
#include <helpers/RxFail.h>
#endif

#ifdef USE_CC310_HW_CRYPTO
#include <Adafruit_nRFCrypto.h>
#endif
struct PacketMillis {
  uint32_t preambleMillis;  // preamble-detect -> header-valid deadline
  uint32_t payloadMillis;   // header-valid   -> rx-done deadline
};

class RadioLibWrapper : public mesh::Radio {
protected:
  PhysicalLayer* _radio;
  mesh::MainBoard* _board;
  uint32_t n_recv, n_sent, n_recv_errors;
  int16_t _noise_floor, _threshold;
  bool _cad_enabled;
  uint16_t _num_floor_samples;
  int32_t _floor_sample_sum;
  unsigned long last_recv_millis;
  unsigned long last_radio_interrupt_millis;  // updated on any ISR event, even CRC errors
  uint8_t _preamble_sf;

  void idle() override;
  void startRecv() override;
  float packetScoreInt(float snr, int sf, int packet_len);
  virtual bool isReceivingPacket() =0;
  virtual bool lastRxHadCRC() { return true; }
  virtual void doResetAGC();
#ifdef WITH_STATISTICS   // LOCAL ADDITION, see RxTiming.h
  static const uint8_t RX_HEADER = 1, RX_HEADER_FAILED = 2;
  virtual uint8_t rxFlags() { return 0; }                  // RX_HEADER: of a packet that is still arriving; RX_HEADER_FAILED: see RxFail::pollUnread()
  void pollHeader();
  int timed(int len, uint8_t sf, float bw);                // call with the result of recvRaw()
  virtual void failed(int err, int len) {}                 // a reception failed; calls noteFail()
  void noteFail(RxFail::Kind kind, uint8_t sf, float bw, int len);
  uint8_t rxCR() const { return rxTiming.rate(); }         // of the last packet, 0 = unknown
#else
  uint8_t rxCR() const { return 0; }
#endif

public:
  RadioLibWrapper(PhysicalLayer& radio, mesh::MainBoard& board)
    : _radio(&radio), _board(&board), _preamble_sf(0) {
    n_recv = n_sent = n_recv_errors = 0;
    last_recv_millis = 0;
    last_radio_interrupt_millis = 0;
    _cad_enabled = false;
  }

#ifdef WITH_STATISTICS
  RxTiming rxTiming;
  RxFail rxFail;
#endif

  void begin() override;
  virtual void powerOff() { _radio->sleep(); }
  int recvRaw(uint8_t* bytes, int sz) override;
  uint32_t getEstAirtimeFor(int len_bytes) override;
  bool startSendRaw(const uint8_t* bytes, int len) override;
  bool isSendComplete() override;
  void onSendFinished() override;
  bool isInRecvMode() const override;
  bool isChannelActive();

  bool isReceiving() override {
    if (isReceivingPacket()) return true;

    return isChannelActive();
  }

  virtual void setParams(float freq, float bw, uint8_t sf, uint8_t cr) = 0;
  uint32_t getRngSeed();
  void setTxPower(int8_t dbm);

  virtual float getCurrentRSSI() =0;
  virtual uint8_t getSpreadingFactor() const { return LORA_SF; }
  static uint16_t preambleLengthForSF(uint8_t sf) { return sf <= 8 ? 32 : 16; }
  void updatePreamble(uint8_t sf) { _preamble_sf = sf; _radio->setPreambleLength(preambleLengthForSF(sf)); }
  PacketMillis calcMaxPacketMillis(uint8_t sf, float bw, uint8_t cr, uint8_t preambleSymbols);
  virtual int16_t performChannelScan();

  int getNoiseFloor() const override { return _noise_floor; }
  void triggerNoiseFloorCalibrate(int threshold) override;
  void setCADEnabled(bool enable) override { _cad_enabled = enable; }
  void resetAGC() override;

  void loop() override;

  uint32_t getPacketsRecv() const { return n_recv; }
  uint32_t getPacketsRecvErrors() const override { return n_recv_errors; }
  uint32_t getPacketsSent() const { return n_sent; }
  void resetStats() { n_recv = n_sent = n_recv_errors = 0; }

  uint8_t getRadioState() const override;
  unsigned long getLastRecvMillis() const override { return last_recv_millis; }
  unsigned long getLastRadioInterruptMillis() const override { return last_radio_interrupt_millis; }

  virtual float getLastRSSI() const override;
  virtual float getLastSNR() const override;

  float packetScore(float snr, int packet_len) override { return packetScoreInt(snr, 10, packet_len); }  // assume sf=10

  virtual bool supportsRxBoostedGain() const { return false; }
  virtual bool setRxBoostedGainMode(bool) { return false; }
  virtual bool getRxBoostedGainMode() const { return false; }
  
  // LOCAL ADDITION for the spectrum view (src/helpers/Spectrum.h).
  struct Tuning { uint32_t hz, bw_hz; uint32_t preamble_ms; };
  virtual bool tuning(Tuning& t) const { return false; }       // false = peek() is not supported
  // Leaves the own channel to measure the level (dBm) on n others, then receives again.
  // Only while listening() is 1. false: not measured.
  virtual bool peek(uint32_t first_hz, uint32_t step_hz, int n, int8_t* dbm, uint32_t settle_us) { return false; }
  virtual bool hasSecondBand() const { return false; }         // peek() can also look at 2.4 GHz (helpers/BandNoise.h)
  int listening() { return getRadioState() != 1 /* STATE_RX */ ? 0 : isReceivingPacket() ? 2 : 1; }   // 2 = a packet is arriving
  static Tuning tuningOf(float mhz, float khz, uint8_t sf) {
    const uint32_t bw = (uint32_t)(khz * 1000.0f + 0.5f);
    return Tuning{(uint32_t)((double)mhz * 1e6 + 0.5), bw, (uint32_t)preambleLengthForSF(sf) * (1000UL << sf) / bw};
  }
  static int8_t toDbm(float v) { return (int8_t)(v < -127.0f ? -127 : v > 0.0f ? 0 : v); }

  virtual bool configSideDetectors(const uint8_t sideDetSFs[], uint8_t num, float bw) { return false; }
};

/**
 * \brief  an RNG impl using the noise from the LoRa radio as entropy.
 *         NOTE: this is VERY SLOW!  Use only for things like creating new LocalIdentity
*/
class RadioNoiseListener : public mesh::RNG {
  PhysicalLayer* _radio;
public:
  RadioNoiseListener(PhysicalLayer& radio): _radio(&radio) { }

  void random(uint8_t* dest, size_t sz) override {
#ifdef USE_CC310_HW_CRYPTO
    nRFCrypto.Random.generate(dest, (uint16_t)sz);
    for (int i = 0; i < sz; i++) {
      dest[i] ^= _radio->randomByte() ^ (::random(0, 256) & 0xFF); // combine with Radio's entropy
    }
#else
    for (int i = 0; i < sz; i++) {
      dest[i] = _radio->randomByte() ^ (::random(0, 256) & 0xFF);
    }
#endif
  }
};
