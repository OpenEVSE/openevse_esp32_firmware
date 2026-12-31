/*
 * MIT License
 * Copyright (c) 2025 Jeremy Poulter
 *
 * Load Sharing Peer Poller - WebSocket-based peer status ingestion
 */

#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_LOADSHARING_POLLER)
#undef ENABLE_DEBUG
#endif

#include "debug.h"
#include "emonesp.h"
#include "loadsharing_peer_poller.h"
#include "loadsharing_algorithm.h"
#include "app_config.h"
#include "current_shaper.h"
#include "evse_man.h"
#include "input.h"
#include "loadsharing_peer_client.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <MongooseHttpClient.h>
#include <MongooseHttp.h>
#include <memory>


// Wait before re-sending a config push the member refused (401/403), or that
// failed for any other reason. Without a wait the push repeats every tick.
#define CONFIG_PUSH_AUTH_BACKOFF_MS   30000UL
#define CONFIG_PUSH_RETRY_BACKOFF_MS  5000UL

// Global HTTP client for all peer HTTP requests
static MongooseHttpClient httpClient;

// Global instance
LoadSharingPeerPoller loadSharingPeerPoller;

LoadSharingPeerPoller::LoadSharingPeerPoller()
  : MicroTasks::Task(),
    _poll_interval_ms(500),
    _heartbeat_timeout_ms(30000),
    _base_retry_interval_ms(1000),
    _max_retry_interval_ms(60000),
    _http_timeout_ms(10000),
    _ws_stale_timeout_ms(30000),
    _ws_ping_interval_ms(15000),
    _total_messages_received(0),
    _total_http_requests(0),
    _total_ws_connections(0),
    _total_reconnects(0),
    _groupState(nullptr),
    _configPushPending(false),
    _lastAllocationTime(0)
{
}

LoadSharingPeerPoller::~LoadSharingPeerPoller() {
  // Cleanup all connections
  for (auto& pair : _connections) {
    disconnectPeer(pair.second);
  }
  _connections.clear();
}

void LoadSharingPeerPoller::begin(LoadSharingGroupState& groupState) {
  _groupState = &groupState;

  // Initial sync of peer list
  syncPeerList();

  MicroTask.startTask(this);
  DBUGF("LoadSharingPeerPoller: Started peer poller task");
}

void LoadSharingPeerPoller::setup() {
  // Task is ready to run
  DBUGF("LoadSharingPeerPoller: Setup complete");
}

unsigned long LoadSharingPeerPoller::loop(MicroTasks::WakeReason reason) {
  _heartbeat_timeout_ms = loadsharing_heartbeat_timeout * 1000UL;
  if (_groupState) {
    _groupState->setEnabled(loadsharing_enabled);
    _groupState->setGroupId(loadsharing_group_id);
    _groupState->setGroupMaxCurrent(loadsharing_group_max_current);
    _groupState->setSafetyFactor(loadsharing_safety_factor);
  }

  // Sync peer list from authoritative source
  syncPeerList();

  // Process each peer connection state machine
  for (auto& pair : _connections) {
    processPeerConnection(pair.first, pair.second);
  }
  if (_groupState) {
    // Reconcile each peer's online flag according to its category:
    //  - Local device: always online. It is not polled over HTTP/WebSocket;
    //    its values come straight from the local EVSE state.
    //  - Joined group member: online is driven by the poller's live view -- we
    //    have received status from it (HTTP bootstrap or WebSocket) and that
    //    status is not yet stale past the heartbeat timeout. This matches the
    //    documented liveness semantics rather than the momentary WS state,
    //    which drops out during every bootstrap/reconnect cycle.
    //  - Discovered-but-not-joined peer: online reflects whether it was seen in
    //    the last mDNS discovery sweep (managed by onDiscoveryComplete); the
    //    WebSocket is not used for these, so leave the flag untouched here.
    for (auto& peer : _groupState->getPeers()) {
      if (_groupState->isLocalHost(peer.getHost())) {
        peer.setOnline(true);
        continue;
      }
      if (!peer.isJoined()) {
        continue;  // discovery owns the online flag for non-members
      }
      if (_groupState->isMember()) {
        // A member doesn't poll (see syncPeerList). It hears from the group
        // only through its controller's allocations, so the group counts as
        // online while those keep arriving.
        peer.setOnline(!_groupState->isFailsafeActive());
        continue;
      }
      bool online = false;
      auto it = _connections.find(peer.getHostPort());
      if (it != _connections.end()) {
        online = it->second.hasInitialStatus && !isPeerStale(it->second);
      }
      peer.setOnline(online);
    }
    _groupState->updateCounts();
  }

  // Clear config push pending flag after all peers processed
  _configPushPending = false;

  if (!loadsharing_enabled) {
    shaper.clearLoadSharingLimit();
  }

  // Periodic allocation recomputation (controller only)
  if (_groupState && _groupState->isController()) {
    unsigned long now = millis();
    if ((long)(now - _lastAllocationTime) >= 5000 || _lastAllocationTime == 0) {
      recomputeAndPushAllocations();
      _lastAllocationTime = now;
    }
  }

  // Member failsafe timeout check + local enforcement
  if (_groupState && _groupState->isMember()) {
    _groupState->checkMemberFailsafe();

    if (_groupState->isFailsafeActive()) {
      if (!_failsafeLimitApplied) {
        // Enforce the failsafe on the local EVSE through the same shaper
        // override the allocation path uses, so it outranks a manual override.
        // Note: a change to loadsharing_failsafe_safe_current while failsafe is
        // already engaged takes effect on the next engage, not mid-engagement
        // (the limit is set once here and not re-issued while it holds).
        if (loadsharing_failsafe_mode == "disable" ||
            loadsharing_failsafe_safe_current <= 0) {
          shaper.setLoadSharingLimit(0, true);
        } else {
          shaper.setLoadSharingLimit(loadsharing_failsafe_safe_current);
        }
        _failsafeLimitApplied = true;
        DBUGF("LoadSharing: member failsafe limit applied (%s)",
              loadsharing_failsafe_mode.c_str());
      }
    } else if (_failsafeLimitApplied) {
      // Failsafe cleared: a fresh allocation has been received, and the
      // allocation handler (web_server.cpp onWsFrame) has already replaced
      // this limit with the allocation limit. Just drop our marker.
      _failsafeLimitApplied = false;
    }
  } else if (_failsafeLimitApplied) {
    // Left member role with a failsafe limit outstanding: release it.
    shaper.clearLoadSharingLimit();
    _failsafeLimitApplied = false;
  }

  // Wake again after poll interval
  return _poll_interval_ms;
}

