/*
 * Author: Oliver Norin
 *         Matthias Akstaller
 */

#ifndef RFIDTASK_H
#define RFIDTASK_H

#include <ArduinoJson.h>
#include <MicroTasks.h>

#include "evse_man.h"
#include "rfid_hw.h"

class RfidReader {
public:
    virtual ~RfidReader() = default;
    virtual void setOnCardDetected(std::function<void(String&)> onCardDet) = 0;
    virtual bool readerFailure() = 0;
    // True when a reader is physically present on the bus, independent of
    // whether RFID is enabled (so the UI can show "reader found / not found").
    virtual bool readerPresent() = 0;
    // Actively re-check for the reader (e.g. at timer-window start) — the
    // boot-time result can false-negative and would otherwise never recover.
    virtual bool probeReader() { return readerPresent(); }
    // Drive scanning even when global RFID is off (timer-window use-case).
    virtual void setTimerScanning(bool active) = 0;

    // Stable hardware id ("pn532", "rc522", "clrc663"); "" when none.
    virtual const char *readerType() { return ""; }
    // Bring the bus up and check for the chip WITHOUT starting to scan, so a
    // multi-reader build can try each driver in turn.
    virtual bool detect() { return probeReader(); }
    // Start / stop the driver's scanning task. stop() also turns the RF field
    // off; the bus stays up for a later detect().
    virtual void start() {}
    virtual void stop() {}
};

class RfidReaderNullDevice : public RfidReader {
public:
    void setOnCardDetected(std::function<void(String&)> onCardDet) override {}
    bool readerFailure() override;
    bool readerPresent() override { return false; }
    void setTimerScanning(bool active) override {}
};

class RfidTask : public MicroTasks::Task {
    private:
        EvseManager *_evse;
        RfidReader *_rfid;
        bool waitingForTag = false;
        unsigned long waitingBegin = 0;
        void scanCard(String& uid);
        String authenticatedTag {'\0'};
        ulong authentication_timestamp {0};
        boolean isAuthenticated();
        bool authenticationTimeoutExpired();
        void resetAuthentication();
        void setAuthentication(String& tag);

        /*
         * SAE J1772 state
         */
        bool vehicleConnected = false;

        bool _timer_required = false;  // true while a scheduler timer window requires RFID auth

        void updateEvseClaim();

        std::function<bool(const String& idTag)> *onCardScanned {nullptr};

    protected:
        void setup();
        unsigned long loop(MicroTasks::WakeReason reason);

    public:
        RfidTask();
        void begin(EvseManager &evse, RfidReader &rfid);
        void waitForTag();

        String getAuthenticatedTag();
        bool communicationFails();
        bool readerPresent();
        bool probeReader();
        const char *readerType();

        void setOnCardScanned(std::function<bool(const String& idTag)> *onCardScanned);

        // Enable/disable timer-controlled RFID enforcement
        void setTimerRequired(bool required);
};

extern RfidReaderNullDevice rfidNullDevice;

extern RfidTask rfid;

#endif
