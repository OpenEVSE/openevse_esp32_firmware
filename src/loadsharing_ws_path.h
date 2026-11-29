#ifndef LOADSHARING_WS_PATH_H
#define LOADSHARING_WS_PATH_H

// Which WebSocket a load-sharing peer is polled on.
//
// /loadsharing/ws carries only the fields LoadSharingPeerPoller reads, not
// the full status and every UI event that /ws carries (crash service #33:
// in a full group each charger holds one such stream per peer). Firmware
// that predates it answers the upgrade with a 404, so a peer whose slim
// attempt closes without ever opening is polled on /ws from then on.

#define LOADSHARING_WS_SLIM_PATH "/loadsharing/ws"
#define LOADSHARING_WS_LEGACY_PATH "/ws"

inline const char *loadsharing_ws_path(bool legacy)
{
  return legacy ? LOADSHARING_WS_LEGACY_PATH : LOADSHARING_WS_SLIM_PATH;
}

// Whether the peer should be (or stay) on /ws after a stream closed.
// `opened` is whether that attempt completed the WebSocket upgrade. An auth
// refusal completes the upgrade before closing, so it does not count.
inline bool loadsharing_ws_fall_back(bool legacy, bool opened)
{
  return legacy || !opened;
}

#endif // LOADSHARING_WS_PATH_H
