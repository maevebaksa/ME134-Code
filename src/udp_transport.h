#pragma once
#include <Arduino.h>
#include <IPAddress.h>
namespace UdpTransport {
using ReceiveFn=void (*)(const uint8_t *,size_t,IPAddress,uint16_t);
bool begin(uint16_t port,ReceiveFn receive);
void stop();
bool send(const uint8_t *data,size_t size,IPAddress ip,uint16_t port);
String status();
}
