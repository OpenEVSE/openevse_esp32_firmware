// Host-side tests for the /ws field filter (ws_field_filter.h): a client that
// connects to /ws?fields=a,b,c is sent only those top-level status fields.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#include "ws_field_filter.h"

// Count heap allocations, to check that matching a key makes none.
static size_t allocations = 0;
void *operator new(size_t size)
{
  allocations++;
  void *p = malloc(size ? size : 1);
  if(!p) {
    throw std::bad_alloc();
  }
  return p;
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

static std::string parse(const char *spec)
{
  std::string out;
  ws_field_filter_parse(spec, strlen(spec), out);
  return out;
}

TEST_CASE("a field list selects exactly those fields") {
  std::string f = parse("amp,voltage,state");
  CHECK(ws_field_filter_wants(f, "amp"));
  CHECK(ws_field_filter_wants(f, "voltage"));
  CHECK(ws_field_filter_wants(f, "state"));
  CHECK_FALSE(ws_field_filter_wants(f, "pilot"));
}

TEST_CASE("a field is matched whole, not as a prefix or suffix") {
  std::string f = parse("amp,state");
  CHECK_FALSE(ws_field_filter_wants(f, "am"));
  CHECK_FALSE(ws_field_filter_wants(f, "amps"));
  CHECK_FALSE(ws_field_filter_wants(f, "evse_state"));
  CHECK_FALSE(ws_field_filter_wants(f, "amp,state"));
}

TEST_CASE("an empty or missing list means no filter") {
  std::string out = "stale";
  CHECK_FALSE(ws_field_filter_parse("", 0, out));
  CHECK(out.empty());
  CHECK_FALSE(ws_field_filter_parse(",,", 2, out));
  CHECK_FALSE(ws_field_filter_parse(nullptr, 0, out));
}

TEST_CASE("empty entries and characters outside a field name are dropped") {
  std::string f = parse(",amp,,st ate,pilot,");
  CHECK(ws_field_filter_wants(f, "amp"));
  CHECK(ws_field_filter_wants(f, "pilot"));
  CHECK_FALSE(ws_field_filter_wants(f, "st ate"));
  CHECK_FALSE(ws_field_filter_wants(f, "state"));
}

TEST_CASE("a list of only invalid names is not a filter") {
  // Treating it as a filter would leave the client with nothing at all.
  std::string out;
  CHECK_FALSE(ws_field_filter_parse("a b,c-d", 7, out));
}

TEST_CASE("the stored list is bounded") {
  std::string spec;
  for(int i = 0; i < 100; i++) {
    spec += "field" + std::to_string(i) + ",";
  }
  std::string f = parse(spec.c_str());
  CHECK(f.size() <= WS_FIELD_FILTER_MAX);
  CHECK(ws_field_filter_wants(f, "field0"));
  CHECK_FALSE(ws_field_filter_wants(f, "field99"));
}

TEST_CASE("matching a key does not allocate") {
  // Longer than std::string's inline buffer, so a copy of it would allocate.
  std::string f = parse("amp,loadsharing_allocated_current,state");
  size_t before = allocations;
  bool wanted = ws_field_filter_wants(f, "loadsharing_allocated_current");
  bool prefix = ws_field_filter_wants(f, "loadsharing_allocated_curren");
  bool longer = ws_field_filter_wants(f, "loadsharing_allocated_current_x");
  size_t after = allocations;
  CHECK(wanted);
  CHECK_FALSE(prefix);
  CHECK_FALSE(longer);
  CHECK(after == before);
}

TEST_CASE("a heartbeat is due once the stream has been quiet for the interval") {
  // The shortest load-sharing heartbeat timeout is 5 s.
  CHECK(WS_FIELD_FILTER_HEARTBEAT_MS < 5000);
  CHECK_FALSE(ws_field_filter_heartbeat_due(1000, 1000));
  CHECK_FALSE(ws_field_filter_heartbeat_due(1000 + WS_FIELD_FILTER_HEARTBEAT_MS - 1, 1000));
  CHECK(ws_field_filter_heartbeat_due(1000 + WS_FIELD_FILTER_HEARTBEAT_MS, 1000));
}

TEST_CASE("the heartbeat timer survives millis() rollover") {
  uint32_t last = 0xFFFFFFFFUL - 500;
  CHECK_FALSE(ws_field_filter_heartbeat_due(last + 1000, last));
  CHECK(ws_field_filter_heartbeat_due(last + WS_FIELD_FILTER_HEARTBEAT_MS, last));
}
