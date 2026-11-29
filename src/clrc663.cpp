/*
 * NXP CLRC663 RFID reader over SPI — see clrc663.h.
 *
 * References:
 *   NXP CLRC663 datasheet (CLRC663 plus, rev. 4.x) — register map, SPI framing
 *   NXP AN11022 "CLRC663 Quickstart Guide" — recommended ISO14443A register set
 *   ISO/IEC 14443-3 — WUPA / anticollision / SELECT / HLTA
 *
 * Author: OpenEVSE contributors
 */

#if defined(ENABLE_CLRC663)

#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_NFCREADER)
#undef ENABLE_DEBUG
#endif

#include "clrc663.h"
#include "app_config.h"
#include "debug.h"
#include "lcd.h"

#define SCAN_DELAY      1000
#define POLL_DELAY      250
#define RETRY_DELAY     5000UL
#define MAX_INVALID_VERSION_READS 3
// A card held on the reader can drop out of a single poll (coupling, field
// detuning). Presenting the authenticated card again ENDS the session, so one
// missed poll must not re-arm the callback for the same card.
#define MISSED_POLLS_FOR_REMOVAL  2
// Software bound on any wait for the chip, in case SPI reads back garbage
// that never raises an IRQ bit. The chip's own timer fires after ~4.7 ms.
#define IRQ_WAIT_MS     15
// Timer0 ticks at 211.875 kHz: 1000 ticks = ~4.7 ms frame wait time.
#define FWT_TICKS       1000

// Registers
#define REG_COMMAND        0x00
#define REG_FIFOCONTROL    0x02
#define REG_WATERLEVEL     0x03
#define REG_FIFOLENGTH     0x04
#define REG_FIFODATA       0x05
#define REG_IRQ0           0x06
#define REG_IRQ1           0x07
#define REG_IRQ0EN         0x08
#define REG_IRQ1EN         0x09
#define REG_ERROR          0x0A
#define REG_RXBITCTRL      0x0C
#define REG_T0CONTROL      0x0F
#define REG_T0RELOADHI     0x10
#define REG_T0RELOADLO     0x11
#define REG_T0COUNTERVALHI 0x12
#define REG_T0COUNTERVALLO 0x13
#define REG_DRVMOD         0x28
#define REG_TXCRCPRESET    0x2C
#define REG_RXCRCPRESET    0x2D
#define REG_TXDATANUM      0x2E
#define REG_VERSION        0x7F

// Commands
#define CMD_IDLE           0x00
#define CMD_TRANSCEIVE     0x07
#define CMD_LOADPROTOCOL   0x0D
#define CMD_SOFTRESET      0x1F

// Bits
#define FIFOCONTROL_FLUSH  0x10
#define IRQ0_RX            0x04
#define IRQ0_ERR           0x02
#define IRQ1_GLOBAL        0x40
#define IRQ1_TIMER0        0x01
#define IRQ_CLEAR_ALL      0x7F   // bit7 (Set) = 0: clear every bit written as 1
#define TXDATANUM_DATAEN   0x08
#define DRVMOD_TXEN        0x08
#define T0CONTROL_START_TX_END_211KHZ 0x11
#define CRC_PRESET_14443A  0x18   // preset 0x6363, CRC16
#define CRC_ON             0x01

// ISO/IEC 14443A
#define PICC_WUPA          0x52
#define PICC_HLTA          0x50
#define PICC_SEL_CL1       0x93   // CL2 = 0x95, CL3 = 0x97
#define PICC_NVB_ANTICOLL  0x20
#define PICC_NVB_SELECT    0x70
#define PICC_CASCADE_TAG   0x88
#define SAK_CASCADE        0x04

// AN11022 recommended values for ISO14443A 106 kbit/s, DrvMod (0x28) .. RxAna
// (0x39). Applied on top of LoadProtocol(0, 0); DrvMod 0x8A turns the field on.
static const uint8_t RECOMMENDED_14443A_106[] = {
    0x8A, 0x08, 0x21, 0x1A, 0x18, 0x18, 0x0F, 0x27, 0x00,
    0xC0, 0x12, 0xCF, 0x00, 0x04, 0x90, 0x32, 0x12, 0x0A
};

