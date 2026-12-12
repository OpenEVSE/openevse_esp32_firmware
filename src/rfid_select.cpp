/*
 * Runtime RFID hardware selection — see rfid_select.h.
 *
 * Author: OpenEVSE contributors
 */

#include "rfid_select.h"

#if defined(RFID_MULTI_READER)

#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_NFCREADER)
#undef ENABLE_DEBUG
#endif

#include "app_config.h"
#include "debug.h"
#include "event.h"

// Auto mode: a fixed number of detection passes after boot (or after
// rfid_type is changed), then stop. Readers are not hot-pluggable — one that
// isn't found in this window needs a reboot. The window allows for a reader
// that powers up slowly, without probing the buses forever on a board that
// has none fitted.
#define DETECT_ATTEMPTS      5
#define DETECT_INTERVAL_MS   2000UL
#define IDLE_LOOP_MS         1000

void RfidReaderSelect::add(RfidReader &reader) {
    if (_count < RFID_SELECT_MAX_READERS) {
        _readers[_count++] = &reader;
        reader.setOnCardDetected(_onCardDetected);
    }
}

void RfidReaderSelect::begin() {
    // Select at boot (detecting in auto mode) even with RFID disabled, so the
    // UI can say which reader is fitted before the feature is switched on.
    // Turning RFID on later does not detect again.
    apply();
    MicroTask.startTask(this);
    // From here on selection changes are pushed to web/MQTT clients; at boot
    // those aren't up yet, and /status reports the result anyway.
    _notify = true;
}

RfidReader *RfidReaderSelect::find(const String &type) {
    for (uint8_t i = 0; i < _count; i++) {
        if (type == _readers[i]->readerType()) {
            return _readers[i];
        }
    }
    return nullptr;
}

bool RfidReaderSelect::autoMode() {
    // Anything that isn't a compiled-in driver id (including "auto", empty, or
    // a value saved by a build with other drivers) means detect.
    return find(rfid_type) == nullptr;
}

bool RfidReaderSelect::detectNow() {
    if (_detect_left == 0) {
        return false;
    }
    _detect_left--;
    for (uint8_t i = 0; i < _count; i++) {
        if (_readers[i]->detect()) {
            DBUGF("[rfid] auto-detected %s", _readers[i]->readerType());
            activate(_readers[i]);
            return true;
        }
    }
    if (_detect_left > 0) {
        _next_detect = millis() + DETECT_INTERVAL_MS;
    } else {
        DBUGLN("[rfid] no reader found, auto-detection stopped until reboot");
    }
    return false;
}

void RfidReaderSelect::activate(RfidReader *reader) {
    _active = reader;
    _active->setTimerScanning(_timer_scanning);
    _active->start();
    notifyActive();
}

void RfidReaderSelect::notifyActive() {
    if (!_notify) {
        return;
    }
    JsonDocument event;
    event["rfid_reader_type"] = readerType();
    event["rfid_reader"] = (int) readerPresent();
    event_send(event);
}

void RfidReaderSelect::apply() {
    _reselect = false;
    if (_active) {
        _active->setTimerScanning(false);
        _active->stop();
        _active = nullptr;
    }

    // Boot, or a deliberate rfid_type change: start a fresh, bounded pass.
    _detect_left = DETECT_ATTEMPTS;

    RfidReader *chosen = find(rfid_type);
    if (chosen) {
        // Explicit choice: use it even if it isn't answering right now — the
        // driver retries on its own and reports rfid_failure meanwhile.
        DBUGF("[rfid] using configured reader %s", chosen->readerType());
        chosen->detect();
        activate(chosen);
    } else if (!detectNow()) {
        notifyActive();  // nothing fitted (yet): clear a stale type in the UI
    }
}

void RfidReaderSelect::notifyConfigChanged() {
    // rfid_type changed. (Switching rfid_enabled on does not re-detect: the
    // reader found, or not found, at boot stands until reboot.)
    _reselect = true;
    MicroTask.wakeTask(this);
}

unsigned long RfidReaderSelect::loop(MicroTasks::WakeReason reason) {
    (void)reason;

    if (_reselect) {
        apply();
        return IDLE_LOOP_MS;
    }

    if (!_active && _detect_left > 0 && autoMode() &&
        (long)(millis() - _next_detect) >= 0) {
        detectNow();
    }
    return IDLE_LOOP_MS;
}

void RfidReaderSelect::setOnCardDetected(std::function<void(String &)> onCardDet) {
    _onCardDetected = onCardDet;
    for (uint8_t i = 0; i < _count; i++) {
        _readers[i]->setOnCardDetected(onCardDet);
    }
}

bool RfidReaderSelect::readerFailure() {
    if (_active) {
        return _active->readerFailure();
    }
    // Same as the null device: RFID on with no reader is a failure. So is a
    // scheduler window that is enforcing RFID (see probeReader()).
    return config_rfid_enabled() || _timer_scanning;
}

bool RfidReaderSelect::readerPresent() {
    return _active && _active->readerPresent();
}

bool RfidReaderSelect::probeReader() {
    if (_active) {
        return _active->probeReader();
    }
    if (_detect_left > 0 && autoMode()) {
        // Still inside the boot detection window (a scheduler RFID window can
        // start here). Try a pass now; if detection is still unresolved,
        // report a reader so the caller enforces RFID rather than skipping it
        // -- fail closed for access control. setTimerScanning() is kept and
        // handed to the reader if one is found. Once the passes run out with
        // nothing found this returns false. It never restarts detection.
        if (detectNow()) {
            // detect() has just answered; don't probe again -- a second
            // transaction that NACKs would make the scheduler skip RFID.
            return true;
        }
        return _detect_left > 0;
    }
    return false;
}

void RfidReaderSelect::setTimerScanning(bool active) {
    _timer_scanning = active;
    if (_active) {
        _active->setTimerScanning(active);
    }
    MicroTask.wakeTask(this);
}

RfidReaderSelect rfidSelect;

#endif