void LoadSharingPeerPoller::syncPeerList() {
  if (_groupState == nullptr) {
    return;  // No group state configured yet
  }

  const auto& peerList = _groupState->getPeers();

  // Build set of current host:port keys. Only joined, non-local peers are
  // polled over HTTP/WebSocket: the local device reports its own state
  // directly, and discovered-but-not-joined peers derive their online status
  // from mDNS discovery rather than a live connection.
  //
  // A member polls nobody. Only the controller needs the members' status (to
  // allocate), and it sends each member its allocation on the socket it
  // already holds to it; the member's failsafe runs off those allocations.
  // Members polling back doubled every station's sockets (crash service #33).
  std::vector<String> currentHosts;
  bool member = _groupState->isMember();
  for (const auto& peer : peerList) {
    if (member || _groupState->isLocalHost(peer.getHost()) || !peer.isJoined()) {
      continue;
    }
    currentHosts.push_back(peer.getHostPort());
  }

  // Add new peers
  for (const String& host : currentHosts) {
    if (_connections.find(host) == _connections.end()) {
      // New peer discovered
      DBUGF("LoadSharingPeerPoller: Adding new peer %s", host.c_str());
      PeerConnection conn;
      conn.host = host;
      conn.state = PeerConnectionState::DISCONNECTED;
      _connections[host] = conn;
    }
  }

  // Remove deleted peers
  std::vector<String> toRemove;
  for (const auto& pair : _connections) {
    bool found = false;
    for (const String& host : currentHosts) {
      if (pair.first == host) {
        found = true;
        break;
      }
    }
    if (!found) {
      toRemove.push_back(pair.first);
    }
  }

  for (const String& host : toRemove) {
    DBUGF("LoadSharingPeerPoller: Removing peer %s (no longer in list)", host.c_str());
    disconnectPeer(_connections[host]);
    _connections.erase(host);
  }
}

void LoadSharingPeerPoller::processPeerConnection(const String& host, PeerConnection& conn) {
  unsigned long now = millis();

  switch (conn.state) {
    case PeerConnectionState::DISCONNECTED: {
      // A client left over from a closed socket would reconnect by itself with
      // its original handshake headers, and that nonce is spent. Start clean.
      if (conn.wsClient != nullptr) {
        disconnectPeer(conn);
      }

      // Start initial HTTP bootstrap
      DBUGF("LoadSharingPeerPoller: [%s] State: DISCONNECTED -> HTTP_FETCHING", host.c_str());
      startHttpBootstrap(host, conn);
      break;
    }

    case PeerConnectionState::HTTP_FETCHING: {
      // HTTP request is in flight, state transitions happen in callbacks
      // Check for timeout
      if (conn.httpPending &&
          (long)(now - (conn.lastHttpTime + _http_timeout_ms)) >= 0) {
        DBUGF("LoadSharingPeerPoller: [%s] HTTP timeout after %lu ms", host.c_str(), _http_timeout_ms);
        conn.state = PeerConnectionState::HTTP_FAILED;
        conn.retryCount++;
        conn.httpPending = false;
        conn.authRejected = false;  // No answer at all: unreachable, not refused
        if (conn.httpRequest != nullptr) {
          conn.httpRequest->abort();
          conn.httpRequest = nullptr;
        }
      }
      break;
    }

    case PeerConnectionState::HTTP_FAILED: {
      // Wait for retry delay before attempting reconnect
      unsigned long retryDelay = calculateRetryDelay(conn.retryCount);
      if ((long)(now - (conn.lastReconnectTime + retryDelay)) >= 0) {
        DBUGF("LoadSharingPeerPoller: [%s] Retrying HTTP after %lu ms delay (attempt %d)",
              host.c_str(), retryDelay, conn.retryCount + 1);
        conn.state = PeerConnectionState::DISCONNECTED;  // Restart from HTTP
        conn.lastReconnectTime = now;
        _total_reconnects++;
      }
      break;
    }

    case PeerConnectionState::WS_CONNECTING: {
      // A credential fetch reports back on its own, so this is only a backstop
      if (conn.wsAuthPending &&
          (long)(now - (conn.lastReconnectTime + _http_timeout_ms)) >= 0) {
        DBUGF("LoadSharingPeerPoller: [%s] WebSocket credential timeout", host.c_str());
        conn.wsAuthPending = false;
        conn.state = PeerConnectionState::WS_FAILED;
        conn.retryCount++;
        conn.lastReconnectTime = now;
        break;
      }

      // Start WebSocket connection if not already initiated
      if (conn.wsClient == nullptr && !conn.wsAuthPending) {
        startWebSocketConnection(host, conn);
      }

      // Check WebSocket connection status
      checkWebSocketConnection(host, conn);
      break;
    }

    case PeerConnectionState::WS_CONNECTED: {
      if (_groupState && _groupState->isController()) {
        // A config change was flagged: re-push now. A push still in flight
        // carries the old config, so retire it: its reply must not mark the
        // new config as delivered.
        if (_configPushPending) {
          conn.configPushed = false;
          conn.configPushSeq++;
          conn.configPushInFlight = false;
          conn.configPushRetryAfter = 0;
        }

        // Push config to a newly connected peer, or retry one not yet accepted
        if (!conn.configPushed) {
          pushConfigToPeer(host, conn);
        }
      }

      // Re-fetch the peer's /config (limits/identity) when its config_version
      // changes. Use != (not >) because config_version resets to 1 on a peer
      // reboot, so a decrease must still trigger a refresh. This keeps the
      // cached min/max in step with the peer without polling /config every
      // cycle. Skip while an HTTP request is already in flight for this peer.
      if (conn.identityFetched && conn.httpRequest == nullptr &&
          conn.statusCache.getConfigVersion() != conn.configVersionFetched) {
        DBUGF("LoadSharingPeerPoller: [%s] Peer config_version changed (%u -> %u), refetching /config",
              host.c_str(), conn.configVersionFetched, conn.statusCache.getConfigVersion());
        fetchPeerConfig(host);
      }

      // Monitor for stale connection
      if (isPeerStale(conn)) {
        DBUGF("LoadSharingPeerPoller: [%s] Connection stale (no messages for %lu ms)",
              host.c_str(), now - conn.lastMessageTime);
        conn.state = PeerConnectionState::WS_FAILED;
        conn.retryCount++;
        disconnectPeer(conn);
      } else {
        // Connection healthy, call loop() to process messages
        if (conn.wsClient != nullptr) {
          conn.wsClient->loop();
        }
      }
      break;
    }

    case PeerConnectionState::WS_FAILED: {
      // Wait for retry delay before attempting reconnect
      unsigned long retryDelay = calculateRetryDelay(conn.retryCount);
      if ((long)(now - (conn.lastReconnectTime + retryDelay)) >= 0) {
        DBUGF("LoadSharingPeerPoller: [%s] Retrying connection after %lu ms delay (attempt %d)",
              host.c_str(), retryDelay, conn.retryCount + 1);
        conn.state = PeerConnectionState::DISCONNECTED;  // Restart from HTTP bootstrap
        conn.lastReconnectTime = now;
        _total_reconnects++;
      }
      break;
    }

    case PeerConnectionState::ERROR: {
      // Unrecoverable error, do nothing
      break;
    }
  }
}

