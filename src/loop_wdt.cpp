#include <Arduino.h>
#include <MongooseCore.h>

#include "loop_wdt.h"

static unsigned int holds = 0;

void loop_wdt_hold()
{
  if(0 == holds++) {
    disableLoopWDT();
  }
}

void loop_wdt_release()
{
  if(holds > 0 && 0 == --holds) {
    enableLoopWDT();
    feedLoopWDT();
  }
}

static bool tls_client_handshake_active()
{
  // is_tls_hs is set by mg_tls_init() once TCP is up, so time spent resolving
  // or connecting to an unreachable server stays covered by the watchdog. The
  // certificate arrives in a later poll than the one that sets the flag.
  for(struct mg_connection *c = Mongoose.getMgr()->conns; c != nullptr; c = c->next) {
    if(c->is_client && c->is_tls_hs && !c->is_closing) {
      return true;
    }
  }
  return false;
}

void loop_wdt_mongoose_poll()
{
  bool hold = tls_client_handshake_active();
  if(hold) {
    loop_wdt_hold();
  }
  Mongoose.poll(0);
  if(hold) {
    loop_wdt_release();
  }
}
