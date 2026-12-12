/*
 * Author: Matthias Akstaller
 */

#if defined(ENABLE_PN532)

#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_NFCREADER)
#undef ENABLE_DEBUG
#endif

#include "pn532.h"
#include <Wire.h>
#include "app_config.h"
#include "debug.h"
#include "lcd.h"

#ifndef I2C_SDA
#define I2C_SDA 21
#endif

#ifndef I2C_SCL
#define I2C_SCL 22
#endif

#define  SCAN_DELAY            1000
#define  ACK_DELAY              30

#define MAXIMUM_UNRESPONSIVE_TIME  60000UL //after this period the pn532 is considered offline
#define AUTO_REFRESH_CONNECTION         30 //after this number of polls, the connection to the PN532 will be refreshed


/*
 * Documentation of the I2C messages:
 * NXP PN532 manual, https://www.nxp.com/docs/en/user-guide/141520.pdf
 * (accessed: 2022-01-14)
 */

#define PN532_I2C_ADDRESS  (0x48 >> 1)
#define PN532_RDY 0x01
#define PN532_FRAME_HEADER_LEN 4
#define PN532_FRAME_IDENTIFIER_LEN 1
#define PN532_CMD_SAMCONFIGURATION_RESPONSE 0x15
#define PN532_CMD_INAUTOPOLL_RESPONSE 0x61

#define I2C_READ_BUFFSIZE 35 //might increase later
#define PN532_STOP_ATTEMPTS 3 //I2C writes tried per frame when shutting down

PN532::PN532() : MicroTasks::Task() {
    
}

void PN532::begin() {
    // I2C presence probe: a reader ACKs its address even when RFID isn't
    // enabled, so the UI can report whether one is connected.
    detect();
    start();
}

bool PN532::detect() {
    if (!_wire_ready) {
        Wire.begin(I2C_SDA, I2C_SCL);
        _wire_ready = true;
    }
    return probeReader();
}

void PN532::start() {
    MicroTask.startTask(this);
    // stopTask() parks the task forever and startTask() doesn't reschedule
    // it, so wake it explicitly or a re-selected reader would never poll.
    MicroTask.wakeTask(this);
}

void PN532::stop() {
    MicroTask.stopTask(this);
    if (readerPresent()) {
        // Abort any InAutoPoll in progress (ACK frame), then switch the RF
        // field off (RFConfiguration, CfgItem 0x01 = 0x00) so it can't
        // interfere with another reader. NXP manual pages 30 and 101.
        static const uint8_t Abort [] = {0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00};
        static const uint8_t RfOff [] = {0x00, 0xFF, 0x04, 0xFC,
                                         0xD4, 0x32, 0x01, 0x00,
                                         0xF9};
        // A NACK means the PN532 was busy and didn't take the frame, so retry
        // a few times (bounded: < 10 ms total). stop() can't report failure;
        // if every attempt fails the field may stay on until the next init.
        bool aborted = false;
        for (uint8_t i = 0; i < PN532_STOP_ATTEMPTS && !aborted; i++) {
            Wire.beginTransmission(PN532_I2C_ADDRESS);
            Wire.write(Abort, sizeof(Abort));
            aborted = (Wire.endTransmission() == 0);
            delay(2);
        }
        bool rfOff = false;
        for (uint8_t i = 0; i < PN532_STOP_ATTEMPTS && !rfOff; i++) {
            if (i) {
                delay(2);
            }
            Wire.beginTransmission(PN532_I2C_ADDRESS);
            Wire.write(RfOff, sizeof(RfOff));
            rfOff = (Wire.endTransmission() == 0);
        }
        if (!rfOff) {
            DBUGLN(F("[rfid] PN532 did not accept RF-off"));
        }
    }
    status = DeviceStatus::NOT_ACTIVE;
    _init_nacks = 0;
    listen = false;
    listenAck = false;
    hasContact = false;
    pollCount = 0;
}

bool PN532::probeReader() {
    if (status == DeviceStatus::ACTIVE) {
        // Actively communicating — no need to disturb the bus.
        return true;
    }
    // Re-run the ACK probe and refresh the cached result: the boot-time
    // one-shot can false-negative (reader still powering up) and would
    // otherwise report absent until reboot.
    Wire.beginTransmission(PN532_I2C_ADDRESS);
    _reader_present = (Wire.endTransmission() == 0);
    return _reader_present;
}

