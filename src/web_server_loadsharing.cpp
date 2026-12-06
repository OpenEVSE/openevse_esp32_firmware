#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_WEB)
#undef ENABLE_DEBUG
#endif

#include <Arduino.h>
#include "emonesp.h"
#include "web_server.h"
#include "app_config.h"
#include "input.h"
#include "evse_man.h"
#include "loadsharing_auth.h"
#include "loadsharing_discovery_task.h"
#include "loadsharing_peer_client.h"
#include "loadsharing_peer_poller.h"
#include "loadsharing_types.h"
#include "debug.h"
#include <esp_random.h>
#include <espal.h>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include <MongooseHttpClient.h>
#include <MongooseHttp.h>

typedef const __FlashStringHelper *fstr_t;

// HTTP client for reciprocal peer sync requests
static MongooseHttpClient loadSharingHttpClient;

/**
 * @brief Fire-and-forget async HTTP request to sync peer group membership.
 * Used to add or remove the local device on a remote peer's group.
 */
static void syncPeerGroupMembership(const String &peerHost, const String &jsonBody)
{
  String baseUrl = "http://" + peerHost;
  DBUGF("[LoadSharing] Reciprocal sync POST %s: %s", baseUrl.c_str(), jsonBody.c_str());

  loadSharingAuthorisePeerRequest(baseUrl, "POST", "/loadsharing/peers", jsonBody,
                                  [peerHost, baseUrl, jsonBody](const String &authorization) {
    String url = baseUrl + "/loadsharing/peers";
    MongooseHttpClientRequest *req = loadSharingHttpClient.beginRequest(url.c_str());
    req->setMethod(HTTP_POST);
    req->setContentType("application/json");
    req->setContent(jsonBody.c_str());
    if (!authorization.isEmpty()) {
      req->addHeader("Authorization", authorization.c_str());
    }

    req->onResponse([peerHost](MongooseHttpClientResponse *resp) {
      DBUGF("[LoadSharing] Reciprocal sync to %s responded %d",
            peerHost.c_str(), resp->respCode());
    });

    req->onClose([peerHost]() {
      DBUGF("[LoadSharing] Reciprocal sync to %s connection closed", peerHost.c_str());
    });

    if (!req->send()) {
      // send() failing means onClose() never fires (it's only reached via a
      // live connection event), so the request must be torn down here or it
      // leaks -- and the peer never learns of the add/remove.
      DBUGF("[LoadSharing] Reciprocal sync to %s failed to send", peerHost.c_str());
      req->onResponse(MongooseHttpResponseHandler());
      req->onClose(MongooseSocketCloseHandler());
      delete req;
    }
  });
}

// Nonces this device has handed out to load sharing peers (see loadsharing_auth.h)
static PeerNonceStore peerNonces;

bool loadSharingIsPeerRequest(MongooseHttpServerRequest *request)
{
  MongooseString header = request->headers("Authorization");
  return header && peer_auth_is_peer_header(std::string(header.c_str(), header.length()));
}

bool loadSharingPeerAuthorised(MongooseHttpServerRequest *request)
{
  if (loadsharing_group_key.isEmpty() || !loadSharingIsPeerRequest(request)) {
    return false;
  }

  MongooseString header = request->headers("Authorization");
  std::string nonce;
  std::string mac;
  if (!peer_auth_parse(std::string(header.c_str(), header.length()), nonce, mac)) {
    return false;
  }

  bool isPost = HTTP_POST == request->method();
  if (!isPost && HTTP_GET != request->method()) {
    return false;
  }
  const char *method = isPost ? "POST" : "GET";

  MongooseString uri = request->uri();
  std::string path(uri.c_str(), uri.length());
  if (!peer_auth_scope_allows(method, path)) {
    return false;
  }

  // Only a POST has a body. On a websocket upgrade the body is not copied into
  // the connection, so it must not be touched.
  std::string body;
  if (isPost) {
    MongooseString requestBody = request->body();
    body.assign(requestBody.c_str(), requestBody.length());
  }

  // Signature first, so a forged request can't burn a nonce a real peer holds.
  return peer_auth_verify(loadsharing_group_key.c_str(), method, path, nonce, body, mac) &&
         peerNonces.consume(nonce, millis());
}

