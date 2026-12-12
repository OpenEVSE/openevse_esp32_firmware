#ifndef LOG_BUDGET_H
#define LOG_BUDGET_H

#include <stdint.h>

// Caps how much log output may be written per time window.
//
// Mongoose logs through a per-character callback that writes to the debug
// UART, and a UART write blocks once its transmit buffer is full. When the
// heap is too fragmented for a reply's send buffer to grow, Mongoose logs an
// error for every byte the reply tries to add, so serialising one JSON reply
// produced tens of kilobytes of identical lines. At 115200 baud that held
// loopTask for longer than the 5 s task watchdog (crash service #33). With a
// budget, a burst costs at most `budget` characters per window and the rest
// is dropped and counted.
class LogBudget
{
  public:
    LogBudget(uint32_t budget, uint32_t windowMs) :
      _budget(budget), _windowMs(windowMs), _windowStart(0), _used(0),
      _dropped(0), _started(false)
    {
    }

    // True if one more character may be written at time `now` (millis()).
    bool allow(uint32_t now)
    {
      if(!_started || (uint32_t)(now - _windowStart) >= _windowMs) {
        _started = true;
        _windowStart = now;
        _used = 0;
      }
      if(_used >= _budget) {
        _dropped++;
        return false;
      }
      _used++;
      return true;
    }

    // Characters refused since start-up.
    uint32_t dropped() const { return _dropped; }

  private:
    uint32_t _budget;
    uint32_t _windowMs;
    uint32_t _windowStart;
    uint32_t _used;
    uint32_t _dropped;
    bool _started;
};

#endif // LOG_BUDGET_H
