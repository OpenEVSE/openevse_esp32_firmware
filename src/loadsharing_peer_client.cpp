#include "loadsharing_peer_client.h"

#include <ArduinoJson.h>
#include <MongooseHttpClient.h>
#include <memory>
#include <time.h>

#include "app_config.h"
#include "debug.h"
#include "loadsharing_auth.h"
#include "psram.h"

// Mongoose refuses a certificate from the future even when told not to verify
// it, and only its own SNTP client sets the clock it compares with: until then
// it is 1970. Lend it the system clock, which the RTC, the EVSE controller or a
// manual set may have provided at a site with no internet.
static void seedTlsClock()
{
  static const time_t CLOCK_SANE_EPOCH = 1700000000; // as in web_server.cpp
  time_t now = time(nullptr);
  if (mg_boot_timestamp_ms == 0 && now > CLOCK_SANE_EPOCH) {
    mg_boot_timestamp_ms = (uint64_t)now * 1000 - mg_millis();
  }
}

bool loadSharingPreparePeerTls(const String &url)
{
  if (!url.startsWith("https://") && !url.startsWith("wss://")) {
    return false;
  }
#if !defined(EPOXY_DUINO)
  if (!psram_available()) {
    return false;
  }
#endif
  seedTlsClock();
  return true;
}

static bool peerTlsStarting = false;

bool loadSharingPeerTlsStarting()
{
  return peerTlsStarting;
}

// An HTTP request that accepts a peer's self-signed certificate
class InsecurePeerRequest : public MongooseHttpClientRequest
{
  public:
    explicit InsecurePeerRequest(const char *url) : MongooseHttpClientRequest(url)
    {
      setInsecure();
    }

  protected:
    void onConnect(mg_connection *nc) override
    {
      peerTlsStarting = true;
      MongooseHttpClientRequest::onConnect(nc);
      peerTlsStarting = false;
    }
};

void LoadSharingWebSocketClient::onConnect(mg_connection *nc)
{
  if (_insecure) {
    setRejectUnauthorized(false);
  }
  peerTlsStarting = _insecure;
  MongooseWebSocketClient::onConnect(nc);
  peerTlsStarting = false;
}

MongooseHttpClientRequest *loadSharingBeginPeerRequest(const String &url)
{
  if (loadSharingPreparePeerTls(url)) {
    return new InsecurePeerRequest(url.c_str());
  }
  return new MongooseHttpClientRequest(url.c_str());
}

void loadSharingAuthorisePeerRequest(const String &baseUrl, const char *method, const char *path,
                                     const String &body, LoadSharingPeerAuthHandler ready)
{
  if (loadsharing_group_key.isEmpty()) {
    ready("");
    return;
  }

  // onClose follows onResponse on a good exchange and is the only event on a
  // failed one, so whichever comes first answers and the other finds it empty.
  auto pending = std::make_shared<LoadSharingPeerAuthHandler>(std::move(ready));
  auto answer = [pending](const String &authorization) {
    if (*pending) {
      LoadSharingPeerAuthHandler handler = std::move(*pending);
      *pending = nullptr;
      handler(authorization);
    }
  };

  String url = baseUrl + "/loadsharing/nonce";
  MongooseHttpClientRequest *req = loadSharingBeginPeerRequest(url);
  req->setMethod(HTTP_GET);

  String signedMethod(method);
  String signedPath(path);
  req->onResponse([answer, signedMethod, signedPath, body](MongooseHttpClientResponse *response) {
    if (response->respCode() != 200) {
      answer("");
      return;
    }

    JsonDocument doc;
    MongooseString responseBody = response->body();
    if (deserializeJson(doc, responseBody.c_str(), responseBody.length()) ||
        !doc["nonce"].is<const char *>()) {
      answer("");
      return;
    }

    answer(peer_auth_header(loadsharing_group_key.c_str(), signedMethod.c_str(),
                            signedPath.c_str(), doc["nonce"].as<const char *>(),
                            std::string(body.c_str(), body.length())).c_str());
  });

  req->onClose([answer]() {
    answer("");
  });

  if (!req->send()) {
    // send() failing means onClose() never fires (see syncPeerGroupMembership).
    req->onResponse(MongooseHttpResponseHandler());
    req->onClose(MongooseSocketCloseHandler());
    delete req;
    answer("");
  }
}
