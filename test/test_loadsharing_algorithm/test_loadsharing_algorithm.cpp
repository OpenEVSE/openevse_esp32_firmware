#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include <algorithm>
#include <cmath>
#include "loadsharing_algorithm.h"

static AllocationInput member(const char* id, bool online = true,
                              int priority = 0, double min = 6,
                              double max = 32) {
  AllocationInput input;
  input.id = id;
  input.host = id;
  input.online = online;
  input.demanding = true;
  input.charging = true;
  input.min_current = min;
  input.max_current = max;
  input.priority = priority;
  return input;
}

static std::vector<LoadSharingAllocation> allocate(
    const std::vector<AllocationInput>& members, double budget,
    const char* mode = "safe_current", unsigned long now = 0,
    unsigned long rotation_interval = 0, double safe_current = 6.0) {
  bool failsafe = false;
  static LoadSharingRotationState rotation;
  rotation = LoadSharingRotationState();
  return computeAllocations(members, budget, 1.0, 6.0, safe_current, mode,
                            failsafe, rotation, now, rotation_interval);
}

TEST_CASE("empty and unconfigured groups return no allocations") {
  CHECK(allocate({}, 32).empty());
  CHECK(allocate({member("a")}, 0).empty());
  CHECK(allocate({member("a")}, -1).empty());
}

TEST_CASE("result contains each member exactly once") {
  auto result = allocate({member("a"), member("b"), member("c")}, 32);
  REQUIRE(result.size() == 3);
  CHECK(result[0].getId() == "a");
  CHECK(result[1].getId() == "b");
  CHECK(result[2].getId() == "c");
}

TEST_CASE("priority selects a deterministic minimum subset") {
  auto result = allocate({member("b", true, 10), member("a", true, 0)}, 6);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(0));
  CHECK(result[0].getReason() == "insufficient");
  CHECK(result[1].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[1].getReason() == "min_subset");
}

TEST_CASE("one offline member derates the whole group to safe current") {
  // A single unreachable member must not leave the online members soaking up
  // the remaining budget: the controller cannot see what the missing node is
  // drawing, so everyone falls back to failsafe_safe_current.
  auto result = allocate({member("online"), member("offline", false)}, 32);
  REQUIRE(result.size() == 2);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[0].getReason() == "failsafe_safe_current");
  CHECK(result[1].getTargetCurrent() == doctest::Approx(0));
  CHECK(result[1].getReason() == "offline");
}

TEST_CASE("group failsafe derate honours a safe current above the minimum") {
  auto result = allocate({member("online"), member("offline", false)}, 32,
                         "safe_current", 0, 0, 10.0);
  REQUIRE(result.size() == 2);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(10));
  CHECK(result[0].getReason() == "failsafe_safe_current");
}

TEST_CASE("offline reserve exhaustion never produces negative allocations") {
  auto result = allocate({member("online"), member("offline", false)}, 4);
  REQUIRE(result.size() == 2);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(0));
  CHECK(result[0].getReason() == "insufficient");
}

TEST_CASE("disable mode zeros every allocation when a peer is offline") {
  auto result = allocate(
      {member("online"), member("offline", false)}, 32, "disable");
  REQUIRE(result.size() == 2);
  for (const auto& allocation : result) {
    CHECK(allocation.getTargetCurrent() == doctest::Approx(0));
    CHECK(allocation.getReason() == "failsafe_disabled");
  }
}

TEST_CASE("a non-positive safe current is treated as disable") {
  auto result = allocate({member("online"), member("offline", false)}, 32,
                         "safe_current", 0, 0, 0.0);
  REQUIRE(result.size() == 2);
  for (const auto& allocation : result) {
    CHECK(allocation.getTargetCurrent() == doctest::Approx(0));
    CHECK(allocation.getReason() == "failsafe_disabled");
  }
}

TEST_CASE("an idle member is offered its minimum so its port stays awake") {
  // Offering 0A makes the shaper disable the port; a sleeping port reports no
  // vehicle, so the member could never become demanding again. Load sharing
  // must be safe to leave enabled while every port is idle.
  AllocationInput idle = member("idle");
  idle.demanding = false;
  idle.charging = false;
  auto result = allocate({idle}, 32);
  REQUIRE(result.size() == 1);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[0].getReason() == "idle");
}

