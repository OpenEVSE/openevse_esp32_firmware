// Host-side tests for ReplugDetector (replug_detector.h): unplugging the
// vehicle and plugging it back in within a few seconds is a deliberate
// gesture, and the detector reports it.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "replug_detector.h"

static const uint8_t NOT_CONNECTED = REPLUG_STATE_NOT_CONNECTED;
static const uint8_t CONNECTED = REPLUG_STATE_CONNECTED;
static const uint8_t CHARGING = REPLUG_STATE_CHARGING;
static const uint8_t SLEEPING = REPLUG_STATE_SLEEPING;
static const uint8_t DISABLED = REPLUG_STATE_DISABLED;
static const uint8_t STARTING = 0;
static const uint8_t GFI_FAULT = 6;

TEST_CASE("a replug inside the window is reported once") {
  ReplugDetector d;
  CHECK_FALSE(d.update(CONNECTED, true, 1000));
  CHECK_FALSE(d.update(NOT_CONNECTED, false, 5000));
  CHECK(d.update(CONNECTED, true, 5000 + REPLUG_WINDOW_MS - 1));
  CHECK_FALSE(d.update(CHARGING, true, 9000));
}

TEST_CASE("a replug after the window is not reported") {
  ReplugDetector d;
  d.update(CONNECTED, true, 1000);
  d.update(NOT_CONNECTED, false, 5000);
  CHECK_FALSE(d.update(CONNECTED, true, 5000 + REPLUG_WINDOW_MS));
}

TEST_CASE("a replug while sleeping is reported") {
  // The case the feature exists for: a timer or eco mode is holding the
  // station asleep with the vehicle plugged in.
  ReplugDetector d;
  d.update(SLEEPING, true, 1000);
  d.update(SLEEPING, false, 2000);
  CHECK(d.update(SLEEPING, true, 3000));
}

TEST_CASE("the first plug-in after boot is not a replug") {
  ReplugDetector d;
  CHECK_FALSE(d.update(STARTING, false, 100));
  CHECK_FALSE(d.update(NOT_CONNECTED, false, 200));
  CHECK_FALSE(d.update(CONNECTED, true, 300));
}

TEST_CASE("a vehicle already plugged in at boot is not a replug") {
  ReplugDetector d;
  CHECK_FALSE(d.update(CONNECTED, true, 100));
}

TEST_CASE("a pause that disables the station is not an unplug") {
  // While DISABLED the controller cannot see the plug, so the vehicle reads
  // as not connected. Pause and resume must not look like a replug.
  ReplugDetector d;
  d.update(CHARGING, true, 1000);
  CHECK_FALSE(d.update(DISABLED, false, 2000));
  CHECK_FALSE(d.update(CONNECTED, true, 3000));
}

TEST_CASE("disabling the station cancels an unplug in progress") {
  ReplugDetector d;
  d.update(CONNECTED, true, 1000);
  d.update(NOT_CONNECTED, false, 2000);
  d.update(DISABLED, false, 2500);
  CHECK_FALSE(d.update(NOT_CONNECTED, false, 2600));
  CHECK_FALSE(d.update(CONNECTED, true, 3000));
}

TEST_CASE("a fault cancels an unplug in progress") {
  ReplugDetector d;
  d.update(CONNECTED, true, 1000);
  d.update(NOT_CONNECTED, false, 2000);
  d.update(GFI_FAULT, false, 2500);
  CHECK_FALSE(d.update(CONNECTED, true, 3000));
}

TEST_CASE("a controller restart is not a replug") {
  // The controller reports not connected for a moment as it boots.
  ReplugDetector d;
  d.update(CONNECTED, true, 1000);
  d.reset();
  CHECK_FALSE(d.update(NOT_CONNECTED, false, 2000));
  CHECK_FALSE(d.update(CONNECTED, true, 2100));
}

TEST_CASE("the window survives millis() rollover") {
  ReplugDetector d;
  uint32_t unplugged = 0xFFFFFFFFUL - 500;
  d.update(CONNECTED, true, unplugged - 1000);
  d.update(NOT_CONNECTED, false, unplugged);
  CHECK(d.update(CONNECTED, true, unplugged + 1500));
}

TEST_CASE("each replug is judged from its own unplug") {
  ReplugDetector d;
  d.update(CONNECTED, true, 1000);
  d.update(NOT_CONNECTED, false, 2000);
  CHECK_FALSE(d.update(CONNECTED, true, 60000));
  d.update(NOT_CONNECTED, false, 61000);
  CHECK(d.update(CONNECTED, true, 62000));
}
