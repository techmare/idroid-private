// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the guest address space's fixed mappings (kernel/vm.cpp), built for Android
// and run on the device: scripts/test-host.sh
//
// mach_vm_map realigns a fixed address as XNU's vm_sanitize does (REALIGN_START): the
// mapping begins at the page the address is in, and its length covers every page the range
// touches. The rounded range, not the address as given, is what the map checks and holds.
#include <sys/mman.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/memobj.h"
#include "../../kernel/shm.h"
#include "../../kernel/vm.h"

namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char*, ...) {}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  abort();
}
}  // namespace idroid

namespace idroid::memobj {
void reset_local() {}
void on_unmap(uint64_t, uint64_t) {}
void on_protect(uint64_t, uint64_t, int) {}
bool prepare_write(uint64_t, uint64_t) { return false; }
}  // namespace idroid::memobj

namespace idroid::shm {
bool wait(std::atomic<uint32_t>*, uint32_t, int64_t) { return false; }
}  // namespace idroid::shm

using namespace idroid;

static int g_failures;

static void expect(const char* what, uint64_t got, uint64_t want) {
  printf("%s: %#llx (want %#llx)\n", what, (unsigned long long)got, (unsigned long long)want);
  g_failures += got != want;
}

int main() {
  vm::reserve_all();
  const uint64_t p = vm::kPage;
  const uint64_t base = vm::kAllocHint;  // free at the start

  // An address inside a page: the mapping starts at that page and covers all of it.
  uint64_t at = base + 0x1234;
  int kr = vm::map_anon(&at, p - 0x1234, 0, 0 /*VM_FLAGS_FIXED*/, PROT_READ | PROT_WRITE);
  expect("fixed inside a page: kr", static_cast<uint64_t>(kr), 0);
  expect("  the address is rounded down", at, base);
  if (kr == 0) {
    memset(reinterpret_cast<void*>(at), 0xA5, p);  // all of the page is mapped
    printf("  all %llu bytes written\n", (unsigned long long)p);
  }

  // The rounded range is what the map holds: a request in the same page is refused...
  at = base + 0x10;
  kr = vm::map_anon(&at, 0x10, 0, 0, PROT_READ | PROT_WRITE);
  expect("  the same page again: kr", static_cast<uint64_t>(kr), 3 /*KERN_NO_SPACE*/);
  // ... and with OVERWRITE it is replaced, freshly zeroed.
  at = base + 0x10;
  kr = vm::map_anon(&at, 0x10, 0, 0x4000 /*VM_FLAGS_OVERWRITE*/, PROT_READ | PROT_WRITE);
  expect("  overwrite: kr", static_cast<uint64_t>(kr), 0);
  expect("  overwrite: the address is rounded down", at, base);
  if (kr == 0) {
    unsigned char* q = reinterpret_cast<unsigned char*>(at);
    expect("  the new mapping is zero", q[0] | q[0x10] | q[p - 1], 0);
  }

  // A range across two pages covers both of them.
  at = base + p - 1;
  kr = vm::map_anon(&at, 2, 0, 0x4000 /*VM_FLAGS_OVERWRITE*/, PROT_READ | PROT_WRITE);
  expect("fixed across two pages: kr", static_cast<uint64_t>(kr), 0);
  expect("  the address is rounded down", at, base);
  if (kr == 0) {
    memset(reinterpret_cast<void*>(at), 0x5A, 2 * p);  // both pages are mapped
    printf("  two pages written\n");
  }

  // The free page after them, aligned, is unchanged.
  at = base + 2 * p;
  kr = vm::map_anon(&at, p, 0, 0, PROT_READ | PROT_WRITE);
  expect("fixed aligned on a free page: kr", static_cast<uint64_t>(kr), 0);
  expect("  the address is unchanged", at, base + 2 * p);

  // The end of the address space is outside the guest range.
  at = vm::kGuestHi;
  kr = vm::map_anon(&at, p, 0, 0, PROT_READ | PROT_WRITE);
  expect("at the end of the guest range: kr", static_cast<uint64_t>(kr), 1 /*KERN_INVALID_ADDRESS*/);

  // An address and size that wrap are an invalid argument, not a range.
  at = UINT64_MAX - 8;
  kr = vm::map_anon(&at, 0x20, 0, 0, PROT_READ | PROT_WRITE);
  expect("a range that wraps: kr", static_cast<uint64_t>(kr), 4 /*KERN_INVALID_ARGUMENT*/);

  printf(g_failures ? "FAILED\n" : "done\n");
  return g_failures != 0;
}
