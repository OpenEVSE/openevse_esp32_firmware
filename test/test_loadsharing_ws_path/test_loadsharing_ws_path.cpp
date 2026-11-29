// Host-side tests for the load-sharing peer stream path choice
// (loadsharing_ws_path.h). Peers use the slim /loadsharing/ws stream, and
// fall back to /ws for a peer whose firmware predates it.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include <cstring>

#include "loadsharing_ws_path.h"

TEST_CASE("a peer starts on the slim stream") {
  CHECK(strcmp(loadsharing_ws_path(false), "/loadsharing/ws") == 0);
}

TEST_CASE("a peer marked legacy uses /ws") {
  CHECK(strcmp(loadsharing_ws_path(true), "/ws") == 0);
}

TEST_CASE("a slim attempt that never upgraded marks the peer legacy") {
  // Older firmware answers /loadsharing/ws with a 404, so the socket closes
  // without ever opening.
  CHECK(loadsharing_ws_fall_back(false, false));
}

TEST_CASE("a slim stream that opened and then closed stays slim") {
  // Includes an auth refusal: the server completes the 101 before closing.
  CHECK_FALSE(loadsharing_ws_fall_back(false, true));
}

TEST_CASE("a legacy peer stays legacy") {
  CHECK(loadsharing_ws_fall_back(true, false));
  CHECK(loadsharing_ws_fall_back(true, true));
}

TEST_CASE("a keepalive is due once the stream has been quiet for the interval") {
  // The shortest heartbeat timeout a group can set is 5 s.
  CHECK(LOADSHARING_WS_KEEPALIVE_MS < 5000);
  CHECK_FALSE(loadsharing_ws_keepalive_due(1000, 1000));
  CHECK_FALSE(loadsharing_ws_keepalive_due(1000 + LOADSHARING_WS_KEEPALIVE_MS - 1, 1000));
  CHECK(loadsharing_ws_keepalive_due(1000 + LOADSHARING_WS_KEEPALIVE_MS, 1000));
}

TEST_CASE("the keepalive timer survives millis() rollover") {
  unsigned long last = 0xFFFFFFFFUL - 500;
  CHECK_FALSE(loadsharing_ws_keepalive_due(last + 1000, last));
  CHECK(loadsharing_ws_keepalive_due(last + LOADSHARING_WS_KEEPALIVE_MS, last));
}
