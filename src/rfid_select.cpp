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

#define DETECT_RETRY_MS   5000UL
#define IDLE_LOOP_MS      1000

void RfidReaderSelect::add(RfidReader &reader) {
    if (_count < RFID_SELECT_MAX_READERS) {
        _readers[_count++] = &reader;
        reader.setOnCardDetected(_onCardDetected);
    }
}

void RfidReaderSelect::begin() {
    // Select at boot (detecting in auto mode) even with RFID disabled, so the
    // UI can say which reader is fitted before the feature is switched on.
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
    for (uint8_t i = 0; i < _count; i++) {
        if (_readers[i]->detect()) {
            DBUGF("[rfid] auto-detected %s", _readers[i]->readerType());
            activate(_readers[i]);
            return true;
        }
    }
    _next_detect = millis() + DETECT_RETRY_MS;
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

void RfidReaderSelect::notifyConfigChanged(bool typeChanged) {
    if (typeChanged) {
        _reselect = true;
    }
    // An rfid_enabled switch-on should start auto-detection right away.
    _next_detect = 0;
    MicroTask.wakeTask(this);
}

unsigned long RfidReaderSelect::loop(MicroTasks::WakeReason reason) {
    (void)reason;

    if (_reselect) {
        apply();
        return IDLE_LOOP_MS;
    }

    if (!_active && autoMode() && (config_rfid_enabled() || _timer_scanning)) {
        if (_next_detect == 0 || (long)(millis() - _next_detect) >= 0) {
            detectNow();
        }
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
    // Same as the null device: RFID on with no reader is a failure.
    return config_rfid_enabled();
}

bool RfidReaderSelect::readerPresent() {
    return _active && _active->readerPresent();
}

bool RfidReaderSelect::probeReader() {
    if (!_active && autoMode()) {
        detectNow();
    }
    return _active && _active->probeReader();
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