String LoadSharingPeerPoller::getPeerBaseUrl(const String& host) {
  // Prefer the discovered url (uses a resolved IP or reachable hostname). Fall
  // back to http://<host> for manually-added peers with no url yet.
  if (_groupState != nullptr) {
    LoadSharingPeer* peer = _groupState->getPeerByHost(host);
    if (peer != nullptr) {
      String url = peer->getUrl();
      if (!url.isEmpty()) {
        while (url.endsWith("/")) {
          url.remove(url.length() - 1);
        }
        return url;
      }
    }
  }
  return "http://" + host;
}

// A peer reads only these status fields (mergeStatusPayload). Asking /ws for
// just these keeps each stream small; firmware without the filter ignores the
// query and sends the full status, which the filtered parse copes with.
static const char *const PEER_WS_PATH =
    "/ws?fields=amp,voltage,pilot,vehicle,state,config_version,config_hash";

String LoadSharingPeerPoller::getPeerWsUrl(const String& host) {
  const char *path = PEER_WS_PATH;
  String base = getPeerBaseUrl(host);
  // http(s):// -> ws(s)://
  if (base.startsWith("https://")) {
    return "wss://" + base.substring(8) + path;
  }
  if (base.startsWith("http://")) {
    return "ws://" + base.substring(7) + path;
  }
  return "ws://" + base + path;
}

void LoadSharingPeerPoller::startHttpBootstrap(const String& host, PeerConnection& conn) {
  conn.state = PeerConnectionState::HTTP_FETCHING;
  conn.lastHttpTime = millis();
  conn.httpPending = true;
  conn.wsAuthPending = false;
  _total_http_requests++;

  // The credential may arrive after this attempt has timed out and another has
  // begun, so only the attempt that asked for it may use it.
  uint32_t generation = ++conn.authGeneration;
  loadSharingAuthorisePeerRequest(getPeerBaseUrl(host), "GET", "/status", "",
                                  [this, host, generation](const String& authorization) {
    auto it = this->_connections.find(host);
    if (it == this->_connections.end()) {
      return;
    }

    PeerConnection& conn = it->second;
    if (conn.authGeneration == generation && conn.httpPending &&
        conn.state == PeerConnectionState::HTTP_FETCHING) {
      this->sendHttpBootstrap(host, conn, authorization);
    }
  });
}

void LoadSharingPeerPoller::sendHttpBootstrap(const String& host, PeerConnection& conn,
                                              const String& authorization) {
  // Build URL from the peer's reachable base (see getPeerBaseUrl); the map is
  // keyed by host but the request target may be a resolved IP/hostname.
  String url = getPeerBaseUrl(host) + "/status";

  DBUGF("LoadSharingPeerPoller: [%s] Starting HTTP GET %s", host.c_str(), url.c_str());

  // Initiate async GET request with callbacks
  conn.httpRequest = httpClient.beginRequest(url.c_str());
  conn.httpRequest->setMethod(HTTP_GET);
  if (!authorization.isEmpty()) {
    conn.httpRequest->addHeader("Authorization", authorization.c_str());
  }

  conn.httpRequest->onResponse([this, host](MongooseHttpClientResponse* response) {
    // Find connection by host
    auto it = this->_connections.find(host);
    if (it == this->_connections.end()) {
      return;
    }

    PeerConnection& conn = it->second;

    conn.authRejected = response->respCode() == 401;

    // Check HTTP status code
    if (response->respCode() != 200) {
      DBUGF("LoadSharingPeerPoller: [%s] HTTP failed with code %d", host.c_str(), response->respCode());
      conn.state = PeerConnectionState::HTTP_FAILED;
      conn.retryCount++;
      conn.httpPending = false;
      return;
    }

    // Parse the status response into the cache. mergeStatusPayload uses a
    // filtered parse so document memory stays bounded even though /status has
    // ~90 keys -- an unfiltered parse overflowed and left the peer stuck
    // offline (bootstrap never completed).
    // Parse straight from Mongoose's receive buffer: copying the ~2.4 KB body
    // into a String first needs a second contiguous block, which a no-PSRAM
    // board in a full group may not have (crash service #33).
    MongooseString body = response->body();

    if (!this->mergeStatusPayload(host, conn, body.c_str(), body.length())) {
      conn.state = PeerConnectionState::HTTP_FAILED;
      conn.retryCount++;
      conn.httpPending = false;
      return;
    }

    conn.hasInitialStatus = true;
    // retryCount is not reset here: if /ws keeps failing after /status works,
    // resetting on every bootstrap would retry at the base rate for ever. It is
    // reset once the WebSocket delivers a status (handleWebSocketMessage).
    conn.state = PeerConnectionState::WS_CONNECTING;
    conn.httpPending = false;

    DBUGF("LoadSharingPeerPoller: [%s] HTTP bootstrap successful (amp=%.1f, pilot=%.1f, state=%d)",
          host.c_str(), conn.statusCache.getAmp(), conn.statusCache.getPilot(), conn.statusCache.getState());

    // Learn the peer's identity (device id/name) and current limits (min/max)
    // from /config once, so discovery can reconcile this member with its mDNS
    // entry by id and the allocator has its real limits. Refreshed later when
    // the peer's config_version changes (see WS_CONNECTED handling).
    if (!conn.identityFetched) {
      this->fetchPeerConfig(host);
    }
  });

  conn.httpRequest->onClose([this, host]() {
    // HTTP request closed (timeout or error). Mongoose deletes the request
    // object right after this callback, so drop our pointer to it -- otherwise
    // a later disconnectPeer() would call abort() on freed memory.
    auto it = this->_connections.find(host);
    if (it != this->_connections.end()) {
      PeerConnection& conn = it->second;
      conn.httpRequest = nullptr;
      if (conn.httpPending && conn.state == PeerConnectionState::HTTP_FETCHING) {
        DBUGF("LoadSharingPeerPoller: [%s] HTTP connection closed without response", host.c_str());
        conn.state = PeerConnectionState::HTTP_FAILED;
        conn.retryCount++;
        conn.httpPending = false;
        conn.authRejected = false;  // No answer at all: unreachable, not refused
      }
    }
  });

  // Send the request
  conn.httpRequest->send();
}