// Path prefix constants
#define LOADSHARING_PEERS_PATH "/loadsharing/peers"
#define LOADSHARING_PEERS_PATH_LEN (sizeof(LOADSHARING_PEERS_PATH) - 1)

// Forward declarations
void handleLoadSharingPeersGet(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);
void handleLoadSharingPeersPost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);
void handleLoadSharingPeersDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);
void handleLoadSharingPeersDeleteWithHost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, const String &host);
void handleLoadSharingPeersUpdateWithHost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, const String &host);
void handleLoadSharingDiscover(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);
void handleLoadSharingStatus(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);

// -------------------------------------------------------------------
//
// url: /loadsharing/nonce
// GET - issue a single-use nonce for a signed peer request
//
// Open by design: it is how a peer starts to authenticate, and a nonce is
// worthless without the group key. 404 tells the peer there is nothing to sign
// for, because this device has no password or no group key.
//
// -------------------------------------------------------------------

void handleLoadSharingNonce(MongooseHttpServerRequest *request)
{
  dumpRequest(request);

  MongooseHttpServerResponseStream *response = request->beginResponseStream();
  response->setContentType(CONTENT_TYPE_JSON);
  response->addHeader(F("Cache-Control"), F("no-store"));

  if(HTTP_GET != request->method()) {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  } else if(www_password == "" || loadsharing_group_key.isEmpty()) {
    response->setCode(404);
    response->print("{\"msg\":\"Peer authentication not in use\"}");
  } else {
    uint8_t entropy[LOADSHARING_NONCE_BYTES];
    esp_fill_random(entropy, sizeof(entropy));

    char nonce[LOADSHARING_NONCE_HEX_LEN + 1];
    for(size_t i = 0; i < sizeof(entropy); i++) {
      snprintf(nonce + (i * 2), 3, "%02x", entropy[i]);
    }
    peerNonces.add(nonce, millis());

    JsonDocument doc;
    doc["nonce"] = nonce;
    response->setCode(200);
    serializeJson(doc, *response);
  }

  request->send(response);
}

// -------------------------------------------------------------------
//
// url: /loadsharing/peers
// GET - list discovered and configured peers
// POST - add a new peer
// DELETE - remove a peer
//
// -------------------------------------------------------------------

