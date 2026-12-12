#ifndef REPLUG_DETECTOR_H
#define REPLUG_DETECTOR_H

// Detects the vehicle being unplugged and plugged back in within a few
// seconds. With `replug_override` on, EvseManager treats that as a request to
// charge now and raises a manual override (idea: lincomatic, #1437).
//
// Fed every EVSE state update. It only trusts the vehicle-connected flag in
// states where the controller is watching the pilot: while DISABLED the plug
// cannot be seen and the vehicle reads as not connected, so a pause must not
// look like an unplug, and a fault or a restart is not one either.

#include <stdint.h>

// Longest gap between unplug and replug that counts.
#define REPLUG_WINDOW_MS 3500UL

// The OPENEVSE_STATE_* values used here, repeated so the detector builds
// without the OpenEVSE library. evse_monitor.cpp asserts they match.
#define REPLUG_STATE_NOT_CONNECTED 1
#define REPLUG_STATE_CONNECTED     2
#define REPLUG_STATE_CHARGING      3
#define REPLUG_STATE_SLEEPING      254
#define REPLUG_STATE_DISABLED      255

class ReplugDetector
{
  private:
    bool _known = false;      // _connected holds a trusted reading
    bool _connected = false;
    bool _unplugged = false;  // an unplug was seen at _unpluggedAt
    uint32_t _unpluggedAt = 0;

    static bool plugSensed(uint8_t evseState) {
      return REPLUG_STATE_NOT_CONNECTED == evseState ||
             REPLUG_STATE_CONNECTED == evseState ||
             REPLUG_STATE_CHARGING == evseState ||
             REPLUG_STATE_SLEEPING == evseState;
    }

  public:
    // Forget what has been seen, e.g. when the controller restarts.
    void reset() {
      _known = false;
      _unplugged = false;
    }

    // True when this update completes an unplug and replug inside the window.
    bool update(uint8_t evseState, bool connected, uint32_t now) {
      if(!plugSensed(evseState)) {
        reset();
        return false;
      }

      bool replugged = false;
      if(_known && _connected && !connected) {
        _unplugged = true;
        _unpluggedAt = now;
      } else if(_known && !_connected && connected && _unplugged) {
        replugged = (uint32_t)(now - _unpluggedAt) < REPLUG_WINDOW_MS;
        _unplugged = false;
      }

      _known = true;
      _connected = connected;
      return replugged;
    }
};

#endif // REPLUG_DETECTOR_H
