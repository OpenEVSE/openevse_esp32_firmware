#ifndef _OPENEVSE_MQTT_TLS_CLIENT_H
#define _OPENEVSE_MQTT_TLS_CLIENT_H

#include <Arduino.h>
#include <MongooseMqttClient.h>

// MongooseMqttClient::connect() records the "host:port" it is given as the TLS
// server name, and keeps only the pointer. The name is not read until TCP is
// up, by when the caller's string may be gone; and with the port included it
// matches no certificate. Own the bare host name here and substitute it just
// before the handshake is set up (#1417).
class MqttTlsClient : public MongooseMqttClient
{
  private:
    String _tlsHost;

  protected:
    void onConnect(mg_connection *nc) override
    {
      if(nc->is_tls) {
        setSecure(_tlsHost.c_str());
      }
      MongooseSocket::onConnect(nc);
    }

  public:
    using MongooseMqttClient::onConnect;

    // Host name to send as SNI and check the certificate against. No port.
    void setTlsHost(const String &host)
    {
      _tlsHost = host;
    }
};

#endif // _OPENEVSE_MQTT_TLS_CLIENT_H
