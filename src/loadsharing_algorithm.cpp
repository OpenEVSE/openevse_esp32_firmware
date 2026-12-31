/*
 * MIT License
 * Copyright (c) 2025 Jeremy Poulter
 *
 * Load Sharing Allocation Algorithm - "Equal Share with Minimums"
 */

#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_LOADSHARING_ALGORITHM)
#undef ENABLE_DEBUG
#endif

#include "debug.h"
#include "loadsharing_algorithm.h"
#include <algorithm>
#include <cmath>

namespace {

// How far a reported current may sit below the offered pilot while the EV is
// still taken to be using all of it. Covers ammeter calibration error and EVs
// that draw a little under the pilot; the proportional part covers gain error.
constexpr double kDemandToleranceA = 1.5;
constexpr double kDemandToleranceRatio = 0.10;

// Allocation cycles to wait after an offer changes before trusting the gap
// between it and the measured current: EVs ramp up slowly, and back off within
// a few seconds.
constexpr uint8_t kDemandOfferIncreaseHoldoff = 6;
constexpr uint8_t kDemandOfferDecreaseHoldoff = 2;

double demandTolerance(double offered_current) {
  return std::max(kDemandToleranceA, offered_current * kDemandToleranceRatio);
}

void resetLoadSharingDemandState(LoadSharingDemandState& state) {
  state.active = false;
  state.demand_cap = 0.0;
  state.reference_gap = 0.0;
  state.detection_holdoff = 0;
}

} // namespace

