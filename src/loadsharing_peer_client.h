#ifndef LOADSHARING_PEER_CLIENT_H
#define LOADSHARING_PEER_CLIENT_H

#include <Arduino.h>
#include <functional>
#include <MongooseHttpClient.h>
#include <MongooseWebSocketClient.h>

// Receives the Authorization value for the request, or "" to send it unsigned.
typedef std::function<void(const String &authorization)> LoadSharingPeerAuthHandler;

/**
 * @brief Get the credential for one request to a peer.
 *
 * Fetches a nonce from the peer and signs the request with the group key (see
 * loadsharing_auth.h). `ready` is always called exactly once. It runs before
 * this returns when no group key is set, and otherwise from a later network
 * event, so it must look up any peer state afresh rather than capture it.
 *
 * "" means a key-less device, or a peer that does not take peer auth: it has no
 * password, or runs older firmware. The request is still worth sending, because
 * a peer that does need a credential answers 401 and that is what gets reported.
 *
 * @param baseUrl Peer base URL without a trailing slash
 * @param method HTTP method the request will use
 * @param path Request path exactly as it will be sent
 * @param body Request body exactly as it will be sent
 * @param ready Called with the Authorization value
 */
void loadSharingAuthorisePeerRequest(const String &baseUrl, const char *method, const char *path,
                                     const String &body, LoadSharingPeerAuthHandler ready);

/**
 * @brief Get ready for a TLS connection to a peer, if the url needs one.
 *
 * Chargers sign their own certificates, so verifying one always fails. An
 * HTTPS-only peer is accepted anyway where there is PSRAM to hold the TLS
 * sessions. That encrypts the traffic but does not prove who answered; the
 * group key authenticates requests, as it does over plain HTTP.
 *
 * @return true if the peer's certificate should be accepted unverified
 */
bool loadSharingPreparePeerTls(const String &url);

/**
 * @brief Begin a request to a peer, accepting its certificate where the above allows.
 * Used and disposed of like the result of MongooseHttpClient::beginRequest().
 */
MongooseHttpClientRequest *loadSharingBeginPeerRequest(const String &url);

/**
 * @brief Whether the connection now starting TLS is one that skips verification.
 *
 * Mongoose checks a peer against the CA bundle whenever it is given one, even
 * when told to skip verification, and ArduinoMongoose always gives it one. The
 * root CA callback in main.cpp asks this and withholds the bundle.
 */
bool loadSharingPeerTlsStarting();

/** A WebSocket client that can accept a peer's self-signed certificate. */
class LoadSharingWebSocketClient : public MongooseWebSocketClient
{
  public:
    void setInsecure() { _insecure = true; }

  protected:
    void onConnect(mg_connection *nc) override;

  private:
    bool _insecure = false;
};

#endif // LOADSHARING_PEER_CLIENT_H