CLRC663Reader::CLRC663Reader()
    : CLRC663Reader(CLRC663_NSS_PIN, CLRC663_PDOWN_PIN, &SPI) {
}

CLRC663Reader::CLRC663Reader(int8_t nss_pin, int8_t pdown_pin, SPIClass *spi)
    : MicroTasks::Task(),
      _spi(spi ? spi : &SPI),
      _spi_settings(CLRC663_SPI_FREQ, MSBFIRST, SPI_MODE0),
      _nss_pin(nss_pin),
      _pdown_pin(pdown_pin) {
}

void CLRC663Reader::begin() {
    // Presence probe at boot so the UI can report the reader even while RFID
    // is disabled in config; scanning starts only when it is enabled.
    detect();
    start();
}

bool CLRC663Reader::detect() {
    beginBus();
    return probeReader();
}

void CLRC663Reader::start() {
    MicroTask.startTask(this);
    // stopTask() parks the task forever and startTask() doesn't reschedule
    // it, so wake it explicitly or a re-selected reader would never poll.
    MicroTask.wakeTask(this);
}

void CLRC663Reader::stop() {
    if (_initialized) {
        shutdown();
    }
    MicroTask.stopTask(this);
    _has_contact = false;
    _last_uid.clear();
    _next_retry_at = 0;
}

// ---------------------------------------------------------------------------
// SPI register access. Address byte is (reg << 1) | R/W, R = 1. A read sends
// the address of every byte wanted and a trailing 0x00, clocking each value
// out one byte behind its address.
// ---------------------------------------------------------------------------

void CLRC663Reader::beginBus() {
    if (_bus_ready) {
        return;
    }
    pinMode(_nss_pin, OUTPUT);
    digitalWrite(_nss_pin, HIGH);
    if (_pdown_pin >= 0) {
        pinMode(_pdown_pin, OUTPUT);
        digitalWrite(_pdown_pin, LOW);
    }
    // A second begin() on an already-started bus (another SPI reader in a
    // multi-reader build) is a no-op on ESP32.
    _spi->begin(CLRC663_SPI_SCK, CLRC663_SPI_MISO, CLRC663_SPI_MOSI, -1);
    _bus_ready = true;
}

uint8_t CLRC663Reader::readReg(uint8_t reg) {
    _spi->beginTransaction(_spi_settings);
    digitalWrite(_nss_pin, LOW);
    _spi->transfer((reg << 1) | 0x01);
    uint8_t value = _spi->transfer(0x00);
    digitalWrite(_nss_pin, HIGH);
    _spi->endTransaction();
    return value;
}

void CLRC663Reader::writeReg(uint8_t reg, uint8_t value) {
    _spi->beginTransaction(_spi_settings);
    digitalWrite(_nss_pin, LOW);
    _spi->transfer(reg << 1);
    _spi->transfer(value);
    digitalWrite(_nss_pin, HIGH);
    _spi->endTransaction();
}

void CLRC663Reader::writeFifo(const uint8_t *data, uint8_t len) {
    _spi->beginTransaction(_spi_settings);
    digitalWrite(_nss_pin, LOW);
    _spi->transfer(REG_FIFODATA << 1);
    for (uint8_t i = 0; i < len; i++) {
        _spi->transfer(data[i]);
    }
    digitalWrite(_nss_pin, HIGH);
    _spi->endTransaction();
}

void CLRC663Reader::readFifo(uint8_t *data, uint8_t len) {
    if (len == 0) {
        return;
    }
    _spi->beginTransaction(_spi_settings);
    digitalWrite(_nss_pin, LOW);
    _spi->transfer((REG_FIFODATA << 1) | 0x01);
    for (uint8_t i = 0; i < len; i++) {
        data[i] = _spi->transfer(i + 1 < len ? ((REG_FIFODATA << 1) | 0x01) : 0x00);
    }
    digitalWrite(_nss_pin, HIGH);
    _spi->endTransaction();
}