void LoadSharingPeerPoller::startWebSocketConnection(const String& host, PeerConnection& conn) {
  conn.wsAuthPending = true;
  conn.lastReconnectTime = millis();

  uint32_t generation = ++conn.authGeneration;
  loadSharingAuthorisePeerRequest(getPeerBaseUrl(host), "GET", "/ws", "",
                                  [this, host, generation](const String& authorization) {
    auto it = this->_connections.find(host);
    if (it == this->_connections.end()) {
      return;
    }

    PeerConnection& conn = it->second;
    if (conn.authGeneration != generation || !conn.wsAuthPending) {
      return;
    }

    conn.wsAuthPending = false;
    if (conn.state == PeerConnectionState::WS_CONNECTING) {
      this->connectWebSocket(host, conn, authorization);
    }
  });
}

void LoadSharingPeerPoller::connectWebSocket(const String& host, PeerConnection& conn,
                                             const String& authorization) {
  // Allocate WebSocket client if needed
  if (conn.wsClient == nullptr) {
    conn.wsClient = new MongooseWebSocketClient();
  }

  // Configure WebSocket client
  conn.wsClient->setPingInterval(_ws_ping_interval_ms);
  conn.wsClient->setStaleTimeout(_ws_stale_timeout_ms);
  conn.wsClient->setReconnectInterval(_base_retry_interval_ms);

  // Register message callback (flags parameter indicates opcode)
  conn.wsClient->setReceiveTXTcallback([this, host](int flags, const uint8_t* data, size_t len) {
    // Find connection by host
    auto it = this->_connections.find(host);
    if (it != this->_connections.end()) {
      this->handleWebSocketMessage(host, it->second, data, len);
    }
  });

  // Register open callback
  conn.wsClient->setOnOpen([this, host](MongooseWebSocketClient* client) {
    DBUGF("LoadSharingPeerPoller: [%s] WebSocket connection established", host.c_str());
    auto it = this->_connections.find(host);
    if (it != this->_connections.end()) {
      it->second.state = PeerConnectionState::WS_CONNECTED;
      it->second.lastConnectedTime = millis();
      it->second.lastMessageTime = millis();
      // retryCount is reset on the first message, not here. A peer that refuses
      // /ws still completes the 101 handshake before closing, so onOpen alone
      // does not show the connection works.
      this->_total_ws_connections++;
    }
  });

  // Register close callback
  conn.wsClient->setOnClose([this, host](int code, const char* reason) {
    DBUGF("LoadSharingPeerPoller: [%s] WebSocket closed (code=%d, reason=%s)",
          host.c_str(), code, reason ? reason : "");
    auto it = this->_connections.find(host);
    if (it != this->_connections.end()) {
      it->second.state = PeerConnectionState::WS_FAILED;
      it->second.retryCount++;
      it->second.lastReconnectTime = millis();
    }
  });

  // Build WebSocket URL from the peer's reachable base (see getPeerBaseUrl).
  String wsUrl = getPeerWsUrl(host);

  DBUGF("LoadSharingPeerPoller: [%s] Connecting to WebSocket %s", host.c_str(), wsUrl.c_str());

  // Initiate WebSocket connection (need to pass c_str() instead of String)
  if (authorization.isEmpty()) {
    conn.wsClient->connect(wsUrl.c_str());
  } else {
    String headers = "Authorization: " + authorization;
    conn.wsClient->connect(wsUrl.c_str(), nullptr, headers.c_str());
  }
  conn.lastReconnectTime = millis();
}

void LoadSharingPeerPoller::checkWebSocketConnection(const String& host, PeerConnection& conn) {
  if (conn.wsClient == nullptr) {
    return;
  }

  // Call loop() to process WebSocket client events
  conn.wsClient->loop();

  // Check connection status
  if (conn.wsClient->isConnectionOpen()) {
    // Connection established
    if (conn.state != PeerConnectionState::WS_CONNECTED) {
      DBUGF("LoadSharingPeerPoller: [%s] WebSocket handshake complete", host.c_str());
      conn.state = PeerConnectionState::WS_CONNECTED;
      conn.lastConnectedTime = millis();
      conn.lastMessageTime = millis();
      // retryCount is reset on the first message (see the onOpen callback)
      _total_ws_connections++;
    }
  } else {
    // Check for connection failure (timeout)
    unsigned long now = millis();
    if ((long)(now - (conn.lastReconnectTime + _http_timeout_ms)) >= 0) {
      DBUGF("LoadSharingPeerPoller: [%s] WebSocket connection timeout", host.c_str());
      conn.state = PeerConnectionState::WS_FAILED;
      conn.retryCount++;
      conn.lastReconnectTime = now;
      disconnectPeer(conn);
    }
  }
}

