#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_WEB)
#undef ENABLE_DEBUG
#endif

#include <Arduino.h>
#include <Update.h>
#include "certificates.h"

#include <string>
#include <vector>
#include <algorithm>
#include <atomic>

typedef const __FlashStringHelper *fstr_t;

#ifdef ESP32

#include <WiFi.h>

#elif defined(ESP8266)

#include <ESP8266WiFi.h>

#else
#error Platform not supported
#endif

//#include <FS.h>                       // SPIFFS file-system: store web server html, CSS etc.
#include <LittleFS.h>

#include "emonesp.h"
#include "web_server.h"
#include "diagnostics.h"
#include "fs_usage.h"
#include "crash_report.h"
#include "crash_report_id.h"
#include "crash_payload.h"
#include "web_server_tls_startup.h"
#ifdef ENABLE_TSDB
#include "tsdb_energy_logger.h"
#include "sd_card.h"
#include "sdlog_store.h"
#endif
#include "web_server_static.h"
#include "app_config.h"
#include "net_manager.h"
#include "mqtt.h"
#include "ocpp.h"
#include "input.h"
#include "emoncms.h"
#include "divert.h"
#include "lcd.h"
#include "espal.h"
#include "time_man.h"
#include "tesla_client.h"
#include "scheduler.h"
#include "rfid.h"
#include "current_shaper.h"
#include "home_battery.h"
#include "evse_man.h"
#include "limit.h"
#include "loadsharing_types.h"
#include "loadsharing_peer_poller.h"
#include "ws_field_filter.h"
#include "boost.h"
#include "notifications.h"
#include "web_auth.h"
#include "web_auth_secret.h"
#include "shelly_lnm.h"

static MongooseHttpServer http_server;     // Create class for HTTP server
static MongooseHttpServer https_server;    // Create class for HTTPS server
static MongooseHttpServer redirect_server; // Redirects to HTTPS when HTTP is off
static bool http_server_started = false;
static bool https_server_started = false;

bool enableCors = false;
bool streamDebug = false;
static WebServerListenerState web_server_listener = {false, false, 0};
// Port of the HTTP listener that serves the API, 0 if there is none. Kept from
// startup: www_http_port can be reconfigured while the old listener runs.
static uint16_t web_server_plain_port = 0;

// Event timeouts
static unsigned long wifiRestartTime = 0;
static unsigned long apOffTime = 0;

// Content Types
const char _CONTENT_TYPE_HTML[]     PROGMEM = "text/html";
const char _CONTENT_TYPE_TEXT[]     PROGMEM = "text/plain";
const char _CONTENT_TYPE_CSS[]      PROGMEM = "text/css";
const char _CONTENT_TYPE_JSON[]     PROGMEM = "application/json";
const char _CONTENT_TYPE_JS[]       PROGMEM = "text/javascript";
const char _CONTENT_TYPE_JPEG[]     PROGMEM = "image/jpeg";
const char _CONTENT_TYPE_PNG[]      PROGMEM = "image/png";
const char _CONTENT_TYPE_SVG[]      PROGMEM = "image/svg+xml";
const char _CONTENT_TYPE_ICO[]      PROGMEM = "image/vnd.microsoft.icon";
const char _CONTENT_TYPE_WOFF[]     PROGMEM = "font/woff";
const char _CONTENT_TYPE_WOFF2[]    PROGMEM = "font/woff2";
const char _CONTENT_TYPE_MANIFEST[] PROGMEM = "application/manifest+json";
const char _CONTENT_TYPE_CSV[]      PROGMEM = "text/csv";

#define RAPI_RESPONSE_BLOCKED             -300

void handleConfig(MongooseHttpServerRequest *request);
void handleEvseClaimsTarget(MongooseHttpServerRequest *request);
void handleEvseClaims(MongooseHttpServerRequest *request);
void handleEventLogs(MongooseHttpServerRequest *request);
void handleLogsExport(MongooseHttpServerRequest *request);
void handleRfidUsers(MongooseHttpServerRequest *request);
void handleCertificates(MongooseHttpServerRequest *request);

void handleUpdateRequest(MongooseHttpServerRequest *request);
size_t handleUpdateUpload(MongooseHttpServerRequest *request, int ev, MongooseString filename, uint64_t index, uint8_t *data, size_t len);
void handleUpdateClose(MongooseHttpServerRequest *request);

void handleMigrateExpand16mb(MongooseHttpServerRequest *request);
void handleMigrateStatus(MongooseHttpServerRequest *request);
void handleMigrateCoredump(MongooseHttpServerRequest *request);

void handleTime(MongooseHttpServerRequest *request);
void handleTimePost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response);
void handleMqttAction(MongooseHttpServerRequest *request);

#ifndef ENABLE_TSDB
void handleEnergyRaw(MongooseHttpServerRequest *request);
void handleEnergyDaily(MongooseHttpServerRequest *request);
void handleEnergyMonthly(MongooseHttpServerRequest *request);
void handleEnergyAnnual(MongooseHttpServerRequest *request);
#else // ENABLE_TSDB
void handleEnergyRaw(MongooseHttpServerRequest *request);
void handleEnergyDaily(MongooseHttpServerRequest *request);
void handleEnergyWeekly(MongooseHttpServerRequest *request);
void handleEnergyMonthly(MongooseHttpServerRequest *request);
void handleEnergyAnnual(MongooseHttpServerRequest *request);
#endif // ENABLE_TSDB

void dumpRequest(MongooseHttpServerRequest *request)
{
#ifdef ENABLE_DEBUG_WEB_REQUEST
  DBUGF("host.length = %d", request->host().length());
  DBUGF("host.c_str = %p", request->host().c_str());
  DBUGF("uri.length = %d", request->uri().length());
  DBUGF("uri.c_str = %p", request->uri().c_str());

  if(request->method() == HTTP_GET) {
    DBUG("GET");
  } else if(request->method() == HTTP_POST) {
    DBUG("POST");
  } else if(request->method() == HTTP_DELETE) {
    DBUG("DELETE");
  } else if(request->method() == HTTP_PUT) {
    DBUG("PUT");
  } else if(request->method() == HTTP_PATCH) {
    DBUG("PATCH");
  } else if(request->method() == HTTP_HEAD) {
    DBUG("HEAD");
  } else if(request->method() == HTTP_OPTIONS) {
    DBUG("OPTIONS");
  } else {
    DBUG("UNKNOWN");
  }
  DBUGF(" http://%.*s%.*s",
    request->host().length(), request->host().c_str(),
    request->uri().length(), request->uri().c_str());

  if(request->contentLength()){
    DBUGF("_CONTENT_TYPE: %.*s", request->contentType().length(), request->contentType().c_str());
    DBUGF("_CONTENT_LENGTH: %u", request->contentLength());
  }

  int headers = request->headers();
  int i;
  for(i=0; i<headers; i++) {
    DBUGF("_HEADER[%.*s]: %.*s",
      request->headerNames(i).length(), request->headerNames(i).c_str(),
      request->headerValues(i).length(), request->headerValues(i).c_str());
  }

  /*
  int params = request->params();
  for(i = 0; i < params; i++) {
    AsyncWebParameter* p = request->getParam(i);
    if(p->isFile()){
      DBUGF("_FILE[%s]: %s, size: %u", p->name().c_str(), p->value().c_str(), p->size());
    } else if(p->isPost()){
      DBUGF("_POST[%s]: %s", p->name().c_str(), p->value().c_str());
    } else {
      DBUGF("_GET[%s]: %s", p->name().c_str(), p->value().c_str());
    }
  }
  */
#endif
}

// -------------------------------------------------------------------
// Constant-time credential comparison
//
// Compares two NUL-terminated strings without an early exit on the first
// differing byte, so the time taken does not leak how many leading bytes
// matched (CWE-208). The length difference is folded in so a length mismatch
// does not short-circuit either. Not a substitute for a slow hash, but removes
// the trivial byte-by-byte timing signal from Basic-auth checks.
// -------------------------------------------------------------------
bool credentialsMatch(const char *a, const char *b)
{
  size_t la = strlen(a);
  size_t lb = strlen(b);
  // Keep the length difference full-width: truncating to a narrow type could
  // fold a length delta that is a nonzero multiple of the type's range to 0 and
  // (with matching overlapping bytes) false-accept.
  size_t diff = la ^ lb;
  size_t n = la < lb ? la : lb;
  for(size_t i = 0; i < n; i++) {
    diff |= (unsigned char)(a[i] ^ b[i]);
  }
  return 0 == diff;
}

// -------------------------------------------------------------------
// The ESP32 has no battery-backed RTC, so time(nullptr) returns ~0 from boot
// until SNTP (or the EVSE controller, or a manual set) lands.  Session cookies
// carry a wall-clock expiry, so they are meaningless — and unexpirable — until
// the clock is real.  This floor (2023-11-14) is source-agnostic: any of SNTP,
// the EVSE RTC, or a manual settimeofday() lifts time() above it, whereas a
// timeManager "SNTP synced" flag would miss a clock set from the controller.
// -------------------------------------------------------------------
static const uint32_t AUTH_CLOCK_SANE_EPOCH = 1700000000UL;
static bool clockIsSane()
{
  return (uint32_t)time(nullptr) > AUTH_CLOCK_SANE_EPOCH;
}

// Monotonic seconds for the failed-auth throttle, independent of the wall
// clock (see web_auth.h) so an SNTP jump can't distort the decay window.
static inline uint32_t authNowSecs()
{
  return (uint32_t)(millis() / 1000);
}

// Shared failed-credential throttle: fed by both the Basic-auth path in
// isAuthenticated() and POST /login, so a brute force can't dodge it by
// hammering GET /status instead of the login form.
static AuthThrottle s_authThrottle;

// The effective admin username.  Auth is keyed on the *password* being set;
// when a password exists but the username was left blank, we fall back to a
// non-obvious default rather than treating the device as open (F1).
static String effectiveAdminUser()
{
  return www_username.length() > 0 ? www_username : String("openevseadmin");
}

// -------------------------------------------------------------------
// Session-cookie auth helper (browser UI)
//
// Extracts the oevse_session cookie from the request, verifies its HMAC
// signature and expiry against the current secret, and returns true when
// the cookie is valid.  File-local; consumed by isAuthenticated() below
// and the login handler (Task 7).
// -------------------------------------------------------------------
static bool hasValidSessionCookie(MongooseHttpServerRequest *request)
{
  // Cookies are inert until the wall clock is set: an unexpirable cookie is
  // worse than none, and this closes the replay-after-reboot window (a
  // captured cookie can't verify while time() is ~0).  Basic auth still works.
  if(!clockIsSane()) {
    return false;
  }
  String secret = web_auth_get_secret();
  if(secret.length() == 0) {
    return false;  // no secret yet — fail closed
  }
  MongooseString cookieHdr = request->headers("Cookie");
  if(!cookieHdr) {
    return false;
  }
  std::string tok = cookie_extract(
    std::string(cookieHdr.c_str(), cookieHdr.length()), "oevse_session");
  if(tok.empty()) {
    return false;
  }
  return session_token_verify(
    std::string(secret.c_str()), tok, (uint32_t)time(nullptr));
}

// Decode a `Basic <base64>` Authorization header into user and password.
//
// Mongoose 7 dropped mg_parse_http_basic_auth(). Its replacement,
// mg_http_creds(), needs the whole mg_http_message and additionally accepts
// Bearer tokens and an ?access_token= query parameter — credentials in a URL
// land in logs and Referer headers, and this gate has never honoured either
// form, so decode the one header we do accept rather than widening the surface.
//
// Returns true only on a well-formed header that fit the caller's buffers.
static bool parseBasicAuth(const mg_str &hdr, char *user, size_t userLen,
                           char *pass, size_t passLen)
{
  const char *scheme = "Basic ";
  const size_t schemeLen = 6;

  if(hdr.len <= schemeLen ||
     0 != mg_strcasecmp(mg_str_n(hdr.buf, schemeLen), mg_str(scheme))) {
    return false;
  }

  // Sized for the 64-byte user and password buffers above, plus the separator.
  char decoded[136];
  size_t decodedLen = mg_base64_decode(hdr.buf + schemeLen, hdr.len - schemeLen,
                                       decoded, sizeof(decoded));
  if(0 == decodedLen) {
    return false;
  }

  // "user:password" — a password may contain ':', a username may not, so split
  // on the first one.
  const char *sep = (const char *)memchr(decoded, ':', decodedLen);
  if(nullptr == sep) {
    return false;
  }

  size_t uLen = sep - decoded;
  size_t pLen = decodedLen - uLen - 1;
  if(uLen >= userLen || pLen >= passLen) {
    return false;
  }

  memcpy(user, decoded, uLen);
  user[uLen] = '\0';
  memcpy(pass, sep + 1, pLen);
  pass[pLen] = '\0';

  return true;
}

