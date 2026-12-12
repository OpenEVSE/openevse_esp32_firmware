// Host-side tests for LogBudget (log_budget.h), the per-second cap on
// Mongoose's log output. Crash service #33: when a reply's send buffer could
// not grow, Mongoose logged an error for every byte that followed, each one a
// blocking UART write, until loopTask tripped the task watchdog.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "log_budget.h"

TEST_CASE("output within the budget is all allowed") {
  LogBudget budget(10, 1000);
  for (int i = 0; i < 10; i++) {
    CHECK(budget.allow(5));
  }
}

TEST_CASE("output beyond the budget in one window is dropped") {
  LogBudget budget(10, 1000);
  for (int i = 0; i < 10; i++) {
    budget.allow(5);
  }
  CHECK_FALSE(budget.allow(5));
  CHECK_FALSE(budget.allow(999));
}

TEST_CASE("the budget refills once the window has passed") {
  LogBudget budget(10, 1000);
  for (int i = 0; i < 11; i++) {
    budget.allow(100);
  }
  CHECK_FALSE(budget.allow(1099));
  CHECK(budget.allow(1100));
}

TEST_CASE("the window survives millis() wrapping") {
  LogBudget budget(2, 1000);
  CHECK(budget.allow(0xFFFFFF00UL));
  CHECK(budget.allow(0xFFFFFF00UL));
  CHECK_FALSE(budget.allow(0xFFFFFFF0UL));
  CHECK(budget.allow(0x000002F0UL));
}

TEST_CASE("dropped output is counted so it can be reported") {
  LogBudget budget(1, 1000);
  budget.allow(0);
  budget.allow(0);
  budget.allow(0);
  CHECK(budget.dropped() == 2);
}