void LoadSharingPeerPoller::handleWebSocketMessage(const String& host, PeerConnection& conn,
                                                     const uint8_t* data, size_t len) {
  DBUGF("LoadSharingPeerPoller: [%s] Received WebSocket message (%d bytes)", host.c_str(), len);

  if (!mergeStatusPayload(host, conn, reinterpret_cast<const char*>(data), len)) {
    return;
  }

  _total_messages_received++;
  // The peer sends its status as soon as it accepts /ws, so a parsed message is
  // the first sure sign the whole connection works.
  conn.retryCount = 0;

  DBUGF("LoadSharingPeerPoller: [%s] Status updated (amp=%.1f, pilot=%.1f, state=%d)",
        host.c_str(), conn.statusCache.getAmp(), conn.statusCache.getPilot(), conn.statusCache.getState());
}

bool LoadSharingPeerPoller::mergeStatusPayload(const String& host, PeerConnection& conn,
                                               const char* data, size_t len) {
  // Filter to just the fields we consume so the parse stays bounded regardless
  // of the full payload size (both /status and /ws frames carry ~90 keys).
  JsonDocument filter;
  filter["amp"] = true;
  filter["voltage"] = true;
  filter["pilot"] = true;
  filter["vehicle"] = true;
  filter["state"] = true;
  filter["config_version"] = true;
  filter["config_hash"] = true;

  JsonDocument doc;
  DeserializationError error =
      deserializeJson(doc, data, len, DeserializationOption::Filter(filter));

  if (error) {
    DBUGF("LoadSharingPeerPoller: [%s] JSON parse error: %s", host.c_str(), error.c_str());
    return false;
  }

  // Merge fields into status cache (delta update)
  if (!doc["amp"].isNull()) {
    conn.statusCache.setAmp(doc["amp"].as<double>());
  }
  if (!doc["voltage"].isNull()) {
    conn.statusCache.setVoltage(doc["voltage"].as<double>());
  }
  if (!doc["pilot"].isNull()) {
    conn.statusCache.setPilot(doc["pilot"].as<double>());
  }
  if (!doc["vehicle"].isNull()) {
    conn.statusCache.setVehicle(doc["vehicle"].as<uint8_t>());
  }
  if (!doc["state"].isNull()) {
    conn.statusCache.setState(doc["state"].as<uint8_t>());
  }
  if (!doc["config_version"].isNull()) {
    conn.statusCache.setConfigVersion(doc["config_version"].as<uint32_t>());
  }
  if (!doc["config_hash"].isNull()) {
    conn.statusCache.setConfigHash(doc["config_hash"].as<String>());
  }

  // Notify that peer status has changed. An empty frame is a heartbeat from a
  // filtered stream (ws_field_filter.h): the peer is alive, nothing changed.
  if (doc.size() > 0) {
    loadsharing_status_version++;
  }

  conn.lastMessageTime = millis();
  return true;
}

bool LoadSharingPeerPoller::isPeerStale(const PeerConnection& conn) const {
  unsigned long now = millis();
  return (long)(now - (conn.lastMessageTime + _heartbeat_timeout_ms)) >= 0;
}

unsigned long LoadSharingPeerPoller::calculateRetryDelay(uint16_t retryCount) const {
  // Exponential backoff: delay = base * 2^retry
  unsigned long delay = _base_retry_interval_ms * (1UL << retryCount);

  // Cap at max interval
  if (delay > _max_retry_interval_ms) {
    delay = _max_retry_interval_ms;
  }

  return delay;
}

void LoadSharingPeerPoller::disconnectPeer(PeerConnection& conn) {
  // Cleanup WebSocket client
  if (conn.wsClient != nullptr) {
    conn.wsClient->disconnect();
    delete conn.wsClient;
    conn.wsClient = nullptr;
  }

  // Abort HTTP request if in progress
  if (conn.httpRequest != nullptr) {
    conn.httpRequest->abort();
    conn.httpRequest = nullptr;
  }
  conn.httpPending = false;

  conn.state = PeerConnectionState::DISCONNECTED;
}

// Public status query methods

bool LoadSharingPeerPoller::getPeerStatus(const String& host, LoadSharingPeerStatus& outStatus) const {
  auto it = _connections.find(host);
  if (it == _connections.end()) {
    return false;
  }

  if (!it->second.hasInitialStatus) {
    return false;  // No status cached yet
  }

  outStatus = it->second.statusCache;
  return true;
}

PeerConnectionState LoadSharingPeerPoller::getPeerConnectionState(const String& host) const {
  auto it = _connections.find(host);
  if (it == _connections.end()) {
    return PeerConnectionState::ERROR;
  }
  return it->second.state;
}

String LoadSharingPeerPoller::getPeerConnectionError(const String& host) const {
  auto it = _connections.find(host);
  if (it == _connections.end()) {
    return "unknown_peer";
  }
  const PeerConnection& conn = it->second;

  // Reachable, but it refuses us: the group keys differ or are not set. Named
  // separately because the fix is on the peer's settings page, not the network.
  if (conn.authRejected) {
    return "auth_failed";
  }

  // Never got a single status back: the host is wrong, unresolvable, or the
  // peer is down. This is the case that otherwise fails silently.
  if (!conn.hasInitialStatus) {
    switch (conn.state) {
      case PeerConnectionState::HTTP_FAILED:
      case PeerConnectionState::WS_FAILED:
      case PeerConnectionState::ERROR:
        return "unreachable";
      default:
        return conn.retryCount > 0 ? "unreachable" : "connecting";
    }
  }

  if (isPeerStale(conn)) {
    return "stale";
  }
  if (conn.state != PeerConnectionState::WS_CONNECTED) {
    return "connecting";
  }
  return "";
}

bool LoadSharingPeerPoller::isPeerConnected(const String& host) const {
  auto it = _connections.find(host);
  if (it == _connections.end()) {
    return false;
  }
  return it->second.state == PeerConnectionState::WS_CONNECTED;
}

bool LoadSharingPeerPoller::isPolling(const String& host) const {
  return _connections.find(host) != _connections.end();
}

std::vector<std::pair<String, LoadSharingPeerStatus>> LoadSharingPeerPoller::getAllOnlinePeerStatuses() const {
  std::vector<std::pair<String, LoadSharingPeerStatus>> result;

  for (const auto& pair : _connections) {
    if (pair.second.state == PeerConnectionState::WS_CONNECTED && pair.second.hasInitialStatus) {
      result.push_back(std::make_pair(pair.first, pair.second.statusCache));
    }
  }

  return result;
}