void handleLoadSharingPeers(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  if(HTTP_GET == request->method()) {
    handleLoadSharingPeersGet(request, response);
  } else if(HTTP_POST == request->method()) {
    handleLoadSharingPeersPost(request, response);
  } else if(HTTP_DELETE == request->method()) {
    handleLoadSharingPeersDelete(request, response);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

void handleLoadSharingPeersGet(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  DBUGLN("[LoadSharing] GET /loadsharing/peers");

  // Build JSON response array
  JsonDocument doc;
  JsonArray peerArray = doc.to<JsonArray>();

  // Get unified peer list from group state
  std::vector<LoadSharingGroupState::PeerInfo> peers = loadSharingGroupState.getAllPeers();

  DBUGF("[LoadSharing] Found %u total peers", peers.size());

  // Add all peers to response
  for(const auto &peer : peers) {
    DBUGF("[LoadSharing] Adding peer: %s (online: %s, joined: %s, isLocal: %s)",
          peer.hostname.c_str(), peer.online ? "yes" : "no", peer.joined ? "yes" : "no",
          peer.isLocal ? "yes" : "no");

    JsonObject peerObj = peerArray.add<JsonObject>();
    peerObj["id"] = peer.id;
    peerObj["name"] = peer.name;
    peerObj["host"] = peer.hostname;
    peerObj["url"] = peer.url;
    peerObj["ip"] = peer.ipAddress;
    peerObj["online"] = peer.online;
    peerObj["joined"] = peer.joined;
    peerObj["isLocal"] = peer.isLocal;

    // Controller-managed priority (stored on the group peer entry)
    LoadSharingPeer* fullPeer = loadSharingGroupState.getPeerByHost(peer.hostname);
    if (fullPeer) {
      peerObj["priority"] = fullPeer->getPriority();
    }
  }

  response->setCode(200);
  serializeJson(doc, *response);
}

void handleLoadSharingPeersPost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  DBUGLN("[LoadSharing] POST /loadsharing/peers");

  // Parse request body
  String body = request->body().toString();
  DBUGF("[LoadSharing] Request body: %s", body.c_str());

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, body);

  if (error) {
    DBUGF("[LoadSharing] JSON parse error: %s", error.c_str());
    response->setCode(400);
    response->print("{\"msg\":\"Invalid JSON\"}");
    return;
  }

  // Get the host parameter
  if (doc["host"].isNull()) {
    DBUGLN("[LoadSharing] Missing 'host' parameter");
    response->setCode(400);
    response->print("{\"msg\":\"Missing required 'host' parameter\"}");
    return;
  }

  String host = doc["host"].as<String>();
  host.trim();
  bool reciprocal = !doc["reciprocal"].isNull() ? doc["reciprocal"].as<bool>() : true;

  if (loadSharingGroupState.isMember()) {
    response->setCode(403);
    response->print("{\"msg\":\"Load sharing configuration is read-only on members\"}");
    return;
  }

  if (host.isEmpty()) {
    DBUGLN("[LoadSharing] Empty host parameter");
    response->setCode(400);
    response->print("{\"msg\":\"Host cannot be empty\"}");
    return;
  }

  // Check if this is the local device
  if (loadSharingGroupState.isLocalHost(host)) {
    DBUGF("[LoadSharing] Cannot add local device as peer: %s", host.c_str());
    response->setCode(400);
    response->print("{\"msg\":\"Cannot add local device as peer\"}");
    return;
  }

  DBUGF("[LoadSharing] Adding peer: %s", host.c_str());

  // Validate host is resolvable (basic check)
  if (host.indexOf('.') == -1 && host.indexOf(':') == -1) {
    DBUGF("[LoadSharing] Invalid host format: %s", host.c_str());
    response->setCode(400);
    response->print("{\"msg\":\"Invalid host format - must contain domain or IP\"}");
    return;
  }

  // Add to group peers list via group state
  if (!loadSharingGroupState.addGroupPeer(host)) {
    // Already present: treat as an idempotent no-op. mDNS auto-discovery
    // racing a manual add (or a repeated reciprocal sync) is a normal
    // sequence, not a client error.
    DBUGF("[LoadSharing] Peer already in group (idempotent add): %s", host.c_str());
    response->setCode(200);
    response->print("{\"msg\":\"already in group\"}");
    return;
  }

  unsigned int joinedCount = 0;
  for (const auto& p : loadSharingGroupState.getPeers()) {
    if (p.isJoined()) joinedCount++;
  }
  DBUGF("[LoadSharing] Peer added successfully. Total in group: %u", joinedCount);

  // Reciprocal sync: add local device on the remote peer's group (unless this
  // is itself a reciprocal call, indicated by reciprocal=false)
  if (reciprocal) {
    JsonDocument syncDoc;
    syncDoc["host"] = loadSharingGroupState.getLocalHostname();
    syncDoc["reciprocal"] = false;
    String syncBody;
    serializeJson(syncDoc, syncBody);
    syncPeerGroupMembership(host, syncBody);
  }

  response->setCode(200);
  response->print("{\"msg\":\"done\"}");
}

void handleLoadSharingPeersDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  response->setCode(405);
  response->print("{\"msg\":\"Use DELETE /loadsharing/peers/{host}\"}");
}