// -------------------------------------------------------------------
// Single source of truth for HTTP authentication
//
// Used by both the REST path (requestPreProcess) and the WebSocket connect
// gate (wsAuthorise). Returns true when the request is permitted:
//  - AP-only provisioning mode (captive portal, before credentials are set), or
//  - no password configured (auth disabled), or
//  - a load sharing peer signature, for the routes peers use, or
//  - a valid Basic Authorization header (machine clients: HA, MQTT, app), or
//  - a valid session cookie (browser UI).
// Parsing reuses the library's tested Basic-auth parser; only the comparison is
// swapped for a constant-time one. `badCredential` (optional) is set when a
// Basic header carried the wrong password, so requestPreProcess can escalate
// to a throttle response without re-parsing.
// -------------------------------------------------------------------
bool isAuthenticated(MongooseHttpServerRequest *request, bool *usedCookie, bool *badCredential)
{
  if(usedCookie) *usedCookie = false;
  if(badCredential) *badCredential = false;

  // Auth is keyed on the *password*: a blank password means "no auth" even if a
  // username is set; a set password with a blank username uses a default user
  // (effectiveAdminUser) rather than leaving the device open (F1).
  if(net.isWifiModeApOnly() || www_password == "") {
    return true;
  }

  // Load sharing peers. A bad signature deliberately stays out of the shared
  // throttle: a peer with a stale key retries for as long as it is misconfigured
  // and must not lock the owner out of the UI.
  if(loadSharingPeerAuthorised(request)) {
    return true;
  }

  String adminUser = effectiveAdminUser();

  // Basic auth (machine clients: HA, MQTT, app, scripts)
  MongooseString authHeader = request->headers("Authorization");
  if(authHeader) {
    mg_str hdr = authHeader.toMgStr();
    char user_buf[64] = {0};
    char pass_buf[64] = {0};
    if(parseBasicAuth(hdr, user_buf, sizeof(user_buf),
                      pass_buf, sizeof(pass_buf))) {
      bool u = credentialsMatch(adminUser.c_str(), user_buf);
      bool p = credentialsMatch(www_password.c_str(), pass_buf);
      if(u && p) {
        // Correct credentials always win and clear the throttle, so a flood of
        // bad guesses can never lock out a machine client holding the password.
        auth_throttle_record_success(s_authThrottle, authNowSecs());
        return true;
      }
      // Wrong Basic credential — feed the same throttle as POST /login so a
      // brute force can't dodge the counter by hammering GET /status.
      auth_throttle_record_failure(s_authThrottle, authNowSecs());
      if(badCredential) *badCredential = true;
    }
  }

  // Session cookie (browser UI) — computed exactly once here
  bool cookie = hasValidSessionCookie(request);
  if(usedCookie) *usedCookie = cookie;
  return cookie;
}

// -------------------------------------------------------------------
// POST /login  — credential check + session cookie mint
// POST /logout — session cookie clear
//
// Both handlers build their own response and intentionally do NOT call
// requestPreProcess / isAuthenticated: an unauthenticated user must be
// able to reach /login, and /logout should always succeed.
// -------------------------------------------------------------------
static const uint32_t REMEMBER_TTL = 2592000; // 30 days
static const uint32_t SESSION_TTL  = 21600;   // 6 hours

void handleLogin(MongooseHttpServerRequest *request, bool isHttps)
{
  MongooseHttpServerResponseStream *response = request->beginResponseStream();
  response->setContentType(CONTENT_TYPE_JSON);
  response->addHeader(F("Cache-Control"), F("no-store"));

  if(HTTP_POST != request->method()) {
    // Always write a body: an empty response stream never sets its content
    // length, so ArduinoMongoose sends Content-Length: (size_t)-1 and a
    // keep-alive client hangs waiting for it.
    response->setCode(405);
    response->print(F("{\"msg\":\"method not allowed\"}"));
    request->send(response);
    return;
  }

  String body = request->body().toString();
  JsonDocument doc;
  if(deserializeJson(doc, body)) {
    response->setCode(400);
    response->print(F("{\"msg\":\"bad json\"}"));
    request->send(response);
    return;
  }

  String user = doc["user"] | "";
  String pass = doc["pass"] | "";
  bool remember = doc["remember"] | false;

  // Evaluate both compares into locals before combining, so a username miss
  // doesn't short-circuit the password compare (no timing oracle).
  bool u_ok = auth_constant_time_equals(std::string(user.c_str()),
                                        std::string(effectiveAdminUser().c_str()));
  bool p_ok = auth_constant_time_equals(std::string(pass.c_str()),
                                        std::string(www_password.c_str()));
  bool ok = u_ok && p_ok;
  uint32_t tnow = authNowSecs();
  if(!ok) {
    // Correct credentials are checked above and always pass, so the throttle
    // only ever rejects *wrong* guesses — a soft lock can't shut out the admin
    // or a machine client. 429 signals the lock; the counter decays on its own.
    auth_throttle_record_failure(s_authThrottle, tnow);
    bool locked = auth_throttle_locked(s_authThrottle, tnow);
    response->setCode(locked ? 429 : 401);
    response->print(locked ? F("{\"msg\":\"locked\"}") : F("{\"msg\":\"invalid\"}"));
    request->send(response);
    return;
  }
  auth_throttle_record_success(s_authThrottle, tnow);

  // Cookies carry a wall-clock expiry, so the device needs a real clock to mint
  // one. If it has none yet (no NTP reachable, no controller RTC), adopt the
  // time the client sent with the login — the caller has just proven the
  // password, and could set the clock via /settime anyway, so this is no new
  // authority. Only ever bootstraps an *unset* clock; never moves a real one,
  // and a bogus (pre-2023) value is ignored so it can't roll the clock back.
  if(!clockIsSane()) {
    uint32_t clientNow = doc["now"] | 0u;   // epoch seconds from the browser
    if(clientNow > AUTH_CLOCK_SANE_EPOCH) {
      struct timeval tv;
      tv.tv_sec  = (time_t)clientNow;
      tv.tv_usec = 0;
      time_set_time(tv, "login");
    }
  }

  // Still no usable clock (client sent nothing / a bad value) — can't date a
  // cookie, so fall back to Basic rather than mint an unexpirable one.
  if(!clockIsSane()) {
    response->setCode(503);
    response->print(F("{\"msg\":\"clock\"}"));
    request->send(response);
    return;
  }

  String secret = web_auth_get_secret();
  if(secret.length() == 0) {
    response->setCode(503);
    response->print(F("{\"msg\":\"not ready\"}"));
    request->send(response);
    return;
  }
  uint32_t exp = (uint32_t)time(nullptr) + (remember ? REMEMBER_TTL : SESSION_TTL);
  std::string token = session_token_mint(std::string(secret.c_str()), exp);

  String cookie = "oevse_session=";
  cookie += token.c_str();
  cookie += "; Path=/; HttpOnly; SameSite=Strict";
  if(remember) { cookie += "; Max-Age="; cookie += String(REMEMBER_TTL); }
  // Only the HTTPS listener may mark the cookie Secure: browsers refuse a
  // Secure cookie set over plain HTTP outright, and when both listeners are
  // active this also stops an HTTPS-minted session cookie from being replayed
  // over the plaintext HTTP listener.
  if(isHttps) { cookie += "; Secure"; }
  response->addHeader(F("Set-Cookie"), cookie.c_str());
  response->setCode(200);
  response->print(F("{\"msg\":\"ok\"}"));
  request->send(response);
}

void handleLogout(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response = request->beginResponseStream();
  response->setContentType(CONTENT_TYPE_JSON);
  response->addHeader(F("Cache-Control"), F("no-store"));
  if(HTTP_POST != request->method()) {
    // Body required, see handleLogin().
    response->setCode(405);
    response->print(F("{\"msg\":\"method not allowed\"}"));
    request->send(response);
    return;
  }
  response->addHeader(F("Set-Cookie"), F("oevse_session=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0"));
  response->setCode(200);
  response->print(F("{\"msg\":\"ok\"}"));
  request->send(response);
}

// -------------------------------------------------------------------
// Helper function to perform the standard operations on a request
// -------------------------------------------------------------------
bool requestPreProcess(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *&response, fstr_t contentType)
{
  dumpRequest(request);

  bool usedCookie = false;
  bool badCredential = false;
  if(!isAuthenticated(request, &usedCookie, &badCredential)) {
    // A wrong Basic credential presented while the throttle is hot gets 429
    // (rate-limited), so brute forcing GET /status is throttled the same as
    // POST /login. A request with no credential at all still gets the normal
    // 401 challenge — the throttle only ever answers *failed* attempts.
    if(badCredential && auth_throttle_locked(s_authThrottle, authNowSecs())) {
      response = request->beginResponseStream();
      response->setContentType(CONTENT_TYPE_JSON);
      response->setCode(429);
      response->print(F("{\"msg\":\"locked\"}"));
      request->send(response);
      return false;
    }
    MongooseString xrw = request->headers("X-Requested-With");
    if(xrw.equals("OpenEVSE")) {
      response = request->beginResponseStream();
      response->setContentType(CONTENT_TYPE_JSON);
      response->setCode(401);
      response->print(F("{\"msg\":\"auth\"}"));
      request->send(response);
    } else {
      request->requestAuthentication(esp_hostname);
    }
    return false;
  }

  // CSRF: a browser session cookie is auto-attached cross-site, so any
  // state-changing (non-GET) request authenticated via cookie must also carry
  // the SPA's custom header, which a cross-origin form cannot set. Basic-auth
  // (machine) clients never send our cookie and are unaffected.
  if(request->method() != HTTP_GET && usedCookie) {
    MongooseString xrw = request->headers("X-Requested-With");
    if(!(xrw.equals("OpenEVSE"))) {
      response = request->beginResponseStream();
      response->setContentType(CONTENT_TYPE_JSON);
      response->setCode(403);
      response->print(F("{\"msg\":\"csrf\"}"));
      request->send(response);
      return false;
    }
  }

  response = request->beginResponseStream();
  response->setContentType(contentType);

  if(enableCors) {
    response->addHeader(F("Access-Control-Allow-Origin"), F("*"));
    response->addHeader(F("Access-Control-Allow-Headers"), F("*"));
    response->addHeader(F("Access-Control-Allow-Methods"), F("*"));
  }

  response->addHeader(F("Cache-Control"), F("no-cache, private, no-store, must-revalidate, max-stale=0, post-check=0, pre-check=0"));

  return true;
}

// -------------------------------------------------------------------
// Helper function to detect positive string
// -------------------------------------------------------------------
bool isPositive(const String &str) {
  return str == "1" || str == "true";
}

bool isPositive(MongooseHttpServerRequest *request, const char *param) {
  char paramValue[8];
  int paramFound = request->getParam(param, paramValue, sizeof(paramValue));
  return paramFound >= 0 && (0 == paramFound || isPositive(String(paramValue)));
}

// -------------------------------------------------------------------
// Escape a string for safe inclusion in an HTML response body, so that
// reflected user input cannot be interpreted as markup or script.
// -------------------------------------------------------------------
static String html_escape(const String &input) {
  String out;
  out.reserve(input.length());
  for(size_t i = 0; i < input.length(); i++) {
    char c = input.charAt(i);
    switch(c) {
      case '&':  out += F("&amp;");  break;
      case '<':  out += F("&lt;");   break;
      case '>':  out += F("&gt;");   break;
      case '"':  out += F("&quot;"); break;
      case '\'': out += F("&#39;");  break;
      default:   out += c;           break;
    }
  }
  return out;
}

//---------------------------------------------------------------------
// Build status data
// --------------------------------------------------------------------

// LittleFS.totalBytes() and LittleFS.usedBytes() each run lfs_fs_size(), a
// full traversal of every metadata pair and data block in the filesystem,
// reading flash with the FS lock held. Measured on hardware, a trivial JSON
// endpoint answers in 11ms while /status took 94ms on a box with 57KB used and
// 143ms on one with 237KB used, and the TSDB store grows. With evcc and the
// Home Assistant integration polling, the main loop was stalled on flash reads
// several percent of the time -- and nothing drains the network stack while it
// is. The numbers only move when something writes, so /status reports the
// cached sample from fs_usage.h instead.

