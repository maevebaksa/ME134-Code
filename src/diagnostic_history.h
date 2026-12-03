#pragma once
#include <stdint.h>
#include <string.h>

namespace DiagnosticHistory {
constexpr uint32_t MAGIC=0x464C4431;
constexpr unsigned CAPACITY=32;
struct Entry { uint32_t sequence,boot,at; char text[96]; };
struct Store { uint32_t magic,next,count; Entry entries[CAPACITY]; };
inline void initialize(Store &store) {
  bool valid=store.magic==MAGIC && store.count<=CAPACITY && store.next>store.count;
  if (valid) for (uint32_t seq=store.next-store.count;seq<store.next;seq++) {
    const auto &entry=store.entries[(seq-1)%CAPACITY];
    if (entry.sequence!=seq || entry.text[95]!=0) { valid=false; break; }
  }
  if (!valid) { memset(&store,0,sizeof store); store.magic=MAGIC; store.next=1; }
}
inline void append(Store &store,Entry entry) {
  if (store.next==UINT32_MAX) { store.magic=0; initialize(store); }
  entry.sequence=store.next++; entry.text[95]=0;
  store.entries[(entry.sequence-1)%CAPACITY]=entry;
  if (store.count<CAPACITY) store.count++;
}
struct Page { uint32_t oldest,newest,next; unsigned count; bool lost; };
inline Page read(const Store &store,uint32_t after,Entry *out,unsigned limit) {
  Page page={store.next-store.count,store.next-1,store.next-1,0,false};
  page.lost=after && after<page.oldest-1;
  uint32_t first=after>=page.newest ? store.next : after+1;
  if (first<page.oldest) first=page.oldest;
  for (uint32_t seq=first;seq<store.next && page.count<limit;seq++) out[page.count++]=store.entries[(seq-1)%CAPACITY];
  if (page.count) page.next=out[page.count-1].sequence;
  return page;
}
}
