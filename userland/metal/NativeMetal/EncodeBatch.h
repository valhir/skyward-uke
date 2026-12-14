// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

class EncodeBatch {
 struct Chunk {std::unique_ptr<uint8_t[]> bytes;size_t capacity=0,used=0;};
 struct Header {void (*run)(void *closure);size_t size;};
 static constexpr size_t kAlign=16,kChunk=16384;
 static constexpr size_t rounded(size_t n) {return (n+kAlign-1)&~(kAlign-1);}
 std::vector<Chunk> chunks;
 size_t at=0;
public:
 uint64_t serial=0,enqueuedUs=0;
 size_t count=0;
private:
 template<bool HasBytes, class F> void append(F &&work,const void *bytes,size_t length) {
  using Closure=std::decay_t<F>;
  static_assert(alignof(Closure)<=kAlign,"an encoder call's closure is aligned beyond its batch's slots");
  const size_t need=rounded(sizeof(Header))+rounded(sizeof(Closure))+rounded(length);
  while(at<chunks.size() && chunks[at].used+need>chunks[at].capacity)at++;
  if(at==chunks.size()) {
   static_assert(kAlign<=__STDCPP_DEFAULT_NEW_ALIGNMENT__,"operator new aligns a chunk for its slots");
   Chunk chunk;chunk.capacity=std::max(kChunk,need);chunk.bytes.reset(new uint8_t[chunk.capacity]);
   chunks.push_back(std::move(chunk));
  }
  Chunk &chunk=chunks[at];
  uint8_t *slot=chunk.bytes.get()+chunk.used;chunk.used+=need;count++;
  new(slot) Header{[](void *closure){
   Closure &call=*static_cast<Closure *>(closure);
   if constexpr(HasBytes)call(static_cast<const uint8_t *>(closure)+rounded(sizeof(Closure)));
   else call();
   call.~Closure();
  },need};
  auto *storage=slot+rounded(sizeof(Header));
  new(storage) Closure(std::forward<F>(work));
  if constexpr(HasBytes)memcpy(storage+rounded(sizeof(Closure)),bytes,length);
 }
public:
 template<class F> void add(F &&work) {append<false>(std::forward<F>(work),nullptr,0);}
 // Only bounded Metal inline arguments use this path. Copy the caller's
 // bytes into the same reusable chunk as the closure before returning.
 template<class F> void addBytes(F &&work,const void *bytes,size_t length) {
  append<true>(std::forward<F>(work),bytes,length);
 }
 // Each call in the order added, each destroyed once it ran; the batch is empty after.
 void run() {
  for(Chunk &chunk:chunks) {
   for(size_t offset=0;offset<chunk.used;) {
    const Header &header=*reinterpret_cast<const Header *>(chunk.bytes.get()+offset);
    header.run(chunk.bytes.get()+offset+rounded(sizeof(Header)));
    offset+=header.size;
   }
   chunk.used=0;
  }
  at=0;count=0;
 }
};
