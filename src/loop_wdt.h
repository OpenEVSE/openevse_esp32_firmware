#ifndef _OPENEVSE_LOOP_WDT_H
#define _OPENEVSE_LOOP_WDT_H

// Takes loopTask off the task watchdog for work that is known to block it for
// longer than the 5 s timeout.
//
// Mongoose 7's built-in TLS verifies the peer's certificate chain in software,
// inside Mongoose.poll(). One P-384 signature (GitHub, Let's Encrypt's ECDSA
// intermediates) takes ~19 s on an ESP32, so an unguarded handshake resets the
// unit -- and a client that reconnects after boot, like MQTT, turns that into
// a boot loop (#1359, #1417).

// Holds nest: the watchdog comes back when the last one is released. Only call
// these from loopTask.
void loop_wdt_hold();
void loop_wdt_release();

// Mongoose.poll(0), holding the watchdog off only while an outgoing TLS
// connection (MQTT, OCPP, emoncms...) is in its handshake.
void loop_wdt_mongoose_poll();

#endif // _OPENEVSE_LOOP_WDT_H