size_t LoadSharingPeerPoller::getOnlinePeerCount() const {
  size_t count = 0;
  for (const auto& pair : _connections) {
    if (pair.second.state == PeerConnectionState::WS_CONNECTED) {
      count++;
    }
  }
  return count;
}

void LoadSharingPeerPoller::getStatistics(unsigned long& outTotalMessages,
                                           unsigned long& outTotalHttpRequests,
                                           unsigned long& outTotalWsConnections,
                                           unsigned long& outTotalReconnects) const {
  outTotalMessages = _total_messages_received;
  outTotalHttpRequests = _total_http_requests;
  outTotalWsConnections = _total_ws_connections;
  outTotalReconnects = _total_reconnects;
}

void LoadSharingPeerPoller::pushConfigToPeer(const String& host, PeerConnection& conn) {
  if (conn.configPushed) {
    return;  // Already pushed
  }

  // This runs on every tick until the push succeeds, and each attempt costs a
  // nonce request as well as the POST. Send one at a time, and wait after a
  // refusal rather than retrying every tick. The in-flight flag expires in
  // case neither callback ever arrives.
  unsigned long now = millis();
  if (conn.configPushInFlight &&
      (long)(now - (conn.configPushTime + 2 * _http_timeout_ms)) < 0) {
    return;
  }
  if (conn.configPushRetryAfter != 0 && (long)(now - conn.configPushRetryAfter) < 0) {
    return;
  }
  conn.configPushInFlight = true;
  conn.configPushTime = now;
  conn.configPushRetryAfter = 0;
  uint32_t seq = ++conn.configPushSeq;  // Replies to earlier attempts are ignored

  DBUGF("LoadSharingPeerPoller: [%s] Pushing load sharing config", host.c_str());

  // Build config JSON
  JsonDocument doc;
  doc["loadsharing_enabled"] = true;
  doc["loadsharing_role"] = true;
  doc["loadsharing_controller_host"] = _groupState->getLocalHostname();
  doc["loadsharing_group_id"] = loadsharing_group_id;
  // loadsharing_group_max_current is the site budget -- a controller-only
  // concept. Members do not store or use it, so it is not pushed.
  doc["loadsharing_safety_factor"] = loadsharing_safety_factor;
  doc["loadsharing_heartbeat_timeout"] = loadsharing_heartbeat_timeout;
  doc["loadsharing_failsafe_mode"] = loadsharing_failsafe_mode;
  doc["loadsharing_failsafe_safe_current"] = loadsharing_failsafe_safe_current;
  doc["loadsharing_failsafe_peer_assumed_current"] = loadsharing_failsafe_peer_assumed_current;

  String body;
  serializeJson(doc, body);

  // POST to member's /config endpoint
  String baseUrl = getPeerBaseUrl(host);

  // Ends the attempt. retryDelay 0 lets the next tick try again at once.
  auto finish = [this, host, seq](unsigned long retryDelay) {
    auto it = this->_connections.find(host);
    if (it == this->_connections.end() || it->second.configPushSeq != seq) {
      return;  // Gone, or superseded by a newer attempt
    }
    it->second.configPushInFlight = false;
    if (retryDelay != 0) {
      it->second.configPushRetryAfter = millis() + retryDelay;
      if (it->second.configPushRetryAfter == 0) {
        it->second.configPushRetryAfter = 1;  // 0 means "no wait"
      }
    }
  };

  loadSharingAuthorisePeerRequest(baseUrl, "POST", "/config", body,
                                  [this, host, baseUrl, body, seq, finish](const String& authorization) {
    String url = baseUrl + "/config";
    MongooseHttpClientRequest* req = httpClient.beginRequest(url.c_str());
    req->setMethod(HTTP_POST);
    req->setContentType("application/json");
    req->setContent(body.c_str());
    if (!authorization.isEmpty()) {
      req->addHeader("Authorization", authorization.c_str());
    }

    // onClose follows onResponse on a good exchange; on its own it means the
    // member never answered.
    auto responded = std::make_shared<bool>(false);
    req->onResponse([this, host, seq, finish, responded](MongooseHttpClientResponse* response) {
      *responded = true;
      int code = response->respCode();
      if (code == 200) {
        DBUGF("LoadSharingPeerPoller: [%s] Config push successful", host.c_str());
        auto it = this->_connections.find(host);
        if (it != this->_connections.end() && it->second.configPushSeq == seq) {
          it->second.configPushed = true;
        }
        finish(0);
      } else {
        DBUGF("LoadSharingPeerPoller: [%s] Config push failed with code %d", host.c_str(), code);
        // A refused credential will not fix itself in half a second; the most
        // likely cause is a group key that differs on the member.
        finish((code == 401 || code == 403) ? CONFIG_PUSH_AUTH_BACKOFF_MS
                                            : CONFIG_PUSH_RETRY_BACKOFF_MS);
      }
    });

    req->onClose([host, finish, responded]() {
      DBUGF("LoadSharingPeerPoller: [%s] Config push HTTP connection closed", host.c_str());
      if (!*responded) {
        finish(CONFIG_PUSH_RETRY_BACKOFF_MS);
      }
    });

    if (!req->send()) {
      // send() failing means onClose() never fires (it is only reached via a
      // live connection event), so the request must be torn down here or it
      // leaks.
      DBUGF("LoadSharingPeerPoller: [%s] Config push failed to send", host.c_str());
      req->onResponse(MongooseHttpResponseHandler());
      req->onClose(MongooseSocketCloseHandler());
      delete req;
      finish(CONFIG_PUSH_RETRY_BACKOFF_MS);
    }
  });
}

void LoadSharingPeerPoller::fetchPeerConfig(const String& host) {
  DBUGF("LoadSharingPeerPoller: [%s] Fetching identity/limits from /config", host.c_str());

  String baseUrl = getPeerBaseUrl(host);

  loadSharingAuthorisePeerRequest(baseUrl, "GET", "/config", "",
                                  [this, host, baseUrl](const String& authorization) {
    this->sendPeerConfigFetch(host, baseUrl, authorization);
  });
}

