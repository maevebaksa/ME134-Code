#include "../src/diagnostic_history.h"
#include <assert.h>
#include <stdio.h>
using namespace DiagnosticHistory;
int main() {
  Store store={}; initialize(store); Entry entries[6];
  auto empty=read(store,0,entries,6); assert(empty.count==0 && empty.next==0);
  for (unsigned i=0;i<40;i++) { Entry entry={}; entry.boot=i<20?1:2; entry.at=i; snprintf(entry.text,sizeof entry.text,"event %u",i); append(store,entry); }
  initialize(store); // A warm boot retains valid entries.
  assert(store.count==32 && store.next==41);
  auto first=read(store,1,entries,6); assert(first.oldest==9 && first.lost && first.count==6 && first.next==14);
  assert(entries[0].sequence==9 && entries[0].boot==1);
  uint32_t cursor=0; unsigned count=0;
  do { auto page=read(store,cursor,entries,6); cursor=page.next; count+=page.count; } while(cursor<40);
  assert(count==32);
  assert(read(store,40,entries,6).count==0);
  assert(read(store,UINT32_MAX,entries,6).next==40);
  store.entries[39%CAPACITY].sequence=0; initialize(store); assert(store.count==0);
  memset(&store,0xff,sizeof store); initialize(store); assert(store.next==1 && store.count==0);
  puts("Diagnostic history: paging, overwrite, retention, corrupt RTC recovery passed");
}