void buildStatus(JsonDocument &doc) {

  // Get the current time
  struct timeval local_time;
  gettimeofday(&local_time, NULL);

  struct tm * timeinfo = gmtime(&local_time.tv_sec);

  char time[64];
  char offset[8];
  strftime(time, sizeof(time), "%FT%TZ", timeinfo);
  strftime(offset, sizeof(offset), "%z", timeinfo);

  if (net.isWiredConnected()) {
    doc["mode"] = "Wired";
  } else if (net.isWifiModeStaOnly()) {
    doc["mode"] = "STA";
  } else if (net.isWifiModeApOnly()) {
    doc["mode"] = "AP";
  } else if (net.isWifiModeAp() && net.isWifiModeSta()) {
    doc["mode"] = "STA+AP";
  }

  doc["wifi_client_connected"] = (int)net.isWifiClientConnected();
  doc["eth_connected"] = (int)net.isWiredConnected();
  doc["net_connected"] = (int)net.isWifiClientConnected();
  doc["ipaddress"] = net.getIp();
  doc["ipv6address"] = net.getIpv6();
  doc["macaddress"] = net.getMac();

  doc["emoncms_connected"] = (int)emoncms_connected;
  doc["packets_sent"] = packets_sent;
  doc["packets_success"] = packets_success;

  doc["mqtt_connected"] = (int)mqtt.isConnected();
  doc["mqtt_status"]    = mqtt.getMqttStatus();
  if (mqtt.getBrokerIp()[0] != '\0')
    doc["mqtt_broker_ip"]      = mqtt.getBrokerIp();
  if (mqtt.getBrokerVersion()[0] != '\0')
    doc["mqtt_broker_version"] = mqtt.getBrokerVersion();
  if (mqtt.getConnectedSince() > 0)
    doc["mqtt_connected_since"] = (uint32_t)mqtt.getConnectedSince();
  if (mqtt.getLastRxTime() > 0)
    doc["mqtt_last_rx"]         = (uint32_t)mqtt.getLastRxTime();
  if (mqtt.getErrorCategory()[0] != '\0') {
    doc["mqtt_error"]        = mqtt.getErrorCategory();
    doc["mqtt_error_detail"] = mqtt.getErrorDetail();
  }

  doc["ocpp_connected"] = (int)OcppTask::isConnected();

#if defined(RFID_HAS_READER) || defined(ENABLE_RFID)
  doc["rfid_failure"] = (int) rfid.communicationFails();
  doc["rfid_reader"] = (int) rfid.readerPresent();
  // Which driver is in use ("pn532", "rc522", "clrc663"); "" while a
  // multi-reader build is still looking for one.
  doc["rfid_reader_type"] = rfid.readerType();
#endif


  doc["free_heap"] = ESPAL.getFreeHeap();
  diagnostics_status(doc);
  {
    uint32_t lfs_total, lfs_used;
    littlefs_usage.get(millis(), lfs_total, lfs_used);
    doc["littlefs_free"] = lfs_total > lfs_used ? lfs_total - lfs_used : 0;
    doc["littlefs_used"] = lfs_used;
  }

  doc["comm_sent"] = rapiSender.getSent();
  doc["comm_success"] = rapiSender.getSuccess();
  doc["rapi_connected"] = (int)rapiSender.isConnected();
  doc["evse_connected"] = (int)evse.isConnected();

  create_rapi_json(doc);

  doc["gfcicount"] = evse.getFaultCountGFCI();
  doc["nogndcount"] = evse.getFaultCountNoGround();
  doc["stuckcount"] = evse.getFaultCountStuckRelay();

  doc["solar"] = divert.getSolar();
  doc["grid_ie"] = divert.getGridIe();
  doc["charge_rate"] = divert.getChargeRate();
  doc["divert_update"] = (millis() - divert.getLastUpdate()) / 1000;
  doc["divert_active"] = divert.isActive();
  doc["divert_stale"] = divert.isStale();
  doc["shaper"] = shaper.getState()?1:0;
  doc["shaper_live_pwr"] = shaper.getLivePwr();
  // doc["shaper_cur"] = shaper.getChgCur();
  doc["shaper_cur"] = shaper.getMaxCur();
  doc["shaper_updated"] = shaper.isUpdated();
  doc["shelly_lnm_listening"] = shelly_lnm.isListening()?1:0;
  doc["shelly_lnm_data_age"] = shelly_lnm.getDataAge();
  doc["shelly_lnm_power"] = shelly_lnm.getPower();
  doc["shelly_lnm_voltage"] = shelly_lnm.getVoltage();
  doc["service_level"] = static_cast<uint8_t>(evse.getActualServiceLevel());
  doc["limit"] = limit.hasLimit();
  doc["boost"] = boost.isActive();

  doc["ota_update"] = (int)Update.isRunning();

  doc["config_version"] = config_version();
  doc["loadsharing_peers_version"] = loadsharing_peers_version;
  doc["loadsharing_status_version"] = loadsharing_status_version;

  // Add joined peers array with real-time status from peer poller
  {
    JsonArray peersArray = doc["loadsharing_joined_peers"].to<JsonArray>();
    double groupTotalAmp = 0.0;
    
    for (const auto& peer : loadSharingGroupState.getPeers()) {
      // Only include joined peers (exclude discovered-but-not-joined)
      if (!peer.isJoined()) {
        continue;
      }
      
      JsonObject peerObj = peersArray.add<JsonObject>();
      peerObj["hostname"] = peer.getHost();
      peerObj["id"] = peer.getId();
      peerObj["name"] = peer.getName();

      if (loadSharingGroupState.isLocalHost(peer.getHost())) {
        // The local device is not polled over HTTP/WebSocket; report its
        // values directly from the local EVSE (same sources as create_rapi_json
        // so they match what remote peers publish on /status).
        double localAmp = evse.getAmps() * AMPS_SCALE_FACTOR;
        peerObj["amp"] = localAmp;
        peerObj["voltage"] = evse.getVoltage() * VOLTS_SCALE_FACTOR;
        peerObj["pilot"] = evse.getChargeCurrent();
        peerObj["vehicle"] = evse.isVehicleConnected() ? 1 : 0;
        peerObj["state"] = evse.getEvseState();
        peerObj["min_current"] = evse.getMinCurrent();
        peerObj["max_current"] = evse.getMaxConfiguredCurrent();
        peerObj["priority"] = peer.getPriority();
        groupTotalAmp += localAmp;
        continue;
      }

      // Get real-time status from peer poller. min/max/priority are controller-
      // owned (min/max learned from the peer's /config, priority stored on the
      // group peer entry), not part of the polled status.
      LoadSharingPeerStatus peerStatus;
      if (loadSharingPeerPoller.getPeerStatus(peer.getHost(), peerStatus)) {
        peerObj["amp"] = peerStatus.getAmp();
        peerObj["voltage"] = peerStatus.getVoltage();
        peerObj["pilot"] = peerStatus.getPilot();
        peerObj["vehicle"] = peerStatus.getVehicle();
        peerObj["state"] = peerStatus.getState();
        peerObj["min_current"] = peer.getMinCurrent();
        peerObj["max_current"] = peer.getMaxCurrent();
        peerObj["priority"] = peer.getPriority();
        groupTotalAmp += peerStatus.getAmp();
      }
    }

    // The local device is included in the loop above (as a joined peer), so its
    // current is already part of groupTotalAmp -- no separate self addition.
    doc["loadsharing_group_current_total"] = groupTotalAmp;
  }

  doc["claims_version"] = evse.getClaimsVersion();
  doc["override_version"] = manual.getVersion();
  doc["schedule_version"] = scheduler.getVersion();
  doc["schedule_plan_version"] = scheduler.getPlanVersion();
  doc["limit_version"] = limit.getVersion();
  doc["boost_version"] = boost.getVersion();

  doc["vehicle_state_update"] = (millis() - evse.getVehicleLastUpdated()) / 1000;
  if(teslaClient.getVehicleCnt() > 0) {
    doc["tesla_vehicle_count"] = teslaClient.getVehicleCnt();
    doc["tesla_vehicle_id"] = teslaClient.getVehicleId(teslaClient.getCurVehicleIdx());
    doc["tesla_vehicle_name"] = teslaClient.getVehicleDisplayName(teslaClient.getCurVehicleIdx());
    teslaClient.getChargeInfoJson(doc);
  } else {
    doc["tesla_vehicle_count"] = false;
    doc["tesla_vehicle_id"] = false;
    doc["tesla_vehicle_name"] = false;
    if(evse.isVehicleStateOfChargeValid()) {
      doc["battery_level"] = evse.getVehicleStateOfCharge();
    }
    if(evse.isVehicleRangeValid()) {
      doc["battery_range"] = evse.getVehicleRange();
    }
    if(evse.isVehicleEtaValid()) {
      doc["time_to_full_charge"] = evse.getVehicleEta();
    }
    if(evse.isVehicleChargeLimitValid()) {
      doc["vehicle_charge_limit"] = evse.getVehicleChargeLimit();
    }
  }

#ifdef ENABLE_TSDB
  doc["tsdb_ready"] = tsdbEnergyLogger.isReady() ? 1 : 0;
  doc["tsdb_err"]   = tsdbEnergyLogger.initError();
  doc["tsdb_dropped"] = tsdbEnergyLogger.droppedSamples();
#endif
#ifdef ENABLE_SD_CARD
  // Which store is actually taking the samples, and why. On a board where the
  // card lives behind a sealed enclosure, "is it logging to the card or has it
  // quietly fallen back to flash?" is not answerable by looking at it.
  doc["sd_status"] = sd_card_status();
  doc["sd_log"]    = sdlog_store_ready() ? 1 : 0;
#endif
  home_battery_add_status_fields(doc);

  // Exactly two fields: both UIs need a badge without a second round trip,
  // and nothing more belongs in a payload the HA integration already polls
  // hard. The list lives on /notifications. severity is a name ("info" /
  // "warning" / "critical"), matching how /notifications serialises it.
  JsonObject notify = doc["notifications"].to<JsonObject>();
  notify["count"] = notifications.count();
  notify["severity"] = notification_severity_name(notifications.maxSeverity());

  DBUGF("/status ArduinoJson size: %dbytes", doc.size());
}

// -------------------------------------------------------------------
// Wifi scan
// url: /scan
// -------------------------------------------------------------------
void
handleScan(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
    return;
  }

  DBUGF("Starting WiFi scan");
  bool scanStarted = net.wifiScanNetworks([request, response](int networksFound) {
    DBUGF("%d networks found", networksFound);
    response->print("[");
    for (int i = 0; i < networksFound; ++i) {
      if(i) response->print(",");
      JsonDocument network;
      network["rssi"] = WiFi.RSSI(i);
      network["ssid"] = WiFi.SSID(i);
      network["bssid"] = WiFi.BSSIDstr(i);
      network["channel"] = WiFi.channel(i);
      network["secure"] = WiFi.encryptionType(i);
      serializeJson(network, *response);
    }
    response->print("]");
    request->send(response);
  });

  if(!scanStarted) {
    DBUGLN("WiFi scan failed to start");
    response->print("[]");
    request->send(response);
  }
}

// -------------------------------------------------------------------
// Destructive actuators (/reset, /restart, /apoff, /divertmode, /shaper,
// /settime, /rfid/add) must not fire from a bare cross-site GET (e.g.
// <img src="/reset">). Require either a non-GET method or
// the SPA's custom header, which a cross-origin GET cannot set — defense in
// depth beyond SameSite=Strict on the worst-consequence endpoints. Sends 403
// and returns false when the request is a headerless GET; the caller's response
// stream is already open (from requestPreProcess).
// -------------------------------------------------------------------
bool actuatorMethodAllowed(MongooseHttpServerRequest *request,
                           MongooseHttpServerResponseStream *response)
{
  if(request->method() != HTTP_GET) {
    return true;
  }
  MongooseString xrw = request->headers("X-Requested-With");
  if(xrw.equals("OpenEVSE")) {
    return true;
  }
  response->setCode(403);
  response->print("Forbidden: use POST or the app");
  request->send(response);
  return false;
}

// -------------------------------------------------------------------
// Handle turning Access point off
// url: /apoff
// -------------------------------------------------------------------
void
handleAPOff(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  response->setCode(200);
  response->print("Turning AP Off");
  request->send(response);

  DBUGLN("Turning AP Off");
  apOffTime = millis() + 1000;
}

// -------------------------------------------------------------------
// Change divert mode (solar PV divert mode) e.g 1:Normal (default), 2:Eco
// url: /divertmode
// -------------------------------------------------------------------
void
handleDivertMode(MongooseHttpServerRequest *request){
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }

  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  DivertMode divertmode = (DivertMode)(request->getParam("divertmode").toInt());
  divert.setMode(divertmode);

  response->setCode(200);
  response->print("Divert Mode changed");
  request->send(response);

  DBUGF("Divert Mode: %d", divertmode);
}

// -------------------------------------------------------------------
// Change current shaper mode 0:disable (default), 1:Enable
// url: /shaper
// -------------------------------------------------------------------
void
handleCurrentShaper(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  shaper.setState(request->getParam("shaper").toInt() == 1? true: false);

  response->setCode(200);
  response->print("Current Shaper state changed");
  request->send(response);

  DBUGF("CurrentShaper: %d", shaper.getState());
}