void handleLoadSharingPeersDeleteWithHost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, const String &host)
{
  DBUGF("[LoadSharing] DELETE /loadsharing/peers/%s", host.c_str());
  if (loadSharingGroupState.isMember()) {
    response->setCode(403);
    response->print("{\"msg\":\"Load sharing configuration is read-only on members\"}");
    return;
  }

  // Block removal of the local device
  if (loadSharingGroupState.isLocalHost(host)) {
    DBUGF("[LoadSharing] Cannot remove local device: %s", host.c_str());
    response->setCode(400);
    response->print("{\"msg\":\"Cannot remove local device from group\"}");
    return;
  }

  loadSharingPeerPoller.pushConfigResetToPeer(host);

  // Remove peer via group state
  if (!loadSharingGroupState.removeGroupPeer(host)) {
    DBUGF("[LoadSharing] Peer not found: %s", host.c_str());
    response->setCode(404);
    response->print("{\"msg\":\"Peer not found\"}");
    return;
  }

  unsigned int joinedCount = 0;
  for (const auto& p : loadSharingGroupState.getPeers()) {
    if (p.isJoined()) joinedCount++;
  }
  DBUGF("[LoadSharing] Peer removed. Remaining peers: %u", joinedCount);

  // Return success
  response->setCode(200);
  response->print("{\"msg\":\"done\"}");
}

void handleLoadSharingPeersUpdateWithHost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, const String &host)
{
  DBUGF("[LoadSharing] PUT /loadsharing/peers/%s", host.c_str());

  if (loadSharingGroupState.isMember()) {
    response->setCode(403);
    response->print("{\"msg\":\"Load sharing configuration is read-only on members\"}");
    return;
  }

  String body = request->body().toString();
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, body);
  if (error) {
    DBUGF("[LoadSharing] JSON parse error: %s", error.c_str());
    response->setCode(400);
    response->print("{\"msg\":\"Invalid JSON\"}");
    return;
  }

  if (doc["priority"].isNull()) {
    response->setCode(400);
    response->print("{\"msg\":\"Missing 'priority' field\"}");
    return;
  }

  // Priority is controller-managed and stored on the group peer entry. The
  // local controller is a normal entry, so its own priority is edited through
  // this same path (no local special-case).
  if (!loadSharingGroupState.setPeerPriority(host, doc["priority"].as<int>())) {
    DBUGF("[LoadSharing] Peer not found: %s", host.c_str());
    response->setCode(404);
    response->print("{\"msg\":\"Peer not found\"}");
    return;
  }

  response->setCode(200);
  response->print("{\"msg\":\"done\"}");
}

void handleLoadSharingDiscover(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  DBUGLN("[LoadSharing] POST /loadsharing/discover");

  // Trigger manual discovery via the background task
  loadSharingDiscoveryTask.triggerDiscovery();
  DBUGLN("[LoadSharing] Triggered background discovery task");

  response->setCode(200);
  response->print("{\"msg\":\"done\"}");
}