double applyLoadSharingDemandCap(LoadSharingDemandState& state,
                                 double configured_max,
                                 double measured_current,
                                 double offered_current,
                                 double min_current,
                                 bool charging,
                                 bool demanding)
{
  if (!demanding || configured_max <= 0) {
    resetLoadSharingDemandState(state);
    state.was_charging = false;
    state.last_offered = 0.0;
    return configured_max;
  }

  if (charging != state.was_charging) {
    resetLoadSharingDemandState(state);
  }
  state.was_charging = charging;

  if (!charging) {
    state.last_offered = 0.0;
    return configured_max;
  }

  if (state.last_offered > 0) {
    if (offered_current > state.last_offered + 0.5) {
      state.detection_holdoff = kDemandOfferIncreaseHoldoff;
    } else if (offered_current < state.last_offered - 0.5) {
      state.detection_holdoff =
        std::max(state.detection_holdoff, kDemandOfferDecreaseHoldoff);
    }
  }
  state.last_offered = offered_current;

  bool settled = state.detection_holdoff == 0;
  if (!settled) {
    state.detection_holdoff--;
  }

  const double tolerance = demandTolerance(offered_current);
  // Whole amps: the pilot is an integer, so a fraction would be lost.
  const double wanted = std::ceil(measured_current + tolerance);

  if (state.active && state.demand_cap - measured_current < tolerance) {
    // The EV is using what it was given: open the cap so it can take more.
    // Not held off, so an EV that wants its share back climbs every cycle.
    state.demand_cap = wanted;
    state.reference_gap = state.demand_cap - measured_current;
  } else if (settled && offered_current > min_current &&
             (state.active || measured_current > 0)) {
    // A gap that merely follows the offer down is an error in the measurement,
    // not unused current. Cutting again on the same gap would ratchet the
    // member to its minimum, so each further cut needs the gap to have grown.
    const double gap = offered_current - measured_current;
    if (gap > std::max(tolerance, state.reference_gap) + 1.0) {
      state.active = true;
      state.demand_cap = wanted;
      state.reference_gap = gap;
    } else if (state.active) {
      state.reference_gap = std::min(state.reference_gap, gap);
    }
  }

  if (state.active && state.demand_cap >= configured_max) {
    resetLoadSharingDemandState(state);
  }
  if (!state.active) {
    return configured_max;
  }

  // Never cap below the minimum offerable pilot: the EVSE cannot physically
  // offer less than min_current, and doing so makes the shaper disable/sleep
  // the port, which resets this state and produces an enable/disable limit
  // cycle for near-full EVs drawing a sub-minimum taper trickle. Holding at
  // min_current keeps the port charging steadily while still releasing the
  // rest of its share to other members.
  return std::max(std::min(min_current, configured_max), state.demand_cap);
}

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
    uint32_t rotation_interval_ms)
{
  std::vector<LoadSharingAllocation> result;
  failsafe_active = false;

  if (members.empty() || group_max_current <= 0) {
    return result;
  }

  // Count offline members and compute offline reserve
  int offline_count = 0;
  double offline_reserve = 0.0;

  for (const auto& m : members) {
    LoadSharingAllocation alloc;
    alloc.setId(m.id);
    alloc.setTargetCurrent(0.0);
    alloc.setReason("idle");
    result.push_back(alloc);

    if (!m.online) {
      offline_count++;
    }
  }

  // A single offline member puts the WHOLE group into failsafe: the controller
  // cannot see what an unreachable node is drawing, so no member may keep
  // running on the assumption that the missing one is idle. In "disable" mode
  // (or with no usable safe current) everything stops; otherwise every member
  // derates to failsafe_safe_current below.
  if (offline_count > 0 &&
      (failsafe_mode == "disable" || failsafe_safe_current <= 0)) {
    failsafe_active = true;
    for (auto& alloc : result) {
      alloc.setTargetCurrent(0.0);
      alloc.setReason("failsafe_disabled");
    }
    DBUGF("LoadSharing: Failsafe DISABLE mode - %d offline member(s), all allocations set to 0", offline_count);
    return result;
  }

  // Group-wide failsafe derate. An offline member is assumed to be drawing
  // failsafe_peer_assumed_current (it applies its own member failsafe locally,
  // see checkMemberFailsafe) so that is reserved off the top, and every
  // remaining member is capped at failsafe_safe_current instead of soaking up
  // the leftover budget.
  bool group_failsafe = false;
  double member_ceiling = -1.0;  // < 0 means "no ceiling"
  if (offline_count > 0) {
    offline_reserve = offline_count * failsafe_peer_assumed_current;
    failsafe_active = true;
    group_failsafe = true;
    member_ceiling = failsafe_safe_current;
    DBUGF("LoadSharing: Group failsafe - %d offline member(s), reserving %.1fA, "
          "capping every member at %.1fA",
          offline_count, offline_reserve, failsafe_safe_current);
  }

  // Effective maximum per member, after any group failsafe derate.
  std::vector<double> eff_max(members.size(), 0.0);
  for (size_t i = 0; i < members.size(); i++) {
    eff_max[i] = member_ceiling >= 0
                   ? std::min(members[i].max_current, member_ceiling)
                   : members[i].max_current;
  }

  // Compute available current
  double I_avail = (group_max_current * safety_factor) - offline_reserve;
  if (I_avail < 0) {
    I_avail = 0;
  }

  DBUGF("LoadSharing: I_avail=%.1fA (max=%.1f, safety=%.2f, offline_reserve=%.1f)",
        I_avail, group_max_current, safety_factor, offline_reserve);

  // Build list of demanding online members (indices into result/members).
  //
  // Members that are connected but NOT charging (EVSE state B) get their
  // minimum reserved via the shaper so the EV can start on demand, but this
  // does NOT consume the shared budget: a connected EV draws no real current,
  // so charging peers keep their full share. Once the EV starts drawing
  // (state C) it becomes "charging" and normal load sharing resumes.
  // ponytail: intentional over-allocation, bounded by (connected members * min_current)
  std::vector<size_t> demanding_indices;
  for (size_t i = 0; i < members.size(); i++) {
    if (!members[i].online) {
      continue;
    }
    if (!members[i].demanding) {
      // Keep-awake minimum for an idle member.
      //
      // Offering 0 A makes the shaper claim EvseState::Disabled, which puts the
      // port to sleep -- and a sleeping port reports no vehicle, so the member
      // can never become demanding again. That deadlock meant load sharing was
      // only safe to enable *after* charging had started; it must be safe to
      // leave on permanently, so an idle member is offered its minimum instead.
      //
      // Like connected_min (see below) this sits OUTSIDE the shared budget and
      // is physically 0 A: an idle member has no vehicle drawing current. Once
      // a vehicle is plugged in the member becomes connected, then charging,
      // and joins the shared budget on the next cycle.
      double idle_min = std::min(members[i].min_current, eff_max[i]);
      result[i].setTargetCurrent(idle_min);
      result[i].setReason(group_failsafe ? "failsafe_safe_current" : "idle");
      continue;
    }
    if (members[i].charging) {
      demanding_indices.push_back(i);
    } else {
      double connected_min = std::min(members[i].min_current, eff_max[i]);
      result[i].setTargetCurrent(connected_min);
      result[i].setReason(group_failsafe ? "failsafe_safe_current" : "connected_min");
    }
  }

  if (demanding_indices.empty()) {
    DBUGLN("LoadSharing: No charging members, only connected minimums (if any)");
    return result;
  }

  // Sort demanding members by priority (lower value = higher priority),
  // then by id for a deterministic order within equal priority.
  std::sort(demanding_indices.begin(), demanding_indices.end(),
    [&members](size_t a, size_t b) -> bool {
      if (members[a].priority != members[b].priority) {
        return members[a].priority < members[b].priority;
      }
      return members[a].id < members[b].id;
    });

  // Time-slice equal-priority members under scarcity: advance a rotation
  // offset every rotation_interval and rotate each equal-priority run of
  // the demanding list by it. With ample budget the reorder is harmless
  // (equal-share is order-insensitive); under scarcity it moves the front
  // of the line so the same peer doesn't starve indefinitely.
  if (rotation_interval_ms > 0 && demanding_indices.size() > 1) {
    if (!rotation.initialized) {
      rotation.initialized = true;
      rotation.last_rotation_ms = now_ms;
    } else if ((uint32_t)(now_ms - rotation.last_rotation_ms) >= rotation_interval_ms) {
      rotation.offset++;
      rotation.last_rotation_ms = now_ms;
    }

    size_t runStart = 0;
    while (runStart < demanding_indices.size()) {
      size_t runEnd = runStart + 1;
      while (runEnd < demanding_indices.size() &&
             members[demanding_indices[runEnd]].priority ==
             members[demanding_indices[runStart]].priority) {
        runEnd++;
      }
      size_t runLen = runEnd - runStart;
      if (runLen > 1 && (rotation.offset % runLen) != 0) {
        std::rotate(demanding_indices.begin() + runStart,
                    demanding_indices.begin() + runStart + (rotation.offset % runLen),
                    demanding_indices.begin() + runEnd);
      }
      runStart = runEnd;
    }
  }

  // Compute total minimum current needed
  double total_min = 0.0;
  for (size_t idx : demanding_indices) {
    total_min += std::min(members[idx].min_current, eff_max[idx]);
  }

  DBUGF("LoadSharing: %u demanding member(s), total_min=%.1fA, I_avail=%.1fA",
        (unsigned int)demanding_indices.size(), total_min, I_avail);

  if (I_avail >= total_min) {
    // Enough for all minimums - assign min + equal share of remainder
    double remainder = I_avail - total_min;
    size_t num_demanding = demanding_indices.size();

    // Iterative distribution: distribute remainder equally, cap at max, redistribute
    std::vector<double> allocations(members.size(), 0.0);

    // First pass: assign minimums
    for (size_t idx : demanding_indices) {
      allocations[idx] = std::min(members[idx].min_current, eff_max[idx]);
    }

    // Distribute remainder iteratively (handles max capping)
    double remaining = remainder;
    std::vector<size_t> uncapped = demanding_indices;

    while (remaining > 0.01 && !uncapped.empty()) {
      double share = remaining / uncapped.size();
      double leftover = 0.0;
      std::vector<size_t> still_uncapped;

      for (size_t idx : uncapped) {
        double proposed = allocations[idx] + share;
        if (proposed > eff_max[idx]) {
          leftover += proposed - eff_max[idx];
          allocations[idx] = eff_max[idx];
        } else {
          allocations[idx] = proposed;
          still_uncapped.push_back(idx);
        }
      }

      remaining = leftover;
      uncapped = still_uncapped;
    }

    // Write results
    for (size_t idx : demanding_indices) {
      result[idx].setTargetCurrent(allocations[idx]);
      result[idx].setReason(group_failsafe ? "failsafe_safe_current" : "equal_share");
    }

  } else {
    // Not enough for all minimums - select deterministic subset
    DBUGLN("LoadSharing: Insufficient capacity for all minimums, selecting subset");

    double budget = I_avail;
    for (size_t idx : demanding_indices) {
      double required_min = std::min(members[idx].min_current, eff_max[idx]);
      if (budget >= required_min) {
        result[idx].setTargetCurrent(required_min);
        result[idx].setReason(group_failsafe ? "failsafe_safe_current" : "min_subset");
        budget -= required_min;
      } else {
        result[idx].setTargetCurrent(0.0);
        result[idx].setReason("insufficient");
      }
    }
  }

  // Mark offline members
  for (size_t i = 0; i < members.size(); i++) {
    if (!members[i].online) {
      result[i].setReason("offline");
    }
  }

  return result;
}