// -------------------------------------------------------------------
// Manually set the time
// url: /settime
// -------------------------------------------------------------------
void handleSetTime(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }

  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  handleTimePost(request, response);

  request->send(response);
}

// -------------------------------------------------------------------
// Get Tesla Vehicle Info
// url: /teslaveh
// -------------------------------------------------------------------
void
handleTeslaVeh(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  JsonDocument doc;
  int count = teslaClient.getVehicleCnt();
  doc["count"] = count;
  JsonArray vehicles = doc["vehicles"].to<JsonArray>();

  for (int i = 0; i < count; i++)
  {
    JsonObject vehicle = vehicles.add<JsonObject>();
    vehicle["id"] = teslaClient.getVehicleId(i);
    vehicle["name"] = teslaClient.getVehicleDisplayName(i);
  }

  response->setCode(200);
  serializeJson(doc, *response);
  request->send(response);
}

// -------------------------------------------------------------------
// Whether vehicle telemetry pushed to POST /status should be accepted.
//
// The four vehicle fields below each repeated the same source comparison, which
// is one copy-paste away from a field that quietly accepts a push it should
// not, or rejects one it should. Naming the rule once means the next field
// added here inherits it rather than restating it.
//
// Sources that own the vehicle data themselves are excluded on purpose: a push
// must not be able to fight a source that is actively fetching the same values.
// -------------------------------------------------------------------
static bool vehiclePushAccepted()
{
  return VEHICLE_DATA_SRC_HTTP == vehicle_data_src;
}

// -------------------------------------------------------------------
// Returns status json
// url: /status
// -------------------------------------------------------------------
void handleStatusPost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  String body = request->body().toString();
  // Deserialize the JSON document
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, body);
  if(!error)
  {
    bool send_event = true;

    if(!doc["voltage"].isNull())
    {
      double volts = doc["voltage"];
      DBUGF("voltage:%.1f", volts);
      evse.setVoltage(volts);
    }
    if(!doc["shaper_live_pwr"].isNull())
    {
      double shaper_live_pwr = doc["shaper_live_pwr"];
      shaper.setLivePwr(shaper_live_pwr);
      DBUGF("shaper: live power:%dW", shaper.getLivePwr());
    }
    // Store whichever readings arrived. Only the selected feed may call
    // update_state(): the other one would clear divert_stale and refresh
    // the failsafe clock after a divert_type change.
    if(!doc["solar"].isNull()) {
      int solar = doc["solar"];
      divert.setSolar(solar);
      DBUGF("solar:%dW", solar);
    }
    if(!doc["grid_ie"].isNull()) {
      int grid_ie = doc["grid_ie"];
      divert.setGridIe(grid_ie);
      DBUGF("grid:%dW", grid_ie);
    }
    if((DIVERT_TYPE_SOLAR == divert_type && !doc["solar"].isNull()) ||
       (DIVERT_TYPE_GRID == divert_type && !doc["grid_ie"].isNull())) {
      divert.update_state();
      send_event = false; // Divert sends the event so no need to send here
    }
    if((!doc["solar"].isNull() || !doc["grid_ie"].isNull()) && shaper.getState()) {
      shaper.shapeCurrent();
    }
    if(!doc["battery_level"].isNull() && vehiclePushAccepted()) {
      double vehicle_soc = doc["battery_level"];
      DBUGF("vehicle_soc:%d%%", vehicle_soc);
      evse.setVehicleStateOfCharge(vehicle_soc);
      doc["vehicle_state_update"] = 0;
    }
    if(!doc["battery_range"].isNull() && vehiclePushAccepted()) {
      double vehicle_range = doc["battery_range"];
      DBUGF("vehicle_range:%dKM", vehicle_range);
      evse.setVehicleRange(vehicle_range);
      doc["vehicle_state_update"] = 0;
    }
    if(!doc["time_to_full_charge"].isNull() && vehiclePushAccepted()){
      double vehicle_eta = doc["time_to_full_charge"];
      DBUGF("vehicle_eta:%d", vehicle_eta);
      evse.setVehicleEta(vehicle_eta);
      doc["vehicle_state_update"] = 0;
    }
    if(!doc["vehicle_charge_limit"].isNull() && vehiclePushAccepted()){
      int vehicle_charge_limit = doc["vehicle_charge_limit"];
      DBUGF("vehicle_charge_limit:%d%%", vehicle_charge_limit);
      evse.setVehicleChargeLimit(vehicle_charge_limit);
      doc["vehicle_state_update"] = 0;
    }
    // Display-only home/powerwall battery feeds. Like the solar/grid pushes
    // above these are an explicit override (no data_src arbitration); they just
    // surface in /status and on the display.
    if(!doc["home_battery_soc"].isNull()) {
      int soc = doc["home_battery_soc"];
      DBUGF("home_battery_soc:%d%%", soc);
      home_battery_set_soc(soc);
    }
    if(!doc["home_battery_power"].isNull()) {
      int power = doc["home_battery_power"];
      DBUGF("home_battery_power:%dW", power);
      home_battery_set_power(power);
    }
    // send back new value to clients
    if(send_event) {
      event_send(doc);
    }
    response->setCode(200);
    serializeJson(doc, *response);
  } else {
    response->setCode(400);
    response->print("{\"msg\":\"Could not parse JSON\"}");
  }
}


void
handleStatus(MongooseHttpServerRequest *request)
{

  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  if(HTTP_GET == request->method()) {

    JsonDocument doc;

    uint32_t probe = diagnostics_probe_begin();
    buildStatus(doc);
    diagnostics_probe_end(0, probe);

    response->setCode(200);
    probe = diagnostics_probe_begin();
    // Serialise into a right-sized buffer and hand the stream one write.
    // Writing incrementally makes the stream's mbuf realloc up a 1.5x ladder
    // (128->192->288->...->2187 for a 1.7KB body): eight ascending
    // allocate/free pairs per request, which is what shreds the heap. One
    // reserved String plus one write is two exact-sized allocations.
    String json;
    json.reserve(measureJson(doc) + 1);
    serializeJson(doc, json);
    response->write((const uint8_t *)json.c_str(), json.length());
    diagnostics_probe_end(1, probe);

  } else if(HTTP_POST == request->method()) {
    handleStatusPost(request, response);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

// -------------------------------------------------------------------
//
// url: /schedule
// -------------------------------------------------------------------
void
handleScheduleGet(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, uint16_t event)
{
  JsonDocument doc;

  bool success = (SCHEDULER_EVENT_NULL == event) ?
    scheduler.serialize(doc) :
    scheduler.serialize(doc, event);

  if(success) {
    response->setCode(200);
    serializeJson(doc, *response);
  } else {
    response->setCode(404);
    response->print("{\"msg\":\"Not found\"}");
  }
}

void
handleSchedulePost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, uint16_t event)
{
  String body = request->body().toString();

  bool success = (SCHEDULER_EVENT_NULL == event) ?
    scheduler.deserialize(body) :
    scheduler.deserialize(body, event);

  if(success) {
    response->setCode(200);
    response->print("{\"msg\":\"done\"}");
  } else {
    response->setCode(400);
    response->print("{\"msg\":\"Could not parse JSON\"}");
  }
}

void
handleScheduleDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response, uint16_t event)
{
  if(SCHEDULER_EVENT_NULL != event)
  {
    if(scheduler.removeEvent(event)) {
      response->setCode(200);
      response->print("{\"msg\":\"done\"}");
    } else {
      response->setCode(404);
      response->print("{\"msg\":\"Not found\"}");
    }
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }
}

#define SCHEDULE_PATH_LEN (sizeof("/schedule/") - 1)

void
handleSchedule(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  uint16_t event = SCHEDULER_EVENT_NULL;

  String path = request->uri();
  if(path.length() > SCHEDULE_PATH_LEN) {
    String eventStr = path.substring(SCHEDULE_PATH_LEN);
    DBUGVAR(eventStr);
    event = eventStr.toInt();
  }

  DBUGVAR(event);

  if(HTTP_GET == request->method()) {
    handleScheduleGet(request, response, event);
  } else if(HTTP_POST == request->method()) {
    handleSchedulePost(request, response, event);
  } else if(HTTP_DELETE == request->method()) {
    handleScheduleDelete(request, response, event);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

void
handleSchedulePlan(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  JsonDocument doc;

  scheduler.serializePlan(doc);
  response->setCode(200);
  serializeJson(doc, *response);

  request->send(response);
}

//----------------------------------------------------------
//
//            Limit
//
//----------------------------------------------------------

void handleLimitGet(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(limit.hasLimit())
  {
    limit.get().serialize(response);
  } else {
    response->setCode(200);
    response->print("{}");
  }
}

void handleLimitPost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  String body = request->body().toString();

    if (limit.set(body)) {
      response->setCode(201);
      response->print("{\"msg\":\"done\"}");
    } else {
      // unused for now
      response->setCode(400);
      response->print("{\"msg\":\"failed to parse JSON\"}");
    }
}

void handleLimitDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(limit.hasLimit()) {
    if (limit.clear()) {
      response->setCode(200);
      response->print("{\"msg\":\"done\"}");
    } else {
      response->setCode(500);
      response->print("{\"msg\":\"failed\"}");
    }
  } else {
    response->setCode(200);
    response->print("{\"msg\":\"no limit\"}");
  }
}

void handleLimit(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  if(HTTP_GET == request->method()) {
    handleLimitGet(request, response);
  } else if(HTTP_POST == request->method()) {
    handleLimitPost(request, response);
  } else if(HTTP_DELETE == request->method()) {
    handleLimitDelete(request, response);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

//----------------------------------------------------------
//
//            Boost
//
//----------------------------------------------------------

void handleBoostGet(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(boost.isActive())
  {
    JsonDocument doc;
    boost.serialize(doc);
    response->setCode(200);
    serializeJson(doc, *response);
  } else {
    // 200 + {} doubles as the capability probe: old firmware 404s /boost.
    response->setCode(200);
    response->print("{}");
  }
}

void handleBoostPost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  String body = request->body().toString();
  int rc = boost.arm(body.c_str());

  if(Boost_Armed == rc) {
    response->setCode(201);
    response->print("{\"msg\":\"done\"}");
  } else if(Boost_Unsupported == rc) {
    response->setCode(422);
    response->print("{\"msg\":\"no vehicle data source for this boost type\"}");
  } else {
    response->setCode(400);
    response->print("{\"msg\":\"failed to parse JSON\"}");
  }
}

void handleBoostDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(boost.cancel()) {
    response->setCode(200);
    response->print("{\"msg\":\"done\"}");
  } else {
    response->setCode(404);
    response->print("{\"msg\":\"no boost\"}");
  }
}