void LoadSharingPeerPoller::sendPeerConfigFetch(const String& host, const String& baseUrl,
                                                const String& authorization) {
  String url = baseUrl + "/config";

  MongooseHttpClientRequest* req = httpClient.beginRequest(url.c_str());
  req->setMethod(HTTP_GET);
  if (!authorization.isEmpty()) {
    req->addHeader("Authorization", authorization.c_str());
  }

  req->onResponse([this, host](MongooseHttpClientResponse* response) {
    if (response->respCode() != 200) {
      DBUGF("LoadSharingPeerPoller: [%s] Config fetch failed with code %d",
            host.c_str(), response->respCode());
      return;
    }

    // /config is large; filter to just the identity and current-limit fields
    // to bound memory. min_current_hard / default_current are the peer's
    // normal EVSE limits (== evse.getMinCurrent()/getMaxConfiguredCurrent()).
    // Peers on older firmware report default_current only under its old
    // name, max_current_soft, so both are read.
    // Parsed straight from Mongoose's receive buffer, not copied into a String
    // first: /config is ~4 KB, and the copy needs a second block that size
    // while the original is still held (crash service #33).
    MongooseString body = response->body();

    JsonDocument filter;
    filter["wifi_serial"] = true;
    filter["hostname"] = true;
    filter["min_current_hard"] = true;
    filter["default_current"] = true;
    filter["max_current_soft"] = true;
    filter["config_version"] = true;

    JsonDocument doc;
    DeserializationError error =
        deserializeJson(doc, body.c_str(), body.length(), DeserializationOption::Filter(filter));
    if (error) {
      DBUGF("LoadSharingPeerPoller: [%s] Config parse error: %s",
            host.c_str(), error.c_str());
      return;
    }

    if (_groupState == nullptr) {
      return;
    }

    LoadSharingPeer* peer = _groupState->getPeerByHost(host);
    if (peer == nullptr) {
      return;
    }

    // wifi_serial is ESPAL.getLongId() uppercased; the discovery/loadsharing id
    // is the lowercase form, so normalise before storing to match by id.
    bool idLearned = false;
    if (!doc["wifi_serial"].isNull()) {
      String deviceId = doc["wifi_serial"].as<String>();
      deviceId.toLowerCase();
      if (!deviceId.isEmpty() && peer->getId() != deviceId) {
        peer->setId(deviceId);
        idLearned = true;
      }
    }
    if (peer->getName().isEmpty() && !doc["hostname"].isNull()) {
      peer->setName(doc["hostname"].as<String>());
    }
    // Learn the peer's normal current limits for the allocation algorithm.
    if (!doc["min_current_hard"].isNull()) {
      peer->setMinCurrent(doc["min_current_hard"].as<double>());
    }
    if (!doc["default_current"].isNull()) {
      peer->setMaxCurrent(doc["default_current"].as<double>());
    } else if (!doc["max_current_soft"].isNull()) {
      peer->setMaxCurrent(doc["max_current_soft"].as<double>());
    }

    auto it = this->_connections.find(host);
    if (it != this->_connections.end()) {
      it->second.identityFetched = true;
      // Record the config_version this fetch reflects so the WS_CONNECTED
      // handler only refetches when the peer's config actually changes.
      if (!doc["config_version"].isNull()) {
        it->second.configVersionFetched = doc["config_version"].as<uint32_t>();
      } else {
        it->second.configVersionFetched = it->second.statusCache.getConfigVersion();
      }
    }

    DBUGF("LoadSharingPeerPoller: [%s] Config learned (id=%s, name=%s, min=%.1f, max=%.1f)",
          host.c_str(), peer->getId().c_str(), peer->getName().c_str(),
          peer->getMinCurrent(), peer->getMaxCurrent());

    // A manually-added peer had no id until now, so it could not be matched
    // against a discovery entry for the same device. With the id known, collapse
    // any such pair into one row. This invalidates `peer`, so it must come after
    // every use of it above; the merge may also re-key the entry under the
    // discovered host, which syncPeerList() then picks up on the next cycle.
    if (idLearned) {
      _groupState->reconcilePeerId(host);
    }
  });

  if (!req->send()) {
    DBUGF("LoadSharingPeerPoller: [%s] Config fetch failed to send", host.c_str());
    req->onResponse(MongooseHttpResponseHandler());
    delete req;
  }
}

void LoadSharingPeerPoller::pushConfigResetToPeer(const String& host) {
  DBUGF("LoadSharingPeerPoller: [%s] Pushing config reset (removing from group)", host.c_str());

  // Build reset config JSON
  JsonDocument doc;
  doc["loadsharing_enabled"] = false;
  doc["loadsharing_role"] = false;
  doc["loadsharing_controller_host"] = "";

  String body;
  serializeJson(doc, body);

  // POST to member's /config endpoint. The caller drops the peer as soon as this
  // returns, so the URL has to be resolved now rather than once the credential
  // arrives.
  String baseUrl = getPeerBaseUrl(host);

  loadSharingAuthorisePeerRequest(baseUrl, "POST", "/config", body,
                                  [host, baseUrl, body](const String& authorization) {
    String url = baseUrl + "/config";
    MongooseHttpClientRequest* req = httpClient.beginRequest(url.c_str());
    req->setMethod(HTTP_POST);
    req->setContentType("application/json");
    req->setContent(body.c_str());
    if (!authorization.isEmpty()) {
      req->addHeader("Authorization", authorization.c_str());
    }

    req->onResponse([host](MongooseHttpClientResponse* response) {
      DBUGF("LoadSharingPeerPoller: [%s] Config reset response: %d", host.c_str(), response->respCode());
    });

    req->onClose([host]() {
      DBUGF("LoadSharingPeerPoller: [%s] Config reset HTTP connection closed", host.c_str());
    });

    if (!req->send()) {
      DBUGF("LoadSharingPeerPoller: [%s] Config reset failed to send", host.c_str());
      req->onResponse(MongooseHttpResponseHandler());
      req->onClose(MongooseSocketCloseHandler());
      delete req;
    }
  });
}

void LoadSharingPeerPoller::pushConfigToAllPeers() {
  if (!_groupState || !_groupState->isController()) {
    return;
  }

  DBUGLN("LoadSharingPeerPoller: Flagging config push to all connected peers");
  _configPushPending = true;
}

