#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#include "loadsharing_peer_endpoint.h"

TEST_CASE("a peer serving both protocols is reached over plain HTTP") {
  CHECK(loadsharing_peer_http_port("1", "80") == 80);
  CHECK(loadsharing_peer_http_port("1", "8000") == 8000);
}

TEST_CASE("an HTTPS-only peer, or one that does not say, keeps HTTPS") {
  CHECK(loadsharing_peer_http_port("1", "") == 0);
  CHECK(loadsharing_peer_http_port("1", nullptr) == 0);
}

TEST_CASE("a plain HTTP peer keeps its advertised port") {
  CHECK(loadsharing_peer_http_port("0", "8000") == 0);
  CHECK(loadsharing_peer_http_port("", "8000") == 0);
  CHECK(loadsharing_peer_http_port(nullptr, "8000") == 0);
}

TEST_CASE("a port that is not one is ignored") {
  CHECK(loadsharing_peer_http_port("1", "0") == 0);
  CHECK(loadsharing_peer_http_port("1", "65535") == 65535);
  CHECK(loadsharing_peer_http_port("1", "65536") == 0);
  CHECK(loadsharing_peer_http_port("1", "99999999999999999999") == 0);
  CHECK(loadsharing_peer_http_port("1", "80x") == 0);
  CHECK(loadsharing_peer_http_port("1", "-80") == 0);
}