void handleBoost(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  if(HTTP_GET == request->method()) {
    handleBoostGet(request, response);
  } else if(HTTP_POST == request->method()) {
    handleBoostPost(request, response);
  } else if(HTTP_DELETE == request->method()) {
    handleBoostDelete(request, response);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

//----------------------------------------------------------
//
//            Energy Meter
//
//----------------------------------------------------------
void handleEmeterDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  String body = request->body().toString();
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (DeserializationError::Code::Ok == err) {
    if (!doc["hard"].isNull() && !doc["import"].isNull()) {
      bool hardreset = (bool)doc["hard"];
      bool import = (bool)doc["import"];
      if (evse.resetEnergyMeter(hardreset,import)) {
        response->setCode(200);
        response->print("{\"msg\":\"Reset done\"}");
      }
      else {
        response->setCode(500);
        response->print("{\"msg\":\"Reset failed\"}");
      }

    }
    else {
      response->setCode(500);
      response->print("{\"msg\":\"Reset Failed\"}");
    }
  }
  else {
    response->setCode(500);
    response->print("{\"msg\":\"reset Failed\"}");
  }
}

void handleEmeter(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if (false == requestPreProcess(request, response))
  {
    return;
  }

  if (HTTP_DELETE == request->method())
  {
    handleEmeterDelete(request, response);
  }
  else
  {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}



  //----------------------------------------------------------

  void handleOverrideGet(MongooseHttpServerRequest * request, MongooseHttpServerResponseStream * response)
  {
    if (manual.isActive())
    {
      EvseProperties props;
      manual.getProperties(props);
      props.serialize(response);
    } else {
    response->setCode(200);
    response->print("{}");
  }
}

void handleOverridePost(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  String body = request->body().toString();

  EvseProperties props;
  if(props.deserialize(body))
  {
    if(manual.claim(props)) {
      response->setCode(201);
      response->print("{\"msg\":\"Created\"}");
      mqtt.publishOverride();  // update override state to mqtt
    } else {
      response->setCode(500);
      response->print("{\"msg\":\"Failed to claim manual override\"}");
    }
  } else {
    response->setCode(400);
    response->print("{\"msg\":\"Failed to parse JSON\"}");
  }
}

void handleOverrideDelete(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(manual.release()) {
    response->setCode(200);
    response->print("{\"msg\":\"Deleted\"}");
    mqtt.publishOverride();  // update override state to mqtt
  } else {
    response->setCode(500);
    response->print("{\"msg\":\"Failed to release manual override\"}");
  }
}

void handleOverridePatch(MongooseHttpServerRequest *request, MongooseHttpServerResponseStream *response)
{
  if(manual.toggle())
  {
    response->setCode(200);
    response->print("{\"msg\":\"Updated\"}");
    mqtt.publishOverride();  // update override state to mqtt
  } else {
    response->setCode(500);
    response->print("{\"msg\":\"Failed to toggle manual override\"}");
  }
}

void
handleOverride(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }

  if(HTTP_GET == request->method()) {
    handleOverrideGet(request, response);
  } else if(HTTP_POST == request->method()) {
    handleOverridePost(request, response);
  } else if(HTTP_DELETE == request->method()) {
    handleOverrideDelete(request, response);
  } else if(HTTP_PATCH == request->method()) {
    handleOverridePatch(request, response);
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }

  request->send(response);
}

// -------------------------------------------------------------------
// Reset config and reboot
// url: /reset
// -------------------------------------------------------------------
void
handleRst(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  config_reset();
  ESPAL.eraseConfig();

  response->setCode(200);
  response->print("1");
  request->send(response);

  restart_system();
}


// -------------------------------------------------------------------
// Restart (Reboot gateway or evse)
// url: /restart
// -------------------------------------------------------------------

#ifdef ENABLE_SD_CARD
// POST /sdcard/format: wipe the microSD card and re-provision it (energy-log
// ring + config mirror). Asynchronous: returns {"msg":"started"} at once and
// /status sd_status walks "formatting" -> "creating log" -> "mounted".
static void
handleSdCardFormat(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }
  if(HTTP_POST != request->method()) {
    response->setCode(405);
    response->print("{\"msg\":\"POST only\"}");
  } else if(sd_card_busy()) {
    response->setCode(409);
    response->print("{\"msg\":\"busy\"}");
  } else if(!sd_card_mounted()) {
    response->setCode(404);
    response->print("{\"msg\":\"no card\"}");
  } else if(sd_card_request_format()) {
    response->setCode(200);
    response->print("{\"msg\":\"started\"}");
  } else {
    response->setCode(500);
    response->print("{\"msg\":\"failed\"}");
  }
  request->send(response);
}
#endif

void
handleRestart(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  if (HTTP_GET == request->method()) {
    response->setCode(200);
    response->print("1");
    request->send(response);
    restart_system();
  }
  else if (HTTP_POST == request->method()) {
    String body = request->body().toString();
    // Deserialize the JSON document
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, body);
    if(!error)
    {
      if(doc["device"].is<const char*>()){
        if (strcmp(doc["device"], "gateway") == 0 ) {
          response->setCode(200);
          response->print("{\"msg\":\"restart gateway\"}");
          request->send(response);
          restart_system();
        }
        else if (strcmp(doc["device"], "evse") == 0) {
          response->setCode(200);
          response->print("{\"msg\":\"restart evse\"}");
          request->send(response);
          evse.restartEvse();
        }
        else {
          response->setCode(404);
          response->print("{\"msg\":\"unknown device\"}");
          request->send(response);
        }
      }
      else {
        response->setCode(400);
        response->print("{\"msg\":\"wrong payload\"}");
        request->send(response);
      }
    } else {
      response->setCode(400);
      response->print("{\"msg\":\"Couldn't parse json\"}");
      request->send(response);
    }
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
    request->send(response);
  }
}

// -------------------------------------------------------------------
// Emoncms describe end point,
// Allows local device discover using https://github.com/emoncms/find
// url: //emoncms/describe
// -------------------------------------------------------------------
void handleDescribe(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseBasic *response = request->beginResponse();
  response->setCode(200);
  response->setContentType(CONTENT_TYPE_TEXT);
  response->addHeader("Access-Control-Allow-Origin", "*");
  response->setContent("openevse");
  request->send(response);
}

void handleAddRFID(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  if(!config_rfid_enabled()) {
    response->setCode(400);
    response->addHeader("Access-Control-Allow-Origin", "*");
    response->print("{\"msg\":\"RFID is not enabled, add it in Charge Manager first\"}");
    request->send(response);
    return;
  }

  response->setCode(200);
  response->addHeader("Access-Control-Allow-Origin", "*");
  response->print("{\"msg\":\"Waiting for badge\"}");
  request->send(response);
  yield();
  rfid.waitForTag();
}

// -------------------------------------------------------------------
// Reset the relay contact-life health estimate ($FH via EvseManager,
// requires the controller's RELAY_HEALTH feature) - use after a physical
// relay replacement, so the accumulator doesn't carry over wear from the
// old relay.
// url: /relay/reset
// -------------------------------------------------------------------
void handleRelayHealthReset(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  evse.resetRelayHealth([request, response](int ret) {
    response->setCode(RAPI_RESPONSE_OK == ret ? 200 : 500);
    response->print(RAPI_RESPONSE_OK == ret ? "{\"msg\":\"done\"}" : "{\"msg\":\"error\"}");
    request->send(response);
  });
}

// -------------------------------------------------------------------
// Manually run the stuck-relay recovery cycle ($FK via EvseManager,
// requires firmware 9.3.0+ / ADVPWR). NAK'd by the controller if an EV is
// connected. Blocking on the controller side for up to ~30s - the HTTP
// response is deferred until the async RAPI callback fires (EvseMonitor
// pauses its own periodic polling for the duration, see
// _relay_recovery_in_flight) rather than blocking this request thread, so
// the rest of the server stays responsive while the cycle runs.
// url: /relay/recovery
// -------------------------------------------------------------------
void handleRelayRecovery(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
    return;
  }
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  evse.runStuckRelayRecovery([request, response](int ret) {
    response->setCode(RAPI_RESPONSE_OK == ret ? 200 : 500);
    response->print(RAPI_RESPONSE_OK == ret ? "{\"msg\":\"done\"}" : "{\"msg\":\"error\"}");
    request->send(response);
  });
}

#ifdef ENABLE_CABLE_TEMP
// -------------------------------------------------------------------
// Cable NTC thermistor monitoring ($GN/$SN via EvseManager, controller
// firmware 9.4.0+). Four logical sources - EV1/EV2 on the EV cable, IN1/IN2
// on the input cable - each with its own reading, thermistor parameters,
// calibration offset and shutdown threshold.
//
// Lives on its own endpoint rather than in /config because the per-source
// configuration is 20 fields and /config's document capacity is documented
// as nearly exhausted. /config keeps only the `cable_temp` on/off flag; the
// live readings are also in /status for telemetry consumers.
//
// GET  /cabletemp -> {"supported":bool,"enabled":bool,"sources":[...]}
// POST /cabletemp <- {"source":0-3,"pin":0-2[,"r25":..,"beta":..,
//                     "offset_c10":..,"panic_c10":..]}
//   Omitting the calibration fields reassigns the pin only, leaving the
//   thermistor parameters alone. Ranges are enforced by the controller,
//   which NAKs anything outside them.
//   n.b. assigning a source to pin 1 (PP_READ) makes the controller turn PP
//   auto-ampacity off - the two cannot share that pin.
// url: /cabletemp
// -------------------------------------------------------------------
void handleCableTemp(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
    return;
  }

  static const char * const source_names[OPENEVSE_CABLE_TEMP_SOURCE_COUNT] = {
    "ev1", "ev2", "in1", "in2"
  };

  if(HTTP_GET == request->method())
  {
    JsonDocument doc;

    doc["supported"] = evse.isCableTempKnown();
    doc["enabled"] = evse.isCableTempEnabled();

    JsonArray sources = doc["sources"].to<JsonArray>();
    for(uint8_t i = 0; i < OPENEVSE_CABLE_TEMP_SOURCE_COUNT; i++)
    {
      JsonObject src = sources.add<JsonObject>();
      src["source"] = i;
      src["name"] = source_names[i];
      src["pin"] = evse.getCableTempPin(i);
      // 0=ok 1=not installed/unassigned 2=open circuit 3=shorted
      src["status"] = evse.getCableTempStatus(i);
      // Omitted rather than sent as 0 when there is no reading, so a client
      // can't mistake "no sensor" for "0 C" - status says which it is
      if(evse.isCableTempValid(i)) {
        src["temperature"] = evse.getCableTemp(i);
      }
      if(evse.isCableTempConfigValid(i)) {
        src["r25"] = evse.getCableTempR25(i);
        src["beta"] = evse.getCableTempBeta(i);
        src["offset_c10"] = evse.getCableTempOffsetC10(i);
        src["panic_c10"] = evse.getCableTempPanicC10(i);
      }
    }

    response->setCode(200);
    serializeJson(doc, *response);
    request->send(response);
    return;
  }

  if(HTTP_POST != request->method()) {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
    request->send(response);
    return;
  }

  MongooseString body = request->body();
  JsonDocument doc;
  if(deserializeJson(doc, body.c_str(), body.length())) {
    response->setCode(400);
    response->print("{\"msg\":\"Could not parse JSON\"}");
    request->send(response);
    return;
  }

  if(doc["source"].isNull() || doc["pin"].isNull()) {
    response->setCode(400);
    response->print("{\"msg\":\"source and pin are required\"}");
    request->send(response);
    return;
  }

  // Bounds-check here as well as in the library: these index the cached
  // per-source arrays on the way back out, and a bad index would otherwise
  // only be caught after the RAPI round trip.
  int source = doc["source"] | -1;
  int pin = doc["pin"] | -1;
  if(source < 0 || source >= OPENEVSE_CABLE_TEMP_SOURCE_COUNT ||
     pin < 0 || pin > OPENEVSE_CABLE_TEMP_PIN_PP2) {
    response->setCode(400);
    response->print("{\"msg\":\"source must be 0-3 and pin 0-2\"}");
    request->send(response);
    return;
  }

  auto done = [request, response](int ret) {
    response->setCode(RAPI_RESPONSE_OK == ret ? 200 : 500);
    response->print(RAPI_RESPONSE_OK == ret ? "{\"msg\":\"done\"}" : "{\"msg\":\"error\"}");
    request->send(response);
  };

  // All four calibration fields together, or none of them: the controller's
  // full-configuration form is all-or-nothing, and filling the gaps from the
  // local cache would silently write back a stale value if the cache were
  // cold or another client had changed it.
  bool hasCal = !doc["r25"].isNull() && !doc["beta"].isNull() &&
                !doc["offset_c10"].isNull() && !doc["panic_c10"].isNull();
  bool anyCal = !doc["r25"].isNull() || !doc["beta"].isNull() ||
                !doc["offset_c10"].isNull() || !doc["panic_c10"].isNull();

  if(anyCal && !hasCal) {
    response->setCode(400);
    response->print("{\"msg\":\"r25, beta, offset_c10 and panic_c10 must be set together\"}");
    request->send(response);
    return;
  }

  if(hasCal) {
    evse.setCableTempConfig((uint8_t)source, (uint8_t)pin,
                            doc["r25"].as<uint32_t>(), doc["beta"].as<uint32_t>(),
                            doc["offset_c10"].as<int32_t>(), doc["panic_c10"].as<int32_t>(),
                            done);
  } else {
    evse.setCableTempPin((uint8_t)source, (uint8_t)pin, done);
  }
}

#endif // ENABLE_CABLE_TEMP

String delayTimer = "0 0 0 0";

static const __FlashStringHelper *rapiErrorName(int ret)
{
  return
    RAPI_RESPONSE_QUEUE_FULL == ret ? F("RAPI_RESPONSE_QUEUE_FULL") :
    RAPI_RESPONSE_BUFFER_OVERFLOW == ret ? F("RAPI_RESPONSE_BUFFER_OVERFLOW") :
    RAPI_RESPONSE_TIMEOUT == ret ? F("RAPI_RESPONSE_TIMEOUT") :
    RAPI_RESPONSE_OK == ret ? F("RAPI_RESPONSE_OK") :
    RAPI_RESPONSE_NK == ret ? F("RAPI_RESPONSE_NK") :
    RAPI_RESPONSE_INVALID_RESPONSE == ret ? F("RAPI_RESPONSE_INVALID_RESPONSE") :
    RAPI_RESPONSE_CMD_TOO_LONG == ret ? F("RAPI_RESPONSE_CMD_TOO_LONG") :
    RAPI_RESPONSE_BAD_CHECKSUM == ret ? F("RAPI_RESPONSE_BAD_CHECKSUM") :
    RAPI_RESPONSE_BAD_SEQUENCE_ID == ret ? F("RAPI_RESPONSE_BAD_SEQUENCE_ID") :
    RAPI_RESPONSE_ASYNC_EVENT == ret ? F("RAPI_RESPONSE_ASYNC_EVENT") :
    RAPI_RESPONSE_BLOCKED == ret ? F("RAPI_RESPONSE_BLOCKED") :
    F("UNKNOWN");
}

