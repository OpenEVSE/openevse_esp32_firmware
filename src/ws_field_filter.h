#ifndef WS_FIELD_FILTER_H
#define WS_FIELD_FILTER_H

// Per-client field filter for /ws.
//
// A client that connects to /ws?fields=amp,voltage,state is sent only those
// top-level fields: in the status sent on connect and in each event, and an
// event with none of them is not sent at all. A client without `fields`
// gets everything, as before. Firmware that predates the filter ignores the
// query string, so a filtering client simply receives more than it asked for.
//
// Load-sharing peers poll each other this way. Each was sent the full ~2.3 KB
// status and every UI event, and a no-PSRAM board in a full group could not
// afford it (crash service #33).

#include <stddef.h>
#include <stdint.h>
#include <string>

// Longest stored list, separators included. Fields past it are dropped.
#define WS_FIELD_FILTER_MAX 160

// A filtered stream can go quiet for a long time: an idle station sends an
// event with a load-sharing field only every 30 s or so, and a load-sharing
// poller marks a peer stale after its heartbeat timeout (5 s at the least).
// A filtered client that has been sent nothing for this long is sent the
// filtered status again.
#define WS_FIELD_FILTER_HEARTBEAT_MS 2000UL

inline bool ws_field_filter_name_char(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

// Parse a comma-separated list into `out` as ",a,b,c,". Entries that are
// empty or hold anything but [A-Za-z0-9_] are dropped. False (and `out`
// empty) if no valid entry remains, which means "no filter".
inline bool ws_field_filter_parse(const char *spec, size_t len, std::string &out)
{
  out.clear();
  size_t start = 0;
  while(spec && start <= len) {
    size_t end = start;
    while(end < len && spec[end] != ',') {
      end++;
    }
    bool valid = end > start;
    for(size_t i = start; valid && i < end; i++) {
      valid = ws_field_filter_name_char(spec[i]);
    }
    if(valid) {
      size_t need = (out.empty() ? 1 : 0) + (end - start) + 1;
      if(out.size() + need > WS_FIELD_FILTER_MAX) {
        break;
      }
      if(out.empty()) {
        out += ',';
      }
      out.append(spec + start, end - start);
      out += ',';
    }
    start = end + 1;
  }
  return !out.empty();
}

// Whether a parsed filter selects `key`.
inline bool ws_field_filter_wants(const std::string &filter, const char *key)
{
  size_t n = 0;
  for(; key[n]; n++) {
    if(!ws_field_filter_name_char(key[n])) {
      return false;
    }
  }
  if(n == 0) {
    return false;
  }
  // Look for ",key," in place. This runs for every key of every event sent to
  // a filtered client, so it must not allocate (crash service #41).
  for(size_t pos = filter.find(','); pos != std::string::npos; pos = filter.find(',', pos + 1)) {
    if(pos + n + 1 < filter.size() && filter[pos + n + 1] == ',' &&
       0 == filter.compare(pos + 1, n, key, n)) {
      return true;
    }
  }
  return false;
}

inline bool ws_field_filter_heartbeat_due(uint32_t now, uint32_t lastSent)
{
  return (int32_t)(now - (lastSent + (uint32_t)WS_FIELD_FILTER_HEARTBEAT_MS)) >= 0;
}

#endif // WS_FIELD_FILTER_H