// ---------------------------------------------------------------------------
// Chip helpers
// ---------------------------------------------------------------------------

bool CLRC663Reader::versionOk(uint8_t version) {
    // CLRC66301 reports 0x18, CLRC66302/03 ("plus") 0x1A; MFRC630/631 share
    // the family code. A floating MISO reads 0x00 or 0xFF.
    return (version & 0xF8) == 0x18;
}

bool CLRC663Reader::chipResponds() {
    uint8_t version = readReg(REG_VERSION);
    _version = version;
    if (!versionOk(version)) {
        return false;
    }
    // The version byte alone could be a coincidence from another SPI device
    // on the same chip-select (an RC522 answers a read of its reserved 0x3F
    // here). Confirm with a write/read-back of a plain R/W register.
    uint8_t saved = readReg(REG_WATERLEVEL);
    writeReg(REG_WATERLEVEL, 0x5A);
    bool ok = readReg(REG_WATERLEVEL) == 0x5A;
    writeReg(REG_WATERLEVEL, 0xA5);
    ok = ok && readReg(REG_WATERLEVEL) == 0xA5;
    writeReg(REG_WATERLEVEL, saved);
    return ok;
}

void CLRC663Reader::command(uint8_t cmd) {
    writeReg(REG_COMMAND, cmd);
}

void CLRC663Reader::flushFifo() {
    writeReg(REG_FIFOCONTROL, FIFOCONTROL_FLUSH);
}

void CLRC663Reader::clearIrqs() {
    writeReg(REG_IRQ0, IRQ_CLEAR_ALL);
    writeReg(REG_IRQ1, IRQ_CLEAR_ALL);
}

bool CLRC663Reader::waitIdle(unsigned long timeout_ms) {
    unsigned long start = millis();
    while (millis() - start < timeout_ms) {
        if ((readReg(REG_COMMAND) & 0x1F) == CMD_IDLE) {
            return true;
        }
    }
    return false;
}

void CLRC663Reader::armTimeout(uint16_t ticks) {
    writeReg(REG_T0CONTROL, T0CONTROL_START_TX_END_211KHZ);
    writeReg(REG_T0RELOADHI, ticks >> 8);
    writeReg(REG_T0RELOADLO, ticks & 0xFF);
    writeReg(REG_T0COUNTERVALHI, ticks >> 8);
    writeReg(REG_T0COUNTERVALLO, ticks & 0xFF);
}

void CLRC663Reader::setCrc(bool on) {
    writeReg(REG_TXCRCPRESET, CRC_PRESET_14443A | (on ? CRC_ON : 0));
    writeReg(REG_RXCRCPRESET, CRC_PRESET_14443A | (on ? CRC_ON : 0));
}

// Send tx and receive the answer into the FIFO. True when a frame came back
// with no error (parity, CRC, collision...); false on error or timeout, with
// IRQ0 left as it was for a caller that wants to tell those apart.
bool CLRC663Reader::transceive(const uint8_t *tx, uint8_t tx_len) {
    command(CMD_IDLE);
    flushFifo();
    clearIrqs();
    writeReg(REG_IRQ0EN, IRQ0_RX | IRQ0_ERR);
    writeReg(REG_IRQ1EN, IRQ1_TIMER0);
    armTimeout(FWT_TICKS);
    writeFifo(tx, tx_len);
    command(CMD_TRANSCEIVE);

    unsigned long start = millis();
    while (millis() - start < IRQ_WAIT_MS) {
        // GLOBAL is the OR of the enabled sources: RX, ERR or the timeout.
        if (readReg(REG_IRQ1) & (IRQ1_GLOBAL | IRQ1_TIMER0)) {
            break;
        }
    }
    command(CMD_IDLE);

    uint8_t irq0 = readReg(REG_IRQ0);
    return (irq0 & IRQ0_RX) && !(irq0 & IRQ0_ERR);
}

// ---------------------------------------------------------------------------
// ISO/IEC 14443A
// ---------------------------------------------------------------------------

