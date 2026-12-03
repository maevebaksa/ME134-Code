#include "udp_transport.h"
#include "diagnostics.h"
#include <atomic>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <errno.h>

namespace {
struct Reply { uint32_t ip; uint16_t port,size; uint8_t data[1460]; };
QueueHandle_t outgoing=nullptr;
std::atomic<uint16_t> requestedPort{0};
std::atomic<uint32_t> received{0},sentCount{0},dropped{0};
UdpTransport::ReceiveFn receiveFn=nullptr;
void worker(void *) {
  int fd=-1; uint16_t bound=0; Reply reply;
  for (;;) {
    const uint16_t requested=requestedPort.load();
    if (requested!=bound) {
      if (fd>=0) { close(fd); fd=-1; }
      bound=0; xQueueReset(outgoing);
      if (requested) {
        fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        sockaddr_in local={}; local.sin_family=AF_INET; local.sin_port=htons(requested); local.sin_addr.s_addr=INADDR_ANY;
        if (fd>=0 && bind(fd,(sockaddr *)&local,sizeof local)==0 && fcntl(fd,F_SETFL,O_NONBLOCK)==0) bound=requested;
        else { DIAG_EVERY(5000,"UDP bind failed errno=%d",errno); if(fd>=0)close(fd); fd=-1; vTaskDelay(pdMS_TO_TICKS(250)); }
      }
    }
    if (fd>=0 && requestedPort.load()==bound) {
      // Socket receive drops excess datagrams in lwIP rather than blocking its
      // TCP/IP task on AsyncUDP's full event queue. No network call runs in the
      // motor/control loop, and queued replies are bounded.
      uint8_t data[65]; sockaddr_in peer={}; socklen_t length=sizeof peer;
      for (int budget=0;budget<8;budget++) {
        length=sizeof peer;
        int size=recvfrom(fd,data,sizeof data,MSG_DONTWAIT,(sockaddr *)&peer,&length);
        if(size<0)break;
        received++;
        if(receiveFn) receiveFn(data,size,IPAddress(peer.sin_addr.s_addr),ntohs(peer.sin_port));
      }
      for (int budget=0;budget<4 && xQueueReceive(outgoing,&reply,0)==pdTRUE;budget++) {
        sockaddr_in peer={}; peer.sin_family=AF_INET; peer.sin_port=htons(reply.port); peer.sin_addr.s_addr=reply.ip;
        int sent=sendto(fd,reply.data,reply.size,MSG_DONTWAIT,(sockaddr *)&peer,sizeof peer);
        if(sent!=reply.size) { dropped++; DIAG_EVERY(5000,"UDP send dropped errno=%d",errno); }
        else sentCount++;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}
}
bool UdpTransport::begin(uint16_t port,ReceiveFn receive) {
  if(!outgoing) {
    receiveFn=receive;
    outgoing=xQueueCreate(4,sizeof(Reply));
    if(!outgoing)return false;
    if(xTaskCreate(worker,"fish_udp",6144,nullptr,2,nullptr)!=pdPASS) {
      vQueueDelete(outgoing); outgoing=nullptr; return false;
    }
  }
  requestedPort=port; return true;
}
void UdpTransport::stop() { requestedPort=0; }
bool UdpTransport::send(const uint8_t *data,size_t size,IPAddress ip,uint16_t port) {
  if(!outgoing || !requestedPort.load() || size>sizeof(Reply::data))return false;
  Reply reply; reply.ip=uint32_t(ip); reply.port=port; reply.size=size; memcpy(reply.data,data,size);
  if(xQueueSend(outgoing,&reply,0)==pdTRUE)return true;
  dropped++; return false;
}
String UdpTransport::status() {
  return " udp_rx="+String(received.load())+" udp_tx="+String(sentCount.load())+" udp_drop="+String(dropped.load());
}