std::vector<AllocationInput> LoadSharingPeerPoller::buildAllocationInputs() {
  std::vector<AllocationInput> inputs;

  if (!_groupState) {
    return inputs;
  }

  auto wasSuppressed = [this](const String& id) -> bool {
    for (const auto& allocation : _groupState->getAllocations()) {
      if (allocation.getId() == id) {
        return allocation.getReason() == "insufficient";
      }
    }
    return false;
  };

  auto lastOffered = [this](const String& id) -> double {
    for (const auto& allocation : _groupState->getAllocations()) {
      if (allocation.getId() == id) {
        return allocation.getTargetCurrent();
      }
    }
    return 0.0;
  };

  // Add self (controller) as first member
  {
    AllocationInput self;
    self.id = _groupState->getLocalHostname();
    self.host = _groupState->getLocalHostname();
    self.online = true;
    // Controller is demanding if it has a vehicle connected and not sleeping/disabled
    uint8_t state = evse.getEvseState();
    self.demanding = (evse.isVehicleConnected() && state != OPENEVSE_STATE_SLEEPING);
    self.charging = (state == OPENEVSE_STATE_CHARGING) ||
                    wasSuppressed(self.id);
    self.min_current = evse.getMinCurrent();
    self.max_current = evse.getMaxConfiguredCurrent();
    // Priority for the local controller lives on its peer-list entry, managed
    // exactly like every other peer.
    LoadSharingPeer* localPeer = _groupState->getLocalPeer();
    self.priority = localPeer ? localPeer->getPriority() : 0;
    inputs.push_back(self);
  }

  // Add each configured peer. min/max come from the peer's /config (learned by
  // fetchPeerConfig into the group peer entry); priority is controller-managed
  // and stored on the same entry. Neither is read from the polled status.
  for (const auto& pair : _connections) {
    LoadSharingPeer* groupPeer = _groupState->getPeerByHost(pair.first);

    AllocationInput input;
    input.id = pair.first;
    input.host = pair.first;
    input.online = (pair.second.state == PeerConnectionState::WS_CONNECTED);
    // Peer is demanding if vehicle connected and state indicates charging/connected
    input.demanding = input.online &&
                      pair.second.statusCache.getVehicle() == 1 &&
                      pair.second.statusCache.getState() != 0 &&    // Not in idle state
                      pair.second.statusCache.getState() != 254;    // Not in sleep state
    input.charging = input.online &&
                     (pair.second.statusCache.getState() == OPENEVSE_STATE_CHARGING ||
                      wasSuppressed(input.id));
    double peerMin = groupPeer ? groupPeer->getMinCurrent() : 0.0;
    double peerMax = groupPeer ? groupPeer->getMaxCurrent() : 0.0;
    input.min_current = peerMin > 0 ? peerMin : evse.getMinCurrent();
    input.max_current = peerMax > 0 ? peerMax : evse.getMaxCurrent();
    input.priority = groupPeer ? groupPeer->getPriority() : 0;
    inputs.push_back(input);
  }

  size_t demanding_count = 0;
  for (const auto& input : inputs) {
    if (input.online && input.demanding) {
      demanding_count++;
    }
  }

  // With nobody to share with there is nothing to release, so the caps reset.
  bool sharing = demanding_count > 1;

  inputs[0].max_current = applyLoadSharingDemandCap(
    _selfDemandState,
    inputs[0].max_current,
    evse.getAmps(),
    lastOffered(inputs[0].id),
    inputs[0].min_current,
    inputs[0].charging,
    inputs[0].demanding && sharing);

  size_t index = 1;
  for (auto& pair : _connections) {
    inputs[index].max_current = applyLoadSharingDemandCap(
      pair.second.demandState,
      inputs[index].max_current,
      // Peers report "amp" scaled (mA), unlike evse.getAmps() above
      pair.second.statusCache.getAmp() / AMPS_SCALE_FACTOR,
      lastOffered(inputs[index].id),
      inputs[index].min_current,
      inputs[index].charging,
      inputs[index].demanding && sharing);
    index++;
  }

  return inputs;
}

void LoadSharingPeerPoller::recomputeAndPushAllocations() {
  if (!_groupState || !_groupState->isController()) {
    return;
  }

  // Build inputs
  std::vector<AllocationInput> inputs = buildAllocationInputs();

  if (inputs.empty()) {
    return;
  }

  // Compute allocations
  bool failsafe_active = false;
  std::vector<LoadSharingAllocation> allocations = computeAllocations(
    inputs,
    loadsharing_group_max_current,
    loadsharing_safety_factor,
    loadsharing_failsafe_peer_assumed_current,
    loadsharing_failsafe_safe_current,
    loadsharing_failsafe_mode,
    failsafe_active,
    _rotationState,
    millis(),
    loadsharing_rotation_interval * 1000UL
  );

  // Update group state
  _groupState->getAllocations() = allocations;
  _groupState->setComputedAt(millis());
  _groupState->setFailsafeActive(failsafe_active);

  // Apply local allocation (first entry is always self)
  if (!allocations.empty()) {
    double selfAllocation = allocations[0].getTargetCurrent();
    String selfReason = allocations[0].getReason();

    shaper.setLoadSharingLimit(selfAllocation, selfReason == "failsafe_disabled");
  }

  // Push allocations to connected peers
  for (size_t i = 1; i < allocations.size() && i < inputs.size(); i++) {
    const String& host = inputs[i].host;
    auto it = _connections.find(host);
    if (it != _connections.end() && it->second.state == PeerConnectionState::WS_CONNECTED) {
      sendAllocationToPeer(host, it->second, allocations[i]);
    }
  }
}

void LoadSharingPeerPoller::sendAllocationToPeer(const String& host, PeerConnection& conn,
                                                   const LoadSharingAllocation& alloc) {
  if (conn.wsClient == nullptr || !conn.wsClient->isConnectionOpen()) {
    return;
  }

  // Build allocation JSON message
  JsonDocument doc;
  JsonObject ls = doc["loadsharing"].to<JsonObject>();
  ls["target_current"] = alloc.getTargetCurrent();
  ls["reason"] = alloc.getReason();

  String msg;
  serializeJson(doc, msg);

  DBUGF("LoadSharingPeerPoller: [%s] Sending allocation: %.1fA (%s)",
        host.c_str(), alloc.getTargetCurrent(), alloc.getReason().c_str());

  conn.wsClient->sendTXT(msg.c_str(), msg.length());
}