void handleLoadSharingStatus(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  DBUGLN("[LoadSharing] GET /loadsharing/status");

  // Build LoadSharingStatus response
  JsonDocument doc;

  // Get current timestamp in ISO 8601 format
  time_t now = time(nullptr);
  struct tm *timeinfo = gmtime(&now);
  char computed_at_str[30];
  strftime(computed_at_str, sizeof(computed_at_str), "%Y-%m-%dT%H:%M:%SZ", timeinfo);

  // Add basic status fields
  doc["enabled"] = loadSharingGroupState.isEnabled();
  doc["group_id"] = loadSharingGroupState.getGroupId();
  doc["computed_at"] = computed_at_str;
  doc["failsafe_active"] = loadSharingGroupState.isFailsafeActive();
  doc["online_count"] = loadSharingGroupState.getOnlineCount();
  doc["offline_count"] = loadSharingGroupState.getOfflineCount();

  // Add peers array
  JsonArray peersArray = doc["peers"].to<JsonArray>();

  // Get all peers (discovered and configured)
  std::vector<LoadSharingGroupState::PeerInfo> peersList = loadSharingGroupState.getAllPeers();

  for (const auto& peerInfo : peersList) {
    JsonObject peerObj = peersArray.add<JsonObject>();

    // Find the full peer object to get more details
    LoadSharingPeer* fullPeer = loadSharingGroupState.getPeerByHost(peerInfo.hostname);

    peerObj["id"] = fullPeer ? fullPeer->getId() : "unknown";
    peerObj["name"] = peerInfo.name;
    peerObj["host"] = peerInfo.hostname;
    peerObj["url"] = peerInfo.url;
    peerObj["ip"] = peerInfo.ipAddress;
    peerObj["online"] = peerInfo.online;
    peerObj["joined"] = peerInfo.joined;
    peerObj["isLocal"] = peerInfo.isLocal;

    if (fullPeer) {
      peerObj["version"] = fullPeer->getVersion();
      peerObj["priority"] = fullPeer->getPriority();
      peerObj["last_seen"] = (unsigned int)(fullPeer->getLastSeen() / 1000);  // Convert ms to seconds

      if (loadSharingGroupState.isLocalHost(peerInfo.hostname)) {
        // The local device is not polled over HTTP/WebSocket; report its
        // status directly from the local EVSE (same sources as create_rapi_json
        // so it matches what remote peers publish on /status).
        JsonObject statusObj = peerObj["status"].to<JsonObject>();
        statusObj["amp"] = evse.getAmps() * AMPS_SCALE_FACTOR;
        statusObj["voltage"] = evse.getVoltage() * VOLTS_SCALE_FACTOR;
        statusObj["pilot"] = evse.getChargeCurrent();
        statusObj["vehicle"] = evse.isVehicleConnected() ? 1 : 0;
        statusObj["state"] = evse.getEvseState();
        statusObj["min_current"] = evse.getMinCurrent();
        statusObj["max_current"] = evse.getMaxConfiguredCurrent();
        statusObj["priority"] = fullPeer->getPriority();
      } else {
        // Whether this device holds a poll connection to the peer. Only the
        // controller polls, so on a member this is false for every peer.
        peerObj["polled"] = loadSharingPeerPoller.isPolling(peerInfo.hostname);

        // Surface why a joined member is unusable. Without this an unresolvable
        // hostname just reads as offline, and the resulting group failsafe has
        // no visible cause.
        if (peerInfo.joined && !peerInfo.online) {
          String err = loadSharingPeerPoller.getPeerConnectionError(peerInfo.hostname);
          if (!err.isEmpty()) {
            peerObj["error"] = err;
          }
        }

        // Query peer poller for current status. min/max/priority are
        // controller-owned (min/max learned from the peer's /config, priority
        // stored on the group peer entry), not part of the polled status.
        LoadSharingPeerStatus peerStatus;
        if (loadSharingPeerPoller.getPeerStatus(peerInfo.hostname, peerStatus)) {
          // Add nested status object from peer poller
          JsonObject statusObj = peerObj["status"].to<JsonObject>();
          statusObj["amp"] = peerStatus.getAmp();
          statusObj["voltage"] = peerStatus.getVoltage();
          statusObj["pilot"] = peerStatus.getPilot();
          statusObj["vehicle"] = peerStatus.getVehicle();
          statusObj["state"] = peerStatus.getState();
          statusObj["min_current"] = fullPeer->getMinCurrent();
          statusObj["max_current"] = fullPeer->getMaxCurrent();
          statusObj["priority"] = fullPeer->getPriority();
        }
      }
    }
  }

  // Explain an active failsafe. Any offline member derates the whole group, so
  // name the members responsible rather than leaving the user to infer it.
  if (loadSharingGroupState.isFailsafeActive()) {
    // A member doesn't poll its peers, so it can only report the missing
    // allocation, not which station caused it.
    String offlineHosts;
    for (const auto& peerInfo : peersList) {
      if (peerInfo.joined && !peerInfo.online && !loadSharingGroupState.isMember()) {
        if (!offlineHosts.isEmpty()) offlineHosts += ", ";
        offlineHosts += peerInfo.hostname;
      }
    }
    if (!offlineHosts.isEmpty()) {
      doc["failsafe_reason"] = String("peer offline: ") + offlineHosts;
    } else if (loadSharingGroupState.isMember()) {
      doc["failsafe_reason"] = "no allocation from controller";
    }
  }

  // Add allocations array
  JsonArray allocationsArray = doc["allocations"].to<JsonArray>();
  const std::vector<LoadSharingAllocation>& allocations = loadSharingGroupState.getAllocations();

  for (const auto& alloc : allocations) {
    JsonObject allocObj = allocationsArray.add<JsonObject>();
    allocObj["id"] = alloc.getId();
    allocObj["target_current"] = alloc.getTargetCurrent();
    allocObj["reason"] = alloc.getReason();
  }

  response->setCode(200);
  serializeJson(doc, *response);
}

