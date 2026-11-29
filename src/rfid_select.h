/*
 * Runtime RFID hardware selection for builds that carry more than one reader
 * driver (RFID_MULTI_READER, e.g. openevse_wifi_v1_16mb).
 *
 * Config rfid_type picks the hardware: "auto" (default) or a driver id
 * ("pn532", "rc522", "clrc663"). In auto mode each driver is asked to detect
 * its chip in turn — PN532 (I2C) first, then CLRC663, then RC522 (both SPI,
 * same chip-select) — and the first one found becomes the active reader until
 * reboot or a change of rfid_type. While nothing is found, detection is
 * retried whenever RFID is enabled (or a scheduler window needs it).
 *
 * RfidTask talks to this class as its single RfidReader; it forwards to the
 * active driver. Only the active driver's scanning task runs.
 *
 * Author: OpenEVSE contributors
 */

#ifndef RFID_SELECT_H
#define RFID_SELECT_H

#include "rfid.h"

#if defined(RFID_MULTI_READER)

#include <MicroTasks.h>

#define RFID_SELECT_MAX_READERS 3

class RfidReaderSelect : public RfidReader, public MicroTasks::Task {
private:
    RfidReader *_readers[RFID_SELECT_MAX_READERS] = {};
    uint8_t _count = 0;
    RfidReader *_active = nullptr;
    std::function<void(String &uid)> _onCardDetected = [] (String &) {};
    bool _timer_scanning = false;
    bool _reselect = false;           // rfid_type changed, apply on next loop
    bool _notify = false;             // send selection events (after boot)
    unsigned long _next_detect = 0;   // auto mode: earliest next detection pass

    RfidReader *find(const String &type);
    bool autoMode();
    bool detectNow();
    void activate(RfidReader *reader);
    void apply();
    void notifyActive();

protected:
    void setup() { }
    unsigned long loop(MicroTasks::WakeReason reason);

public:
    // Register a driver; order is the auto-detection order.
    void add(RfidReader &reader);
    void begin();
    // Config changed (rfid_type or the flags carrying rfid_enabled).
    void notifyConfigChanged(bool typeChanged);

    // Ids of the compiled-in drivers, in detection order.
    uint8_t count() const { return _count; }
    const char *typeAt(uint8_t i) { return i < _count ? _readers[i]->readerType() : ""; }

    void setOnCardDetected(std::function<void(String &)> onCardDet) override;
    bool readerFailure() override;
    bool readerPresent() override;
    bool probeReader() override;
    void setTimerScanning(bool active) override;
    const char *readerType() override { return _active ? _active->readerType() : ""; }
};

extern RfidReaderSelect rfidSelect;

#endif
#endif