bool CLRC663Reader::wakeup() {
    // WUPA rather than REQA: it also wakes a card left HALTed by the previous
    // poll, so a card resting on the reader answers every poll and its
    // removal is seen as the first poll it doesn't.
    setCrc(false);
    writeReg(REG_TXDATANUM, 7 | TXDATANUM_DATAEN);  // short frame, 7 bits
    writeReg(REG_RXBITCTRL, 0);
    uint8_t wupa = PICC_WUPA;
    if (!transceive(&wupa, 1)) {
        // Two cards with different ATQAs collide here; there's a card, but no
        // UID can be read until one is taken away, which the select reports.
        return (readReg(REG_IRQ0) & IRQ0_RX) != 0;
    }
    return readReg(REG_FIFOLENGTH) == 2;  // ATQA
}

uint8_t CLRC663Reader::select(uint8_t *uid) {
    uint8_t uid_len = 0;

    for (uint8_t level = 0; level < 3; level++) {
        const uint8_t sel = PICC_SEL_CL1 + 2 * level;
        uint8_t frame[7];
        uint8_t *cln = &frame[2];  // UID CLn (or CT + 3 bytes) + BCC

        // Anticollision: NVB 0x20 asks every card for its full CLn. With more
        // than one card in the field this collides, and the select is given
        // up rather than resolved bit by bit — an EVSE wants one card at a
        // time, and the next poll retries once the extra card is gone.
        setCrc(false);
        writeReg(REG_TXDATANUM, TXDATANUM_DATAEN);
        writeReg(REG_RXBITCTRL, 0);
        frame[0] = sel;
        frame[1] = PICC_NVB_ANTICOLL;
        if (!transceive(frame, 2) || readReg(REG_FIFOLENGTH) != 5) {
            return 0;
        }
        readFifo(cln, 5);
        if ((cln[0] ^ cln[1] ^ cln[2] ^ cln[3]) != cln[4]) {
            return 0;  // BCC mismatch
        }

        // SELECT: CRC on both ways; the answer is the SAK (CRC stripped).
        setCrc(true);
        frame[0] = sel;
        frame[1] = PICC_NVB_SELECT;
        if (!transceive(frame, 7) || readReg(REG_FIFOLENGTH) != 1) {
            return 0;
        }
        uint8_t sak;
        readFifo(&sak, 1);

        if (sak & SAK_CASCADE) {
            // UID continues at the next cascade level; this level's first
            // byte is the cascade tag, not UID.
            if (cln[0] != PICC_CASCADE_TAG || level == 2) {
                return 0;
            }
            memcpy(uid + uid_len, cln + 1, 3);
            uid_len += 3;
        } else {
            memcpy(uid + uid_len, cln, 4);
            uid_len += 4;
            return uid_len;  // 4, 7 or 10 bytes
        }
    }
    return 0;
}