void web_server_load_sharing_setup(MongooseHttpServer &server)
{
  // Register the /loadsharing/peers/{host} endpoint (DELETE/PUT with path
  // parameter). Mongoose 7 matches with mg_match(), which is a glob rather than
  // the prefix match Mongoose 6 did, so the trailing "/" alone only ever
  // matched the bare "/loadsharing/peers/" and every {host} request 404'd. The
  // "#" wildcard spans the rest of the path, including further "/".
  //
  // Endpoints are checked most-recently-registered first (the server pushes
  // onto the front of its list), so the exact "/loadsharing/peers" below still
  // wins for the collection itself.
  server.on("/loadsharing/peers/#", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response)) {
      return;
    }

    // Extract the host parameter from the path
    String path = request->uri();
    if(path.length() > LOADSHARING_PEERS_PATH_LEN + 1) {
      String host = path.substring(LOADSHARING_PEERS_PATH_LEN + 1);
      int queryStart = host.indexOf('?');
      if(queryStart >= 0) {
        host.remove(queryStart);
      }
      std::vector<char> decodedHost(host.length() + 1);
      if(mg_url_decode(host.c_str(), host.length(), decodedHost.data(), decodedHost.size(), 0) < 0) {
        response->setCode(400);
        response->print("{\"msg\":\"Invalid host\"}");
        request->send(response);
        return;
      }
      host = decodedHost.data();
      DBUGF("[LoadSharing] Path parameter: %s", host.c_str());

      if(HTTP_DELETE == request->method()) {
        handleLoadSharingPeersDeleteWithHost(request, response, host);
      } else if(HTTP_PUT == request->method()) {
        handleLoadSharingPeersUpdateWithHost(request, response, host);
      } else {
        response->setCode(405);
        response->print("{\"msg\":\"Method not allowed\"}");
      }
    } else {
      response->setCode(400);
      response->print("{\"msg\":\"Invalid path\"}");
    }

    request->send(response);
  });

  // Register the /loadsharing/peers endpoint (GET, POST, DELETE)
  server.on("/loadsharing/peers", handleLoadSharingPeers);

  // Register the /loadsharing/nonce endpoint (GET, deliberately unauthenticated)
  server.on("/loadsharing/nonce", handleLoadSharingNonce);

  // Register the /loadsharing/discover endpoint (POST for on-demand discovery)
  server.on("/loadsharing/discover", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response)) {
      return;
    }

    if(HTTP_POST == request->method()) {
      handleLoadSharingDiscover(request, response);
    } else {
      response->setCode(405);
      response->print("{\"msg\":\"Method not allowed\"}");
    }

    request->send(response);
  });

  // Register the /loadsharing/status endpoint (GET for runtime status)
  server.on("/loadsharing/status", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response)) {
      return;
    }

    if(HTTP_GET == request->method()) {
      handleLoadSharingStatus(request, response);
    } else {
      response->setCode(405);
      response->print("{\"msg\":\"Method not allowed\"}");
    }

    request->send(response);
  });
}