static const char RAPI_PAGE_HEAD[] PROGMEM =
  "<html><font size='20'><font color=006666>Open</font><b>EVSE</b></font><p>"
  "<b>Open Source Hardware</b><p>RAPI Command Sent<p>Common Commands:<p>"
  "Set Current - $SC XX<p>Set Service Level - $SL 1 - $SL 2 - $SL A<p>"
  "Get Real-time Current - $GG<p>Get Temperatures - $GP<p>"
  "<p>"
  "<form method='post' action='r'><label><b><i>RAPI Command:</b></i></label>"
  "<input id='rapi' name='rapi' length=32><p><input type='submit'></form>";

static const char RAPI_PAGE_TAIL[] PROGMEM =
  "<script type='text/javascript'>document.getElementById('rapi').focus();</script>"
  "<p></html>\r\n\r\n";

// What a /r request needs once the controller has answered. Heap-allocated
// and handed to the RAPI callback as one pointer: RapiSender stores handlers
// inline in a few words, so the request cannot be captured piecemeal.
struct RapiRequest
{
  MongooseHttpServerRequest *request;   // NULL once the client has gone away
  MongooseHttpServerResponseStream *response;
  bool json;
  String rapi;
};

// /r requests waiting on the controller. Mongoose deletes the request when
// the client closes, so the callback must not touch one that is no longer
// here: handleRapiClose() unhooks it and rapiRespond() then just tidies up.
// One slot per RapiSender queue entry is the most that can ever be waiting.
static RapiRequest *rapiInFlight[RAPI_MAX_COMMANDS] = {};

static bool rapiTrack(RapiRequest *req)
{
  for(auto &slot : rapiInFlight) {
    if(nullptr == slot) {
      slot = req;
      return true;
    }
  }
  return false;
}

static void rapiUntrack(RapiRequest *req)
{
  for(auto &slot : rapiInFlight) {
    if(req == slot) {
      slot = nullptr;
    }
  }
}

static void handleRapiClose(MongooseHttpServerRequest *request)
{
  for(auto &slot : rapiInFlight) {
    if(slot && slot->request == request) {
      DBUGF("Client gone before RAPI reply: %s", slot->rapi.c_str());
      slot->request = nullptr;
    }
  }
}

// Finish a /r request: render the controller's answer (or the failure) as
// JSON or as the legacy HTML page, send it, and release the context.
static void rapiRespond(RapiRequest *req, int ret, const String &rapiString)
{
  rapiUntrack(req);
  if(nullptr == req->request) {
    // Nobody left to answer; the response was never handed to the request.
    delete req->response;
    delete req;
    return;
  }

  int code = 200;
  String page;

  if(!req->json) {
    page = FPSTR(RAPI_PAGE_HEAD);
  }

  if(RAPI_RESPONSE_OK == ret || RAPI_RESPONSE_NK == ret)
  {
    if(req->json) {
      // Through the serializer, not string concatenation: the command is
      // caller-supplied and a quote in it must not escape the value.
      JsonDocument doc;
      doc["cmd"] = req->rapi;
      doc["ret"] = rapiString;
      serializeJson(doc, page);
    } else {
      page += html_escape(req->rapi);
      page += F("<p>&gt;");
      page += html_escape(rapiString);
    }
  }
  else
  {
    if(req->json) {
      JsonDocument doc;
      doc["cmd"] = req->rapi;
      doc["error"] = String(rapiErrorName(ret));
      serializeJson(doc, page);
    } else {
      page += html_escape(req->rapi);
      page += F("<p><strong>Error:</strong>");
      page += rapiErrorName(ret);
    }
    code = RAPI_RESPONSE_BLOCKED == ret ? 400 : 500;
  }

  if(!req->json) {
    page += FPSTR(RAPI_PAGE_TAIL);
  }

  req->response->setCode(code);
  req->response->print(page);
  req->request->send(req->response);
  delete req;
}

// -------------------------------------------------------------------
// Send an arbitrary RAPI command to the controller.
// url: /r, /rapi   params: rapi=<command>  json=1 for a JSON reply
//
// The command goes through the async RapiSender queue and the HTTP response
// is deferred to its completion callback, the same way /relay/reset and
// /relay/recovery work. The old sendCmdSync() spun on this task without
// polling Mongoose or feeding the watchdog, so anything long already in the
// queue ahead of it - a stuck-relay recovery ($FK) can take 30 s - held the
// whole server and then tripped the 5 s task watchdog.
// -------------------------------------------------------------------
void
handleRapi(MongooseHttpServerRequest *request) {
  bool json = isPositive(request, "json");

  MongooseHttpServerResponseStream *response;
  if(false == requestPreProcess(request, response, json ? CONTENT_TYPE_JSON : CONTENT_TYPE_HTML)) {
    return;
  }

  if(!request->hasParam("rapi"))
  {
    // Just the page (or, in JSON mode, nothing): no command, nothing to gate.
    response->setCode(200);
    if(!json) {
      response->print(FPSTR(RAPI_PAGE_HEAD));
      response->print(FPSTR(RAPI_PAGE_TAIL));
    }
    request->send(response);
    return;
  }

  // A RAPI command can change anything on the controller, so it is an
  // actuator like /reset: no bare cross-site GET. The app sends the header;
  // the form above posts.
  if(!actuatorMethodAllowed(request, response)) {
    return;
  }

  RapiRequest *req = new RapiRequest{request, response, json, request->getParam("rapi")};

  // The installer can lift the filter for this console for a while
  // (POST /installer/rapi). The override is global, and with no web login a
  // cross-site form POST reaches here unauthenticated, so a command that only
  // passes because of it must also carry the app's header, which such a form
  // cannot set. The app's console always sends it.
  bool blocked = evse.isRapiCommandBlocked(req->rapi);
  if(blocked && evse.isRapiConsoleUnlocked() &&
     request->headers("X-Requested-With").equals("OpenEVSE"))
  {
    blocked = false;
  }
  if(blocked)
  {
    rapiRespond(req, RAPI_RESPONSE_BLOCKED, "");
    return;
  }

  if(!rapiTrack(req))
  {
    rapiRespond(req, RAPI_RESPONSE_QUEUE_FULL, "");
    return;
  }

  DBUGVAR(req->rapi);
  rapiSender.sendCmd(req->rapi, [req](int ret)
  {
    DBUGVAR(ret);
    // Read the answer now, before anything else queued behind us overwrites
    // the sender's buffer.
    String rapiString = rapiSender.getResponse();

    // Fake $GD if not supported by firmware
    if(RAPI_RESPONSE_OK == ret && req->rapi.startsWith(F("$ST"))) {
      delayTimer = req->rapi.substring(4);
    }
    if(RAPI_RESPONSE_NK == ret)
    {
      if(req->rapi.equals(F("$GD"))) {
        ret = RAPI_RESPONSE_OK;
        rapiString = F("$OK ");
        rapiString += delayTimer;
      }
      else if(req->rapi.startsWith(F("$FF")))
      {
        // Legacy controllers without $FF take the same flag via $S.
        String fallback = F("$S");
        fallback += req->rapi.substring(4);
        DBUGF("Attempting legacy FF support: %s", fallback.c_str());

        rapiSender.sendCmd(fallback, [req](int ret) {
          rapiRespond(req, ret, rapiSender.getResponse());
        });
        return;
      }
    }

    rapiRespond(req, ret, rapiString);
  });
}

void handleNotFound(MongooseHttpServerRequest *request)
{
  // Not a dynamic handler, check the static resources
  if(web_static_handle(request)) {
    return;
  }

  DBUG("NOT_FOUND: ");
  dumpRequest(request);

  if(net.isWifiModeAp()) {
    // Redirect to the home page in AP mode (for the captive portal)
    MongooseHttpServerResponseStream *response = request->beginResponseStream();
    response->setContentType(CONTENT_TYPE_HTML);

    String url = F("http://");
    url += net.getIp();

    String s = F("<html>");
    s += F("<head><meta http-equiv=\"Refresh\" content=\"0; url=");
    s += url;
    s += F("\" /></head><body><a href=\"");
    s += url;
    s += F("\">OpenEVSE</a></body></html>");

    response->setCode(301);
    response->addHeader(F("Location"), url);
    response->print(s);
    request->send(response);
  } else {
    request->send(404);
  }
}

void handleHttpsRedirect(MongooseHttpServerRequest *request)
{
  MongooseHttpServerResponseStream *response = request->beginResponseStream();
  response->setContentType(CONTENT_TYPE_HTML);

  // The Host header carries the port the client reached us on, which is the
  // HTTP listener's -- redirecting to it verbatim would just bounce the browser
  // back here. Keep the hostname the user typed (it has to match the
  // certificate) and substitute the HTTPS port.
  String host = request->host().toString();
  int portSep = host.lastIndexOf(':');
  // An unbracketed ':' in an IPv6 literal is part of the address, not a port.
  if(portSep >= 0 && host.indexOf(']') < portSep) {
    host.remove(portSep);
  }

  String url = F("https://");
  url += host;
  if(443 != www_https_port) {
    url += ":";
    url += String(www_https_port);
  }
  url += request->uri().toString();

  String s = F("<html>");
  s += F("<head><meta http-equiv=\"Refresh\" content=\"0; url=");
  s += url;
  s += F("\" /></head><body><a href=\"");
  s += url;
  s += F("\">OpenEVSE</a></body></html>");

  response->setCode(301);
  response->addHeader(F("Location"), url);
  response->print(s);
  request->send(response);
}

void onWsFrame(MongooseHttpWebSocketConnection *connection, int flags, uint8_t *data, size_t len)
{
  DBUGF("Got message %.*s", len, (const char *)data);
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, data, len);
  if (!error) {
    if (!doc["ping"].isNull())
      {
        // answer pong
        connection->send("{\"pong\": 1}");
      }

    // Handle load sharing allocation from controller (member side)
    if (!doc["loadsharing"].isNull()) {
      JsonObject ls = doc["loadsharing"];
      if (!ls["target_current"].isNull()) {
        double targetCurrent = ls["target_current"].as<double>();
        String reason = !ls["reason"].isNull() ? ls["reason"].as<String>() : "allocation";

        DBUGF("LoadSharing: Received allocation %.1fA (reason: %s)", targetCurrent, reason.c_str());

        if (loadSharingGroupState.isMember()) {
          loadSharingGroupState.recordAllocationReceived();
          shaper.setLoadSharingLimit(targetCurrent, reason == "failsafe_disabled");
        }
      }
    }
  }
}

// Websocket auth gate.
//
// On Mongoose 6 the library dispatched the handshake request to the endpoint's
// onRequest handler, so onWsAuthenticate() could answer 401 before the upgrade.
// The Mongoose 7 library performs mg_ws_upgrade() inside the connection's
// constructor, so no request handler can run first and that gate is unreachable
// here. The handshake request is duplicated into the connection though
// (MG_COPY_HTTP_MESSAGE), so its Authorization/Cookie headers are still
// readable at connect time — check them here and drop an unauthenticated client
// before it is sent anything.
//
// Difference from the Mongoose 6 path: the client sees the 101 followed by an
// immediate close rather than a 401. Nothing is served either way.
static bool wsAuthorise(MongooseHttpWebSocketConnection *connection)
{
  if(isAuthenticated(connection)) {
    return true;
  }

  DBUGF("Rejecting unauthenticated websocket client");
  // MongooseSocket::disconnect() is protected, so close the underlying
  // connection directly. is_closing rather than is_draining: draining flushes
  // queued data first and sendAll() (e.g. the DBUGF above feeding
  // /debug/console) would still write to this rejected client.
  connection->getConnection()->is_closing = 1;
  return false;
}

// --- /ws field filter (ws_field_filter.h) ---------------------------------
// A client that connected to /ws?fields=... is recorded here by its Mongoose
// connection id. Ids are never reused, so an entry left by a closed client
// can't be mistaken for a new one; such entries are dropped on the next walk.
struct WsFieldFilter {
  unsigned long id;
  std::string fields;
  uint32_t lastSent;
};
static std::vector<WsFieldFilter> ws_field_filters;

// Copy the fields of `src` that `fields` selects into `dst`; false if none.
static bool ws_field_filter_apply(const std::string &fields, JsonDocument &src, JsonDocument &dst)
{
  bool any = false;
  for(JsonPair kv : src.as<JsonObject>()) {
    if(ws_field_filter_wants(fields, kv.key().c_str())) {
      dst[kv.key()] = kv.value();
      any = true;
    }
  }
  return any;
}

