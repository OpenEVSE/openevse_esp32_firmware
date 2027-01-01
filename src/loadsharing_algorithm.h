#ifndef LOADSHARING_ALGORITHM_H
#define LOADSHARING_ALGORITHM_H

#include <vector>
#include <Arduino.h>
#include "loadsharing_types.h"

/**
 * @brief Input for a single member in the allocation computation.
 */
struct AllocationInput {
  String id;           // Device ID or hostname
  String host;         // Hostname for allocation delivery
  bool online;         // Is peer currently reachable?
  bool demanding;      // Wants current (vehicle connected and charging enabled)
  bool charging;       // Vehicle is actively charging (state C), not just connected (state B)
  double min_current;  // Minimum current for this EVSE (amps)
  double max_current;  // Maximum current (pilot limit, amps)
  int priority;        // Priority (lower = higher priority)
};

/**
 * @brief Rotation state for time-slicing equal-priority members under scarcity.
 *
 * Persisted by the caller across allocation computations. The offset advances
 * once per rotation_interval and reorders each equal-priority run of the
 * demanding list so the same peer does not starve indefinitely.
 */
struct LoadSharingRotationState {
  uint32_t offset = 0;
  bool initialized = false;
  uint32_t last_rotation_ms = 0;
};

/**
 * @brief Persistent per-member demand cap for under-drawing EVs.
 */
struct LoadSharingDemandState {
  bool active = false;
  double demand_cap = 0.0;       // Most this member is offered while active (whole amps)
  double reference_gap = 0.0;    // Offered minus measured that is already accounted for
  bool was_charging = false;
  double last_offered = 0.0;
  uint8_t detection_holdoff = 0;
};

/**
 * @brief Cap a member at what its EV is using, so others can have the rest.
 *
 * The measured current is not exact: ammeters are out of calibration by up to
 * an amp or so, and some EVs draw a little under the pilot. So:
 *  - a shortfall within a tolerance (1.5 A, or 10% of the offer if larger) is
 *    never treated as unused current;
 *  - the cap always sits at least that tolerance above the measured current,
 *    so an EV that wants more draws into the headroom and the cap opens again,
 *    up to the member's fair share;
 *  - a member is only cut further if its shortfall grows. One that merely
 *    follows the offer down is not cut a second time, however large its error.
 *
 * @param state Per-member demand state persisted by the caller
 * @param configured_max Member's configured maximum current (amps)
 * @param measured_current Measured charge current (amps, not the mA of /status)
 * @param offered_current Previous allocation target offered to this member (amps)
 * @param min_current Member minimum current (amps)
 * @param charging True when the member is actively charging (state C)
 * @param demanding True when the member wants current (vehicle connected,
 *        online) and there is another member to share with
 * @return Effective max_current for allocation input
 */
double applyLoadSharingDemandCap(LoadSharingDemandState& state,
                                 double configured_max,
                                 double measured_current,
                                 double offered_current,
                                 double min_current,
                                 bool charging,
                                 bool demanding);

/**
 * @brief Compute load sharing allocations using "Equal Share with Minimums" algorithm.
 *
 * Algorithm steps:
 * 1. If ANY member is offline the whole group enters failsafe: in "disable"
 *    mode (or with failsafe_safe_current <= 0) every allocation is 0;
 *    otherwise failsafe_peer_assumed_current is reserved per offline member AND
 *    every remaining member is capped at failsafe_safe_current.
 * 2. Compute I_avail = group_max_current * safety_factor - offline reserves
 * 3. Determine demanding online members
 * 4. If no demand: all get 0
 * 5. If enough for all minimums: allocate min + equal share of remainder (capped by max)
 * 6. If insufficient: select subset sorted by priority (lower value = higher
 *    priority), then id, until minimums fit
 * 7. Under scarcity, rotate the front of each equal-priority run every
 *    rotation_interval_ms so equal-priority members time-slice instead of the
 *    lowest id starving the rest (rotation_interval_ms == 0 disables this).
 *
 * @param members Input list of all group members (including self)
 * @param group_max_current Total circuit limit (amps)
 * @param safety_factor Safety multiplier (0-1)
 * @param failsafe_peer_assumed_current Conservative current for offline peers (amps)
 * @param failsafe_safe_current Per-member ceiling while the group is in
 *        failsafe (amps); <= 0 is treated as "disable"
 * @param failsafe_mode "safe_current" or "disable"
 * @param[out] failsafe_active Set to true if failsafe mode is engaged
 * @param[in,out] rotation Rotation state persisted across calls (see below)
 * @param now_ms Current time in milliseconds (millis() in firmware, sim time in tests)
 * @param rotation_interval_ms Rotation period in ms; 0 disables rotation
 * @return Per-member allocation results
 *
 * @note Rotation only reorders the demanding list; the allocation math is
 *       unchanged. With ample budget the reorder is harmless (equal-share is
 *       order-insensitive). rotation_interval_ms == 0 disables rotation.
 */
std::vector<LoadSharingAllocation> computeAllocations(
    const std::vector<AllocationInput>& members,
    double group_max_current,
    double safety_factor,
    double failsafe_peer_assumed_current,
    double failsafe_safe_current,
    const String& failsafe_mode,
    bool& failsafe_active,
    LoadSharingRotationState& rotation,
    uint32_t now_ms,
    uint32_t rotation_interval_ms
);

#endif // LOADSHARING_ALGORITHM_H