unsigned long PN532::loop(MicroTasks::WakeReason reason){

    read();

    if (listenAck) {
        listenAck = false; //ack has been read, now wait for the RFID-scanning period to end
        return SCAN_DELAY;
    }

    // Allow scanning when a scheduler timer window requires RFID even if the
    // global rfid_enabled setting is off — without this, the PN532 stays
    // NOT_ACTIVE and no badge can ever be read during the window.
    if (!config_rfid_enabled() && !_timer_scanning) {
        status = DeviceStatus::NOT_ACTIVE;
        return SCAN_DELAY;
    }

    if (status == DeviceStatus::ACTIVE && millis() - lastResponse > MAXIMUM_UNRESPONSIVE_TIME) {
        DBUGLN(F("[rfid] connection to PN532 lost"));
        lcd.display("RFID chip not found", 0, 1, 5 * 1000, LCD_CLEAR_LINE);
        status = DeviceStatus::FAILED;
    }
    
    if (status != DeviceStatus::ACTIVE) {
        initialize();
        listenAck = true;
        return ACK_DELAY;
    }

    if (pollCount >= AUTO_REFRESH_CONNECTION) {
        pollCount = 0;
        initialize();
        listenAck = true;
    } else {
        pollCount++;
        poll();
        listenAck = true;
    }

    return ACK_DELAY;
}

// initialize() frames in a row the PN532 must fail to ACK before it counts as
// missing; one NACK can just mean it was busy. Init runs about once a second
// while not ACTIVE, so this reports a missing reader after ~3 s.
#define PN532_INIT_NACK_FAILURE 3

bool PN532::readerFailure() {
    // FAILED: an established connection was lost. _init_nacks: the reader
    // never answered (none fitted, or explicitly selected but absent) --
    // without this, NOT_ACTIVE would report no failure forever.
    // Reported during timer-only scanning too, like the SPI drivers.
    return (config_rfid_enabled() || _timer_scanning) &&
           (status == DeviceStatus::FAILED || _init_nacks >= PN532_INIT_NACK_FAILURE);
}

bool PN532::readerPresent() {
    // Detected at boot, or currently responding (ACTIVE) while RFID is enabled.
    return _reader_present || status == DeviceStatus::ACTIVE;
}

void PN532::initialize() {

    /*
     * Command hardcoded according to NXP manual, page 89
     */
    uint8_t SAMConfiguration [] = {0x00, 0xFF, 0x05, 0xFB, 
                                   0xD4, 0x14, 0x01, 0x00, 0x00,
                                   0x17};
    Wire.beginTransmission(PN532_I2C_ADDRESS);
    Wire.write(SAMConfiguration, sizeof(SAMConfiguration) / sizeof(*SAMConfiguration));
    if (Wire.endTransmission() == 0) {
        _init_nacks = 0;
    } else if (_init_nacks < 255) {
        _init_nacks++;
    }

    listen = true;
}

void PN532::poll() {
    /*
     * Command hardcoded according to NXP manual, page 144
     */
    uint8_t InAutoPoll [] = {0x00, 0xFF, 0x06, 0xFA, 
                             0xD4, 0x60, 0x01, 0x01, 0x10, 0x20,
                             0x9A};
    Wire.beginTransmission(PN532_I2C_ADDRESS);
    Wire.write(InAutoPoll, sizeof(InAutoPoll) / sizeof(*InAutoPoll));
    Wire.endTransmission();

    listen = true;
}