// Call `fn` for every open /ws client with its filter (nullptr if it has
// none), then drop the filters of clients that have gone.
template <typename Fn>
static void ws_for_each_client(Fn fn)
{
  if(!http_server_started && !https_server_started) {
    return;
  }
  std::vector<unsigned long> live;
  for(mg_connection *c = Mongoose.getMgr()->conns; c != nullptr; c = c->next) {
    if(!c->is_websocket || c->is_closing ||
       MongooseHttpWebSocketConnection::Type != c->data[MONGOOSE_SOCKET_TYPE]) {
      continue;
    }
    MongooseHttpWebSocketConnection *to = (MongooseHttpWebSocketConnection *)c->fn_data;
    if(!to->uri().equals("/ws")) {
      continue;
    }
    WsFieldFilter *filter = nullptr;
    for(auto &f : ws_field_filters) {
      if(f.id == c->id) {
        filter = &f;
        live.push_back(c->id);
        break;
      }
    }
    fn(to, filter);
  }
  if(live.size() != ws_field_filters.size()) {
    ws_field_filters.erase(std::remove_if(ws_field_filters.begin(), ws_field_filters.end(),
      [&live](const WsFieldFilter &f) {
        return std::find(live.begin(), live.end(), f.id) == live.end();
      }), ws_field_filters.end());
  }
}

// Filtered clients that have been sent nothing for WS_FIELD_FILTER_HEARTBEAT_MS
// get an empty frame, so a load-sharing poller sees the peer is still there.
static void ws_field_filter_heartbeat()
{
  if(ws_field_filters.empty()) {
    return;
  }
  uint32_t now = millis();
  bool due = false;
  for(const auto &f : ws_field_filters) {
    due = due || ws_field_filter_heartbeat_due(now, f.lastSent);
  }
  if(!due) {
    return;
  }
  ws_for_each_client([now](MongooseHttpWebSocketConnection *to, WsFieldFilter *filter) {
    if(filter && ws_field_filter_heartbeat_due(now, filter->lastSent)) {
      to->send("{}");
      filter->lastSent = now;
    }
  });
}

void onWsConnect(MongooseHttpWebSocketConnection *connection)
{
  if(false == wsAuthorise(connection)) {
    return;
  }

  DBUGF("New client connected over ws");
  // pushing states to client
  JsonDocument doc;
  buildStatus(doc);

  // Send only to the client that just connected. This used to call
  // web_server_event(), which broadcasts to every open websocket -- so one
  // client reconnecting pushed a full status to all of them. Under a
  // reconnect storm (a Home Assistant integration retrying, say) that
  // multiplies into a burst of full-status sends against connections that
  // never asked for one, straight into send buffers with no backpressure.
  String json;
  String spec = connection->getParam("fields");
  std::string fields;
  if(ws_field_filter_parse(spec.c_str(), spec.length(), fields)) {
    // An object from the start, so a filter matching nothing sends {} (the
    // filtered heartbeat's shape) rather than an empty document's null.
    JsonDocument part;
    part.to<JsonObject>();
    ws_field_filter_apply(fields, doc, part);
    serializeJson(part, json);
    ws_field_filters.push_back({ connection->getConnection()->id, std::move(fields), (uint32_t)millis() });
  } else {
    json.reserve(measureJson(doc) + 1);
    serializeJson(doc, json);
  }
  connection->send(json);
}

/*
 * Really simple 'conversion' of ASCII to UTF-8, basically only a few places send >127 chars
 * so just filter those to be acceptable as UTF-8
 */
static void web_server_send_all(const char *endpoint, const uint8_t *buffer, size_t size)
{
  // sendAll() walks the shared Mongoose manager's connections, so one call
  // reaches clients on both listeners; calling it per server sends twice.
  if(http_server_started) {
    http_server.sendAll(endpoint, WEBSOCKET_OP_TEXT, buffer, size);
  } else if(https_server_started) {
    https_server.sendAll(endpoint, WEBSOCKET_OP_TEXT, buffer, size);
  }
}

void web_server_send_ascii_utf8(const char *endpoint, const uint8_t *buffer, size_t size)
{
  char temp[size];
  for(int i = 0; i < size; i++) {
    temp[i] = buffer[i] & 0x7f;
  }
  web_server_send_all(endpoint, (const uint8_t *)temp, size);
}

void handleMqttAction(MongooseHttpServerRequest *request) {
  MongooseHttpServerResponseStream *response;
  if (false == requestPreProcess(request, response)) return;

  if (HTTP_GET == request->method()) {
    JsonDocument doc;
    doc["mqtt_connected"] = (int)mqtt.isConnected();
    doc["mqtt_status"]    = mqtt.getMqttStatus();
    if (mqtt.getBrokerIp()[0] != '\0')
      doc["mqtt_broker_ip"]      = mqtt.getBrokerIp();
    if (mqtt.getBrokerVersion()[0] != '\0')
      doc["mqtt_broker_version"] = mqtt.getBrokerVersion();
    if (mqtt.getConnectedSince() > 0)
      doc["mqtt_connected_since"] = (uint32_t)mqtt.getConnectedSince();
    if (mqtt.getLastRxTime() > 0)
      doc["mqtt_last_rx"]         = (uint32_t)mqtt.getLastRxTime();
    // Always include error fields (empty string when no failure) so the GUI can
    // clear a previously-shown reason once reconnected.
    doc["mqtt_error"]        = mqtt.getErrorCategory();
    doc["mqtt_error_detail"] = mqtt.getErrorDetail();
    response->setCode(200);
    serializeJson(doc, *response);
  } else if (HTTP_POST == request->method()) {
    mqtt.restartConnection();
    response->setCode(200);
    response->print("{\"msg\":\"done\"}");
  } else {
    response->setCode(405);
    response->print("{\"msg\":\"Method not allowed\"}");
  }
  request->send(response);
}

static void registerWebServerRoutes(MongooseHttpServer &server, bool isHttps)
{
  // Server startup (and the HTTP->HTTPS redirect) now lives in
  // web_server_setup(), which registers these routes against both the HTTP and
  // the HTTPS server, so it must not be repeated per-registration here.

  // Session management (no auth gate — user must reach these unauthenticated)
  server.on("/login", [isHttps](MongooseHttpServerRequest *request) {
    handleLogin(request, isHttps);
  });
  server.on("/logout", handleLogout);

  // Handle status updates
  server.on("/status", handleStatus);
  server.on("/config", handleConfig);

  // Handle HTTP web interface button presses
  server.on("/teslaveh", handleTeslaVeh);
  server.on("/tesla/vehicles", handleTeslaVeh);
  server.on("/settime", handleSetTime);
  server.on("/reset", handleRst);
  server.on("/restart", handleRestart);
#ifdef ENABLE_SD_CARD
  server.on("/sdcard/format", handleSdCardFormat);
#endif
  server.on("/rapi")->onRequest(handleRapi)->onClose(handleRapiClose);
  server.on("/r")->onRequest(handleRapi)->onClose(handleRapiClose);
  server.on("/scan", handleScan);
  server.on("/apoff", handleAPOff);
  server.on("/divertmode", handleDivertMode);
  server.on("/shaper", handleCurrentShaper);
  server.on("/emoncms/describe", handleDescribe);
  server.on("/rfid/add", handleAddRFID);
  server.on("/rfid/users", handleRfidUsers);
  server.on("/relay/reset", handleRelayHealthReset);
  server.on("/relay/recovery", handleRelayRecovery);
#ifdef ENABLE_CABLE_TEMP
  server.on("/cabletemp", handleCableTemp);
#endif // ENABLE_CABLE_TEMP

  // ArduinoMongoose matches the most recently registered route first, so a
  // specific sub-path must be registered AFTER the wildcard that covers it,
  // or the wildcard swallows it ("/schedule/plan" was answered as event "plan").
  server.on("/schedule", handleSchedule);
  server.on("/schedule/#", handleSchedule); // sub-path is the event id (exact match otherwise)
  server.on("/schedule/plan", handleSchedulePlan);

  server.on("/claims/#", handleEvseClaims);
  server.on("/claims/target", handleEvseClaimsTarget);
  server.on("/claims", handleEvseClaims);

  server.on("/override", handleOverride);

  server.on("/logs", handleEventLogs);
  server.on("/logs/#", handleEventLogs); // sub-path is the page (exact match otherwise)
  server.on("/logs/export", handleLogsExport); // after "/logs/#" -- see "/schedule/plan"
  server.on("/certificates/#", handleCertificates);
  server.on("/certificates", handleCertificates);
  server.on("/limit", handleLimit);
  server.on("/boost", handleBoost);
  server.on("/notifications/ack", handleNotificationAck);
  server.on("/notifications", handleNotifications);
  server.on("/installer/verify", handleInstallerVerify);
  server.on("/installer/password", handleInstallerPassword);
  server.on("/installer/maxcurrent", handleInstallerMaxCurrent);
  server.on("/installer/rapi", handleInstallerRapi);
  server.on("/emeter", handleEmeter);
  server.on("/time", handleTime);
  server.on("/mqtt", handleMqttAction);

#ifndef ENABLE_TSDB
  server.on("/energy/raw", handleEnergyRaw);
  server.on("/energy/daily", handleEnergyDaily);
  server.on("/energy/monthly", handleEnergyMonthly);
  server.on("/energy/annual", handleEnergyAnnual);
#else // ENABLE_TSDB
  server.on("/energy/raw", handleEnergyRaw);
  server.on("/energy/daily", handleEnergyDaily);
  server.on("/energy/weekly", handleEnergyWeekly);
  server.on("/energy/monthly", handleEnergyMonthly);
  server.on("/energy/annual", handleEnergyAnnual);
#endif // ENABLE_TSDB

  // Simple Firmware Update Form
  server.on("/update")->
    onRequest(handleUpdateRequest)->
    onUpload(handleUpdateUpload)->
    onClose(handleUpdateClose);

  // In-place 16MB flash repartition (16MB module flashed with 4MB layout)
  server.on("/migrate/expand16mb", handleMigrateExpand16mb);
  server.on("/migrate/status", handleMigrateStatus);
  server.on("/migrate/coredump", handleMigrateCoredump);

  server.on("/debug", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
      return;
    }

    response->setCode(200);
    response->setContentType(CONTENT_TYPE_TEXT);
    response->addHeader("Access-Control-Allow-Origin", "*");
    SerialDebug.printBuffer(*response);
    request->send(response);
  });

  // -----------------------------------------------------------------
  // Last-panic forensics. A crash on a deployed unit leaves a core dump in
  // flash that outlives the reboot; these two endpoints are what make it
  // reachable without a serial cable.
  //
  //   GET    /debug/crash      decoded summary (task, PC, backtrace)
  //   DELETE /debug/crash      clear it, so the next panic is unambiguous
  //   GET    /debug/crash/raw  the image itself, for esp-coredump
  // -----------------------------------------------------------------
  server.on("/debug/crash", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
      return;
    }

    if(HTTP_DELETE == request->method()) {
      bool erased = diagnostics_coredump_erase();
      response->setCode(erased ? 200 : 500);
      response->print(erased ? F("{\"msg\":\"erased\"}") : F("{\"msg\":\"error\"}"));
      request->send(response);
      return;
    }

    JsonDocument doc;
    diagnostics_coredump_json(doc);
    response->setCode(200);
    serializeJson(doc, *response);
    request->send(response);
  });

  // GET /debug/heapmap  plain-text layout of the INTERNAL heap (largest live
  // blocks, largest free gaps, size histogram) via heap_caps_walk(). For
  // answering "what is fragmenting DRAM" without heap tracing.
  server.on("/debug/heapmap", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
      return;
    }
    String report;
    diagnostics_heapmap(report);
    response->setCode(200);
    response->print(report);
    request->send(response);
  });

  server.on("/debug/crash/raw", [](MongooseHttpServerRequest *request) {
    dumpRequest(request);

    // Not routed through requestPreProcess: that opens a buffered stream
    // response, and the whole point here is to send from a flash mapping
    // instead of buffering the image in a heap that has no room for it.
    if(!isAuthenticated(request)) {
      request->requestAuthentication(esp_hostname);
      return;
    }

    const uint8_t *data = NULL;
    size_t len = 0;
    if(!diagnostics_coredump_image(&data, &len)) {
      MongooseHttpServerResponseStream *response = request->beginResponseStream();
      response->setContentType(CONTENT_TYPE_JSON);
      response->setCode(404);
      response->print(F("{\"msg\":\"none\"}"));
      request->send(response);
      return;
    }

    MongooseHttpServerResponseBasic *response = request->beginResponse();
    response->setCode(200);
    response->setContentType("application/octet-stream");
    response->setContentLength(len);
    response->addHeader(F("Content-Disposition"), F("attachment; filename=\"coredump.bin\""));
    response->addHeader(F("Cache-Control"), F("no-store"));
    response->setContent(data, len);
    request->send(response);
  });

