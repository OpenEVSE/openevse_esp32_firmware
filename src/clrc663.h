/*
 * NXP CLRC663 (and register-compatible MFRC630/MFRC631/SLRC610) RFID reader
 * over SPI. Reads ISO/IEC 14443A UIDs (MIFARE Classic/Ultralight/DESFire,
 * NTAG, ...); no authentication or memory access, the UID is the credential.
 *
 * Author: OpenEVSE contributors
 */

#if defined(ENABLE_CLRC663)

#ifndef CLRC663_H
#define CLRC663_H

#include "rfid.h"
#include <MicroTasks.h>
#include <SPI.h>

// Default wiring matches the OpenEVSE WiFi v1 RFID header (the VSPI pins).
// Override any of them with build flags, e.g. -D CLRC663_NSS_PIN=15.
#ifndef CLRC663_NSS_PIN
#define CLRC663_NSS_PIN 5
#endif
#ifndef CLRC663_SPI_SCK
#define CLRC663_SPI_SCK 18
#endif
#ifndef CLRC663_SPI_MISO
#define CLRC663_SPI_MISO 19
#endif
#ifndef CLRC663_SPI_MOSI
#define CLRC663_SPI_MOSI 23
#endif
// PDOWN (active-high power down / hard reset). -1 = not wired: most breakout
// boards pull it low, and the driver then relies on the SoftReset command.
#ifndef CLRC663_PDOWN_PIN
#define CLRC663_PDOWN_PIN -1
#endif
#ifndef CLRC663_SPI_FREQ
#define CLRC663_SPI_FREQ 5000000
#endif

class CLRC663Reader : public RfidReader, public MicroTasks::Task {
private:
    SPIClass *_spi;
    SPISettings _spi_settings;
    int8_t _nss_pin;
    int8_t _pdown_pin;

    std::function<void(String &uid)> onCardDetected = [] (String &) {};

    bool _bus_ready = false;
    bool _initialized = false;     // chip configured for ISO14443A, field on
    bool _present = false;         // last probe/poll saw the chip on the bus
    bool _failure = false;         // chip was active but stopped responding
    bool _timer_scanning = false;  // scheduler window wants scanning while rfid off
    bool _has_contact = false;     // a card is still in the field
    uint8_t _missed_polls = 0;     // consecutive polls without the contact card
    uint8_t _invalid_version_reads = 0;
    uint8_t _version = 0;
    String _last_uid;
    unsigned long _next_retry_at = 0;

    // Register access
    void beginBus();
    uint8_t readReg(uint8_t reg);
    void writeReg(uint8_t reg, uint8_t value);
    void writeFifo(const uint8_t *data, uint8_t len);
    void readFifo(uint8_t *data, uint8_t len);

    // Chip helpers
    bool versionOk(uint8_t version);
    bool chipResponds();
    void command(uint8_t cmd);
    void flushFifo();
    void clearIrqs();
    bool waitIdle(unsigned long timeout_ms);
    bool transceive(const uint8_t *tx, uint8_t tx_len);
    void armTimeout(uint16_t ticks);
    void setCrc(bool on);

    // ISO/IEC 14443A
    bool wakeup();                              // WUPA, true on a valid ATQA
    uint8_t select(uint8_t *uid);               // anticollision + select, returns UID length
    void halt();                                // HLTA

    void initialize();
    void shutdown();
    void poll();
    static String uidToString(const uint8_t *uid, uint8_t len);

protected:
    void setup() { }
    unsigned long loop(MicroTasks::WakeReason reason);

public:
    CLRC663Reader();
    CLRC663Reader(int8_t nss_pin, int8_t pdown_pin, SPIClass *spi = &SPI);
    void begin();

    void setOnCardDetected(std::function<void(String &)> onCardDet) override { onCardDetected = onCardDet; }
    bool readerFailure() override;
    bool readerPresent() override;
    bool probeReader() override;
    void setTimerScanning(bool active) override {
        _timer_scanning = active;
        if (active) {
            MicroTask.wakeTask(this);
        }
    }
    const char *readerType() override { return "clrc663"; }
    bool detect() override;
    void start() override;
    void stop() override;
};

extern CLRC663Reader clrc663;

#endif
#endif