void PN532::read() {
    if (!listen)
        return;

    Wire.requestFrom(PN532_I2C_ADDRESS, I2C_READ_BUFFSIZE + 1, 1);
    if (Wire.read() != PN532_RDY) {
        //no msg available
        return;
    }

    uint8_t response [I2C_READ_BUFFSIZE] = {0};
    uint8_t frame_len = 0;
    while (Wire.available() && frame_len < I2C_READ_BUFFSIZE) {
        response[frame_len] = Wire.read();
        frame_len++;
    }
    Wire.flush();

    /*
     * For frame layout, see NXP manual, page 28
     */

    if (frame_len < PN532_FRAME_HEADER_LEN) {
        //frame corrupt
        listen = false;
        return;
    }

    uint8_t *header = nullptr;
    uint8_t header_offs = 0;
    while (header_offs < frame_len - PN532_FRAME_HEADER_LEN) {
        if (response[header_offs] == 0x00 && response[header_offs + 1] == 0xFF) { //find frame preamble
            header = response + header_offs; //header preamble found
            break;
        }
        header_offs++;
    }

    if (!header) {
        //invalid packet
        listen = false;
        return;
    }

    //check for ack frame
    if (header[2] == 0x00 && header[3] == 0xFF) {
        //ack detected
        return;
    }

    if (header[2] == 0x00 || header[2] == 0xFF) {
        //ignore frame type
        listen = false;
        return;
    }

    uint8_t data_len = header[2];
    uint8_t data_lcs = header[3];
    data_lcs += data_len;

    if (data_lcs) {
        //checksum wrong
        listen = false;
        return;
    }

    if (data_len <= PN532_FRAME_IDENTIFIER_LEN) {
        //ingore frame type
        listen = false;
        return;
    }

    //frame layout: <header><frame_identifier><data><data_checksum>
    uint8_t *frame_identifier = header + PN532_FRAME_HEADER_LEN;
    uint8_t *data = frame_identifier + PN532_FRAME_IDENTIFIER_LEN;
    uint8_t *data_dcs = frame_identifier + data_len;

    if (data_dcs - response >= frame_len) {
        DBUGLN(F("[rfid] Did not read sufficient bytes. Abort"));
        listen = false;
        return;
    }

    uint8_t data_checksum = *data_dcs;
    for (uint8_t *i = frame_identifier; i != data_dcs; i++) {
        data_checksum += *i;
    }

    if (data_checksum) {
        //wrong checksum
        listen = false;
        return;
    }

    if (frame_identifier[0] != 0xD5) {
        //ignore frame type
        listen = false;
        return;
    }

    uint8_t cmd_code = data[0];

    if (cmd_code == PN532_CMD_SAMCONFIGURATION_RESPONSE) {
        //success
        DBUGLN(F("[rfid] connection to PN532 active"));
        status = DeviceStatus::ACTIVE;
        lastResponse = millis();

    } else if (cmd_code == PN532_CMD_INAUTOPOLL_RESPONSE) {

        /*
         * see NXP manual, page 145
         */

        if (data_len < 3 || data[1] == 0) {
            hasContact = false;
            listen = false;
            return;
        }

        if (data_len < 10) {
            listen = false;
            return;
        }

        uint8_t card_type = data[2];
        uint8_t targetDataLen = data[3];
        uint8_t uidLen = data[8];

        if (data_len - 5 < targetDataLen || targetDataLen - 5 < uidLen) {
            DBUGLN(F("[rfid] INAUTOPOLL format err"));
            listen = false;
            return;
        }

        lastResponse = millis(); //successfully read

        if (hasContact) {
            //valid card already scanned the last time; nothing to do
            listen = false;
            return;
        }

        String uid = String('\0');
        uid.reserve(2*uidLen);

        for (uint8_t i = 0; i < uidLen; i++) {
            uint8_t uid_i = data[9 + i];
            uint8_t lhw = uid_i / 0x10;
            uint8_t rhw = uid_i % 0x10;
            uid += (char) (lhw <= 9 ? lhw + '0' : lhw%10 + 'a');
            uid += (char) (rhw <= 9 ? rhw + '0' : rhw%10 + 'a');
        }

        DBUG(F("[rfid] found card! type = "));
        DBUG(card_type);
        DBUG(F(", uid = "));
        DBUG(uid);
        DBUGLN(F(" end"));
        (void) card_type;

        onCardDetected(uid);
        hasContact = true;

    } else {
        DBUG(F("[rfid] unknown response; cmd_code = "));
        DBUGLN(cmd_code);
    }

    listen = false;
    return;
}

PN532 pn532;

#endif