#if ENABLE_CRASH_UPLOAD
  // Crash reporting (spec §3). The browser sends the report to the broker
  // itself; the charger only builds it and keeps the reporter identity.
  //
  //   GET    /debug/crash/report    the report, exactly as the broker takes it
  //   GET    /debug/crash/identity  reporter id (if set), broker URL; ?key=1 adds the delete key
  //   POST   /debug/crash/identity  store the identity the browser generated
  //   DELETE /debug/crash/identity  forget it, once the reports are erased
  //
  // requestPreProcess carries the auth and the CSRF check: the delete key is
  // what erases this charger's reports, so it is guarded like a config write.
  server.on("/debug/crash/report", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
      return;
    }
    const uint8_t *image;
    size_t imageLen;
    if(!diagnostics_coredump_image(&image, &imageLen) || 0 == imageLen) {
      response->setCode(404);
      response->print(F("{\"msg\":\"no crash dump stored\"}"));
      request->send(response);
      return;
    }
    char rid[33], key[65], keyHash[65];
    if(!crash_identity_load(rid, key)) {
      response->setCode(409);
      response->print(F("{\"msg\":\"no reporter identity\"}"));
      request->send(response);
      return;
    }
    crash_delete_key_hash(key, keyHash);
    // Sent as-is: the body the browser POSTs to the broker. Where to POST it
    // comes from /debug/crash/identity, which the browser reads first.
    JsonDocument doc;
    if(!crash_payload_build(doc, rid, keyHash)) {
      response->setCode(500);
      response->print(F("{\"msg\":\"report too large\"}"));
      request->send(response);
      return;
    }
    response->setCode(200);
    serializeJson(doc, *response);
    request->send(response);
  });

  server.on("/debug/crash/identity", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_JSON)) {
      return;
    }
    // Every method, GUI only (crash_report_id.h): with no password set this
    // is the only thing between a cross-site form and the identity.
    MongooseString xrw = request->headers("X-Requested-With");
    if(!crash_gui_request(xrw.toString().c_str())) {
      response->setCode(403);
      response->print(F("{\"msg\":\"csrf\"}"));
      request->send(response);
      return;
    }
    if(HTTP_POST == request->method()) {
      JsonDocument in;
      if(deserializeJson(in, request->body().toString())) {
        response->setCode(400);
        response->print(F("{\"msg\":\"bad json\"}"));
        request->send(response);
        return;
      }
      switch(crash_identity_store(in["reporter_id"] | "", in["delete_key"] | "")) {
        case CrashIdentity_Write:
        case CrashIdentity_Same:
          response->setCode(200);
          response->print(F("{\"msg\":\"stored\"}"));
          break;
        case CrashIdentity_Conflict:
          // The GUI re-reads the identity and carries on with the stored one.
          response->setCode(409);
          response->print(F("{\"msg\":\"a different identity is already set\"}"));
          break;
        case CrashIdentity_Invalid:
          response->setCode(400);
          response->print(F("{\"msg\":\"invalid reporter id or delete key\"}"));
          break;
        default:
          response->setCode(500);
          response->print(F("{\"msg\":\"error\"}"));
          break;
      }
      request->send(response);
      return;
    }
    if(HTTP_DELETE == request->method()) {
      bool ok = crash_identity_forget();
      response->setCode(ok ? 200 : 500);
      response->print(ok ? F("{\"msg\":\"forgotten\"}") : F("{\"msg\":\"error\"}"));
      request->send(response);
      return;
    }
    // The delete key only on request (?key=1), which the GUI makes from its
    // Delete action alone, so the key is not on the wire every time the page
    // opens.
    char want[4];
    bool withKey = request->getParam("key", want, sizeof(want)) >= 0;
    JsonDocument doc;
    char rid[33], key[65];
    if(crash_identity_load(rid, key)) {
      doc["reporter_id"] = rid;
      if(withKey) {
        doc["delete_key"] = key;
      }
    } else {
      doc["reporter_id"] = nullptr;
    }
    doc["broker"] = CRASH_BROKER_URL;
    response->setCode(200);
    serializeJson(doc, *response);
    request->send(response);
  });
#endif // ENABLE_CRASH_UPLOAD

  server.on("/debug/console", [](MongooseHttpWebSocketConnection *connection, int flags, uint8_t *data, size_t len) {
    // Intentionally no-op: this endpoint is server-push only via SerialDebug.onWrite.
  })->onConnect([](MongooseHttpWebSocketConnection *connection) {
    wsAuthorise(connection);
  });

  SerialDebug.onWrite([](const uint8_t *buffer, size_t size)
  {
    // Not re-entrant: if the WebSocket send cannot grow its buffer, Mongoose
    // logs the failure to this same debug port, which lands back here and
    // tries to send again -- recursing until loopTask's stack overflows (seen
    // during a low-heap online update with the console open). Output written
    // while a send is in progress still goes to the serial port; it is just
    // not forwarded to the console.
    // Atomic exchange: debug output can also be written from other tasks (SD
    // card, TSDB logger), so test-and-set must be one step for only one
    // caller to own the send.
    static std::atomic<bool> sending{false};
    if(sending.exchange(true)) {
      return;
    }
    web_server_send_all("/debug/console", buffer, size);
    sending.store(false);
  });

  server.on("/evse", [](MongooseHttpServerRequest *request) {
    MongooseHttpServerResponseStream *response;
    if(false == requestPreProcess(request, response, CONTENT_TYPE_TEXT)) {
      return;
    }

    response->setCode(200);
    response->setContentType(CONTENT_TYPE_TEXT);
    response->addHeader("Access-Control-Allow-Origin", "*");
    SerialEvse.printBuffer(*response);
    request->send(response);
  });

  server.on("/evse/console", [](MongooseHttpWebSocketConnection *connection, int flags, uint8_t *data, size_t len) {
    // Intentionally no-op: this endpoint is server-push only via SerialEvse callbacks.
  })->onConnect([](MongooseHttpWebSocketConnection *connection) {
    wsAuthorise(connection);
  });

  SerialEvse.onWrite([](const uint8_t *buffer, size_t size) {
    web_server_send_ascii_utf8("/evse/console", buffer, size);
  });
  SerialEvse.onRead([](const uint8_t *buffer, size_t size) {
    web_server_send_ascii_utf8("/evse/console", buffer, size);
  });

  // onWsConnect() applies the auth gate; see wsAuthorise().
  server.on("/ws", onWsFrame)->onConnect(onWsConnect);

  // Setup load sharing endpoints
  web_server_load_sharing_setup(server);
}

/**
 * Start the HTTP and/or HTTPS listeners, publish the primary one's protocol and
 * port, and register routes. A TLS listener that fails to bind falls back to
 * HTTP; total failure keeps the listener state inactive.
 */
void web_server_setup()
{
  http_server_started = false;
  https_server_started = false;
  web_server_listener = {false, false, 0};
  web_server_plain_port = 0;

  const char *cert = NULL;
  const char *key = NULL;
  if(config_https_enabled() && www_certificate_id != "")
  {
    // This one sits on the boot path: a corrupted stored www_certificate_id
    // parsed with a throwing conversion would abort inside web_server_setup()
    // and boot-loop the unit with no way back in over the network. Fall through
    // to plain HTTP instead, which at least leaves the device reachable to
    // correct the config.
    uint64_t cert_id = 0;
    bool id_valid = certificate_id_from_string(www_certificate_id.c_str(), cert_id);
    if(!id_valid) {
      DEBUG.printf("Ignoring malformed www_certificate_id '%s', serving HTTPS disabled\n", www_certificate_id.c_str());
    }

    cert = id_valid ? certs.getCertificate(cert_id) : NULL;
    key = id_valid ? certs.getKey(cert_id) : NULL;
  }

  // Only a listener that actually bound counts: a blocked or failed TLS port
  // must not suppress the HTTP fallback, or be advertised to peers and mDNS.
  const bool use_ssl = web_server_start_https(cert, key,
    [](const char *certificate, const char *private_key)
    {
      DEBUG.printf("Starting HTTPS server, https://0.0.0.0:%d\n", www_https_port);
      if(!https_server.begin(www_https_port, certificate, private_key)) {
        return false;
      }
      registerWebServerRoutes(https_server, true);
      https_server.onNotFound(handleNotFound);
      https_server_started = true;
      return true;
    });

  // Keep HTTP reachable whenever HTTPS is unavailable, so we never strand the UI.
  const bool should_start_http = config_http_enabled() || false == use_ssl;
  const bool should_bind_http_port = false == use_ssl || www_http_port != www_https_port;
  if(should_start_http && should_bind_http_port) {
      DEBUG.printf("Starting HTTP server, http://0.0.0.0:%d\n", www_http_port);
      if(http_server.begin(www_http_port)) {
        registerWebServerRoutes(http_server, false);
        http_server.onNotFound(handleNotFound);
        http_server_started = true;
        web_server_plain_port = (uint16_t)www_http_port;
      } else {
        DEBUG.printf("HTTP server failed on port %u\n", (unsigned)www_http_port);
      }
  } else if(use_ssl && should_bind_http_port) {
      // HTTPS only. Leaving port 80 closed means anyone who types the bare
      // hostname gets a connection refused with nothing to explain it, so keep
      // a listener there that does nothing but point at the TLS one.
      //
      // "/#" rather than "/": Mongoose 7 matches with mg_match(), so a pattern
      // without a wildcard is an exact comparison and "/" would only ever catch
      // the root document.
      DEBUG.printf("Starting HTTPS redirect, http://0.0.0.0:%d\n", www_http_port);
      web_server_start_redirect(www_http_port,
        /** Bind the optional HTTP-to-HTTPS redirect and return the actual result. */
        [](uint16_t port) { return redirect_server.begin(port); },
        /** Install the redirect handler after its listener starts. */
        []() {
          redirect_server.on("/#", handleHttpsRedirect);
          redirect_server.onNotFound(handleHttpsRedirect);
        },
        /** Identify a failed redirect bind without changing the primary HTTPS listener. */
        [](uint16_t port) { DEBUG.printf("HTTP->HTTPS redirect failed on port %u\n", port); });
  }

  // The primary listener is HTTPS when it came up, otherwise HTTP.
  if(use_ssl) {
    web_server_listener = {true, true, (uint16_t)www_https_port};
  } else if(http_server_started) {
    web_server_listener = {true, false, (uint16_t)www_http_port};
  }

  if(web_server_listener.started) {
    net.publishWebServer(web_server_listener.port, web_server_listener.https);
  }

  DEBUG.println(web_server_listener.started ? "Server started" : "Server failed to start");
}

/** Return whether startup established a primary web listener. */
bool web_server_is_running()
{
  return web_server_listener.started;
}

/** Return whether the successfully started primary listener uses TLS. */
bool web_server_is_https()
{
  return web_server_listener.started && web_server_listener.https;
}

/** Return the selected primary listener port, or zero when startup failed. */
uint16_t web_server_port()
{
  return web_server_listener.port;
}

/** Return the port serving the API over plain HTTP, or zero if none does (a redirect does not count). */
uint16_t web_server_http_port()
{
  return web_server_plain_port;
}

void
web_server_loop() {
  Profile_Start(web_server_loop);

  ws_field_filter_heartbeat();

  // Do we need to restart the WiFi?
  if(wifiRestartTime > 0 && millis() > wifiRestartTime) {
    wifiRestartTime = 0;
    net.wifiRestart();
  }

  // Do we need to turn off the access point?
  if(apOffTime > 0 && millis() > apOffTime) {
    apOffTime = 0;
    net.wifiTurnOffAp();
  }

  Profile_End(web_server_loop, 5);
}

void web_server_event(JsonDocument &event)
{
  String json;
  // Reserve up front: the default String growth pattern reallocates on almost
  // every append, and exact-fit reallocs at this frequency are what shreds the
  // heap into unusable fragments.
  json.reserve(measureJson(event) + 1);
  serializeJson(event, json);

  // Drop any client that has stopped draining before adding to its backlog.
  diagnostics_ws_reap();

  // One walk covers both listeners (shared manager), see web_server_send_all().
  // A client that asked for some fields (ws_field_filter.h) gets only those,
  // and nothing if the event has none of them.
  uint32_t now = millis();
  ws_for_each_client([&](MongooseHttpWebSocketConnection *to, WsFieldFilter *filter) {
    if(nullptr == filter) {
      to->send(json);
      return;
    }
    JsonDocument part;
    if(ws_field_filter_apply(filter->fields, event, part)) {
      String partJson;
      partJson.reserve(measureJson(part) + 1);
      serializeJson(part, partJson);
      to->send(partJson);
      filter->lastSent = now;
    }
  });
}