TEST_CASE("idle keep-awake minimums stay outside the shared budget") {
  // Two idle members plus one charging: the charging member keeps the whole
  // budget because idle members physically draw 0A.
  AllocationInput idle_a = member("idle_a");
  idle_a.demanding = false;
  idle_a.charging = false;
  AllocationInput idle_b = member("idle_b");
  idle_b.demanding = false;
  idle_b.charging = false;
  auto result = allocate({idle_a, idle_b, member("charging")}, 32);
  REQUIRE(result.size() == 3);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[1].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[2].getTargetCurrent() == doctest::Approx(32));
  CHECK(result[2].getReason() == "equal_share");
}

TEST_CASE("max below minimum is capped without negative output") {
  auto result = allocate({member("a", true, 0, 6, 4)}, 32);
  REQUIRE(result.size() == 1);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(4));
}

TEST_CASE("budget equal to the minimum is allocated") {
  auto result = allocate({member("a")}, 6);
  REQUIRE(result.size() == 1);
  CHECK(result[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(result[0].getReason() == "equal_share");
}

TEST_CASE("scarcity rotation boundary survives millis rollover") {
  std::vector<AllocationInput> members = {member("a"), member("b")};
  bool failsafe = false;
  LoadSharingRotationState rotation;
  auto first = computeAllocations(
      members, 6, 1, 0, 6, "safe_current", failsafe, rotation,
      0xFFFFFF00UL, 1000);
  auto before = computeAllocations(
      members, 6, 1, 0, 6, "safe_current", failsafe, rotation,
      0x00000200UL, 1000);
  auto after = computeAllocations(
      members, 6, 1, 0, 6, "safe_current", failsafe, rotation,
      0x00000300UL, 1000);

  CHECK(first[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(before[0].getTargetCurrent() == doctest::Approx(6));
  CHECK(after[1].getTargetCurrent() == doctest::Approx(6));
}

// One allocation cycle for an EV that would draw `wants`, on a station whose
// ammeter is wrong by `offset` amps and `gain`. Returns the new cap, limited to
// `share` (what the allocator would give an uncapped member).
static double cycle(LoadSharingDemandState& state, double offered, double wants,
                    double share, double offset = 0, double gain = 1) {
  double drawn = std::min(std::floor(offered), wants);
  double cap = applyLoadSharingDemandCap(state, 40, drawn * gain + offset,
                                         offered, 6, true, true);
  return std::min(cap, share);
}

static double run(LoadSharingDemandState& state, int cycles, double offered,
                  double wants, double share, double offset = 0, double gain = 1) {
  for (int i = 0; i < cycles; i++) {
    offered = cycle(state, offered, wants, share, offset, gain);
  }
  return offered;
}

TEST_CASE("ammeter error is not mistaken for unused current") {
  for (double offset : {-1.4, -0.5, -0.3, 0.0, 0.9, 1.5}) {
    CAPTURE(offset);
    LoadSharingDemandState state;
    CHECK(run(state, 200, 20, 40, 20, offset) == doctest::Approx(20));
    CHECK_FALSE(state.active);
  }
  for (double gain : {0.92, 1.08}) {
    CAPTURE(gain);
    LoadSharingDemandState state;
    CHECK(run(state, 200, 40, 40, 40, 0, gain) == doctest::Approx(40));
  }
}

TEST_CASE("an error beyond the tolerance costs one cut, not a slide to the minimum") {
  LoadSharingDemandState state;
  double settled = run(state, 10, 20, 40, 20, -4);
  CHECK(settled >= 17);
  CHECK(run(state, 500, settled, 40, 20, -4) == doctest::Approx(settled));
}

TEST_CASE("a cut is judged only after the EV has had time to follow it") {
  // The EV still draws the old current in the cycle after a cut.
  LoadSharingDemandState state;
  double cap = applyLoadSharingDemandCap(state, 40, 16, 20, 6, true, true);
  CHECK(cap == doctest::Approx(18));
  applyLoadSharingDemandCap(state, 40, 16, cap, 6, true, true);
  for (int i = 0; i < 100; i++) {
    CHECK(applyLoadSharingDemandCap(state, 40, 14, cap, 6, true, true) ==
          doctest::Approx(18));
  }
}

TEST_CASE("two stations with opposite ammeter errors keep an equal split") {
  LoadSharingDemandState low, high;
  double a = 20, b = 20;
  for (int i = 0; i < 200; i++) {
    double cap_a = cycle(low, a, 40, 40, -0.5);
    double cap_b = cycle(high, b, 40, 40, 0.9);
    auto result = allocate({member("low", true, 0, 6, cap_a),
                            member("high", true, 0, 6, cap_b)}, 40);
    a = result[0].getTargetCurrent();
    b = result[1].getTargetCurrent();
  }
  CHECK(a == doctest::Approx(20));
  CHECK(b == doctest::Approx(20));
}

TEST_CASE("an EV limited below its offer releases the rest, keeping headroom") {
  LoadSharingDemandState state;
  double offered = run(state, 1, 20, 10, 20);
  CHECK(offered == doctest::Approx(12));
  CHECK(run(state, 200, offered, 10, 20) == doctest::Approx(12));
}

TEST_CASE("the cap follows a taper down") {
  LoadSharingDemandState state;
  double offered = 20;
  for (double wants = 18; wants > 1; wants -= 0.1) {
    offered = cycle(state, offered, wants, 20, -0.5);
  }
  CHECK(offered == doctest::Approx(6));
}

TEST_CASE("a capped EV that wants more climbs back to its full share") {
  for (double offset : {-1.4, -0.5, 0.0, 0.9}) {
    CAPTURE(offset);
    LoadSharingDemandState state;
    double offered = run(state, 20, 20, 3, 20, offset);
    CHECK(offered == doctest::Approx(6));
    CHECK(run(state, 20, offered, 40, 20, offset) == doctest::Approx(20));
  }
}

TEST_CASE("noise on the measured current does not move the cap repeatedly") {
  LoadSharingDemandState state;
  double offered = run(state, 1, 20, 10, 20);
  int changes = 0;
  for (int i = 0; i < 200; i++) {
    double next = cycle(state, offered, 10, 20, i % 2 ? 0.2 : -0.2);
    changes += next != offered;
    offered = next;
  }
  CHECK(changes <= 1);
}

TEST_CASE("a rising offer is given time to be taken up") {
  LoadSharingDemandState state;
  applyLoadSharingDemandCap(state, 40, 5.8, 6, 6, true, true);
  for (int i = 0; i < 6; i++) {
    CHECK(applyLoadSharingDemandCap(state, 40, 6, 20, 6, true, true) ==
          doctest::Approx(40));
  }
  CHECK(applyLoadSharingDemandCap(state, 40, 6, 20, 6, true, true) < 20);
}

TEST_CASE("demand cap never falls below the minimum offerable pilot") {
  // A near-full EV drawing a sub-minimum taper trickle (1.4A) must not be
  // capped below min_current: offering < min forces the shaper to disable the
  // port, which resets the state and creates an enable/disable limit cycle.
  LoadSharingDemandState state;
  CHECK(applyLoadSharingDemandCap(state, 32, 1.4, 16, 6, true, true) ==
        doctest::Approx(6.0));
  CHECK(state.active);
}

TEST_CASE("demand cap resets when member stops demanding or charging") {
  LoadSharingDemandState state;
  applyLoadSharingDemandCap(state, 32, 10, 16, 6, true, true);
  REQUIRE(state.active);
  CHECK(applyLoadSharingDemandCap(state, 32, 10, 12, 6, true, false) ==
        doctest::Approx(32));
  CHECK_FALSE(state.active);

  applyLoadSharingDemandCap(state, 32, 10, 16, 6, true, true);
  REQUIRE(state.active);
  CHECK(applyLoadSharingDemandCap(state, 32, 0, 12, 6, false, true) ==
        doctest::Approx(32));
  CHECK_FALSE(state.active);
}
