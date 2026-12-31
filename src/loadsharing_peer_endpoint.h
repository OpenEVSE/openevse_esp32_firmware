#ifndef LOADSHARING_PEER_ENDPOINT_H
#define LOADSHARING_PEER_ENDPOINT_H

#include <stdint.h>

/**
 * @brief The plain HTTP port a peer offers beside HTTPS, or 0 if it has none.
 *
 * A charger with both listeners up advertises the HTTPS one (TXT ssl=1) and
 * names the other in TXT http_port. Load sharing prefers HTTP: requests are
 * signed with the group key either way, each charger's certificate is
 * self-signed so it proves nothing, and a TLS session per peer is a lot of heap.
 *
 * @param ssl TXT "ssl" value
 * @param httpPort TXT "http_port" value; "" if the peer did not send one
 */
static inline uint16_t loadsharing_peer_http_port(const char *ssl, const char *httpPort)
{
  if (ssl == nullptr || ssl[0] != '1' || ssl[1] != '\0' || httpPort == nullptr) {
    return 0;
  }
  // Network input: digits only, and in range
  uint32_t port = 0;
  for (const char *c = httpPort; *c != '\0'; c++) {
    if (*c < '0' || *c > '9') {
      return 0;
    }
    port = port * 10 + (uint32_t)(*c - '0');
    if (port > 65535) {
      return 0;
    }
  }
  return (uint16_t)port;
}

#endif // LOADSHARING_PEER_ENDPOINT_H