void CLRC663Reader::halt() {
    // HLTA has no answer; transceive just runs to its timeout.
    setCrc(true);
    writeReg(REG_TXDATANUM, TXDATANUM_DATAEN);
    uint8_t hlta[2] = { PICC_HLTA, 0x00 };
    transceive(hlta, 2);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void CLRC663Reader::initialize() {
    beginBus();

    if (_pdown_pin >= 0) {
        digitalWrite(_pdown_pin, HIGH);  // hard reset pulse
        delayMicroseconds(100);
        digitalWrite(_pdown_pin, LOW);
        delay(5);
    }

    bool ok = chipResponds();
    if (ok) {
        command(CMD_SOFTRESET);
        delay(10);  // oscillator restart + EEPROM register load
        ok = chipResponds();
    }

    if (ok) {
        // ISO14443A 106 kbit/s for both directions from the chip's EEPROM.
        command(CMD_IDLE);
        flushFifo();
        const uint8_t protocol[2] = { 0x00, 0x00 };
        writeFifo(protocol, 2);
        command(CMD_LOADPROTOCOL);
        ok = waitIdle(20);
    }

    if (ok) {
        for (uint8_t i = 0; i < sizeof(RECOMMENDED_14443A_106); i++) {
            writeReg(REG_DRVMOD + i, RECOMMENDED_14443A_106[i]);
        }
        flushFifo();
    }

    _present = ok;
    _initialized = ok;
    _failure = !ok;
    _invalid_version_reads = 0;
    _missed_polls = 0;
    _has_contact = false;
    _last_uid.clear();

    if (ok) {
        _next_retry_at = 0;
        DBUGF("[rfid] CLRC663 connected, version=0x%02X", _version);
    } else {
        _next_retry_at = millis() + RETRY_DELAY;
        DBUGF("[rfid] CLRC663 init failed, version=0x%02X", _version);
    }
}

void CLRC663Reader::shutdown() {
    // Field off; the chip keeps its configuration for the next initialize().
    writeReg(REG_DRVMOD, readReg(REG_DRVMOD) & ~DRVMOD_TXEN);
    _initialized = false;
}

bool CLRC663Reader::probeReader() {
    if (_initialized) {
        // Already scanning; poll() keeps _present current.
        return _present;
    }
    beginBus();
    _present = chipResponds();
    return _present;
}

bool CLRC663Reader::readerPresent() {
    return _present;
}

bool CLRC663Reader::readerFailure() {
    return (config_rfid_enabled() || _timer_scanning) && _failure;
}

String CLRC663Reader::uidToString(const uint8_t *uid, uint8_t len) {
    // Same format as the PN532/RC522 drivers: lowercase hex, no separator,
    // so a tag registered on one reader matches on another.
    static const char hex[] = "0123456789abcdef";
    String out;
    out.reserve(2 * len);
    for (uint8_t i = 0; i < len; i++) {
        out += hex[uid[i] >> 4];
        out += hex[uid[i] & 0x0F];
    }
    return out;
}

void CLRC663Reader::poll() {
    // No card and a dead bus look the same to a WUPA, so check the chip
    // itself first (one register read).
    uint8_t version = readReg(REG_VERSION);
    if (!versionOk(version)) {
        if (++_invalid_version_reads >= MAX_INVALID_VERSION_READS) {
            DBUGF("[rfid] CLRC663 disconnected, version=0x%02X", version);
            lcd.display("RFID chip not found", 0, 1, 5 * 1000, LCD_CLEAR_LINE);
            _failure = true;
            _initialized = false;
            _present = false;
            _has_contact = false;
            _last_uid.clear();
            _next_retry_at = millis() + RETRY_DELAY;
        }
        return;
    }
    _invalid_version_reads = 0;
    _present = true;

    if (!wakeup()) {
        if (_has_contact && ++_missed_polls >= MISSED_POLLS_FOR_REMOVAL) {
            _has_contact = false;
            _last_uid.clear();
        }
        return;
    }

    uint8_t uid[10];
    uint8_t uid_len = select(uid);
    halt();
    if (uid_len == 0) {
        // A card answered but its UID didn't come through (collision, noise).
        // Neither a read nor a removal; try again next poll.
        return;
    }
    _missed_polls = 0;

    String uid_str = uidToString(uid, uid_len);
    if (_has_contact && uid_str == _last_uid) {
        return;
    }

    DBUG(F("[rfid] found card! uid = "));
    DBUG(uid_str);
    DBUGLN(F(" end"));

    _has_contact = true;
    _last_uid = uid_str;
    onCardDetected(uid_str);
}

unsigned long CLRC663Reader::loop(MicroTasks::WakeReason reason) {
    (void)reason;

    // A scheduled timer may require scanning with global RFID disabled.
    if (!config_rfid_enabled() && !_timer_scanning) {
        if (_initialized) {
            shutdown();
        }
        _has_contact = false;
        _last_uid.clear();
        _next_retry_at = 0;  // an enable gets an immediate init attempt
        return SCAN_DELAY;
    }

    if (!_initialized) {
        if (_next_retry_at == 0 || (long)(millis() - _next_retry_at) >= 0) {
            initialize();
        }
        return SCAN_DELAY;
    }

    poll();
    return POLL_DELAY;
}

CLRC663Reader clrc663;

#endif
