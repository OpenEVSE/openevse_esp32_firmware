#ifndef _EMONESP_WEB_SERVER_H
#define _EMONESP_WEB_SERVER_H

#include <ArduinoJson.h>
#include <MongooseHttpServer.h>

// Content Types
extern const char _CONTENT_TYPE_HTML[];
#define CONTENT_TYPE_HTML FPSTR(_CONTENT_TYPE_HTML)

extern const char _CONTENT_TYPE_TEXT[];
#define CONTENT_TYPE_TEXT FPSTR(_CONTENT_TYPE_TEXT)

extern const char _CONTENT_TYPE_CSS[];
#define CONTENT_TYPE_CSS FPSTR(_CONTENT_TYPE_CSS)

extern const char _CONTENT_TYPE_JSON[];
#define CONTENT_TYPE_JSON FPSTR(_CONTENT_TYPE_JSON)

extern const char _CONTENT_TYPE_JS[];
#define CONTENT_TYPE_JS FPSTR(_CONTENT_TYPE_JS)

extern const char _CONTENT_TYPE_JPEG[];
#define CONTENT_TYPE_JPEG FPSTR(_CONTENT_TYPE_JPEG)

extern const char _CONTENT_TYPE_PNG[];
#define CONTENT_TYPE_PNG FPSTR(_CONTENT_TYPE_PNG)

extern const char _CONTENT_TYPE_SVG[];
#define CONTENT_TYPE_SVG FPSTR(_CONTENT_TYPE_SVG)

extern const char _CONTENT_TYPE_ICO[];
#define CONTENT_TYPE_ICO FPSTR(_CONTENT_TYPE_ICO)

extern const char _CONTENT_TYPE_WOFF[];
#define CONTENT_TYPE_WOFF FPSTR(_CONTENT_TYPE_WOFF)

extern const char _CONTENT_TYPE_WOFF2[];
#define CONTENT_TYPE_WOFF2 FPSTR(_CONTENT_TYPE_WOFF2)

extern const char _CONTENT_TYPE_MANIFEST[];
#define CONTENT_TYPE_MANIFEST FPSTR(_CONTENT_TYPE_MANIFEST)

extern const char _CONTENT_TYPE_CSV[];
#define CONTENT_TYPE_CSV FPSTR(_CONTENT_TYPE_CSV)

extern void web_server_setup();
extern void web_server_loop();
extern void web_server_load_sharing_setup(MongooseHttpServer &server);
/** Report whether startup established a primary web listener. */
extern bool web_server_is_running();
/** Report TLS only for a successfully started primary listener. */
extern bool web_server_is_https();
/** Return the running primary listener port, or zero if startup failed. */
extern uint16_t web_server_port();
/** Return the port serving the API over plain HTTP, or zero if none does. */
extern uint16_t web_server_http_port();

extern void web_server_event(JsonDocument &event);

typedef const __FlashStringHelper *fstr_t;

bool requestPreProcess(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *&response, fstr_t contentType = CONTENT_TYPE_JSON);

// Single source of truth for HTTP auth (Basic for machine clients, session
// cookie for the browser UI). Shared by the REST path and the WebSocket
// handshake gate. The static shell is served open (see web_server_static.cpp),
// so it does not call this. `usedCookie`/`badCredential` are optional out-params
// (see web_server.cpp); a wrong Basic credential feeds the failed-auth throttle.
bool isAuthenticated(MongooseHttpServerRequest *request, bool *usedCookie = nullptr, bool *badCredential = nullptr);

// Load sharing peer auth (web_server_loadsharing.cpp). Authorised verifies and
// spends the nonce, so call it once per request; IsPeerRequest only reads the
// scheme, letting a handler apply the narrower peer rules after the gate.
bool loadSharingPeerAuthorised(MongooseHttpServerRequest *request);
bool loadSharingIsPeerRequest(MongooseHttpServerRequest *request);

void dumpRequest(MongooseHttpServerRequest *request);

void handleLogin(MongooseHttpServerRequest *request, bool isHttps = false);
void handleLogout(MongooseHttpServerRequest *request);

// Shared by the destructive-actuator handlers in web_server.cpp and the
// notifications ack handler in web_server_notifications.cpp: refuses a
// bare cross-site GET (see the definition in web_server.cpp for why).
bool actuatorMethodAllowed(MongooseHttpServerRequest *request,
                           MongooseHttpServerResponseStream *response);

void handleNotifications(MongooseHttpServerRequest *request);
void handleNotificationAck(MongooseHttpServerRequest *request);

// Constant-time comparison of two NUL-terminated credentials.
bool credentialsMatch(const char *a, const char *b);

// Installer tools (web_server_installer.cpp): all POST, GUI-only, behind the
// normal login plus the installer password.
void handleInstallerVerify(MongooseHttpServerRequest *request);
void handleInstallerPassword(MongooseHttpServerRequest *request);
void handleInstallerMaxCurrent(MongooseHttpServerRequest *request);
void handleInstallerRapi(MongooseHttpServerRequest *request);

#endif // _EMONESP_WEB_SERVER_H
