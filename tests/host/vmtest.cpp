// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the guest address space (kernel/vm.cpp): what mach_vm_protect and
// mach_vm_deallocate do to a range, against XNU's vm_map_protect and the empty range
// that mach_vm_deallocate treats as nothing. Built for Android by scripts/test-host.sh
// and run on the device like locktest, or natively on an arm64/x86_64 Linux machine.
//   scripts/test-host.sh
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/vm.h"

namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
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

using namespace idroid::vm;

static int g_failures = 0;

#define CHECK_EQ(got, want, what)                                              \
  do {                                                                        \
    if ((got) != (want)) {                                                     \
      printf("FAIL %s: %s is %lld, XNU says %lld\n", __FILE__, what,           \
             static_cast<long long>(got), static_cast<long long>(want));      \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

// The protection /proc/self/maps shows for the host mapping holding addr.
static int host_prot(uint64_t addr) {
  FILE* f = fopen("/proc/self/maps", "r");
  if (!f) return -1;
  char line[512];
  int prot = -1;
  while (fgets(line, sizeof line, f)) {
    unsigned long long lo = 0, hi = 0;
    char perms[8] = {};
    if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) != 3) continue;
    if (lo <= addr && addr < hi) {
      prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) |
             (perms[2] == 'x' ? PROT_EXEC : 0);
      break;
    }
  }
  fclose(f);
  return prot;
}

int main() {
  reserve_all();

  // Page 0 and page 2 mapped, page 1 free between them: a hole inside a range, with a
  // mapping after it.
  const uint64_t base = 0x200000000ull;
  uint64_t p = base;
  CHECK_EQ(map_anon(&p, kPage, 0, 0 /*fixed*/, PROT_READ | PROT_WRITE), 0, "map page 0");
  p = base + 2 * kPage;
  CHECK_EQ(map_anon(&p, kPage, 0, 0 /*fixed*/, PROT_READ | PROT_WRITE), 0, "map page 2");
  const uint64_t hole = base + kPage;
  CHECK_EQ(is_free(hole, kPage), true, "the page between is free");

  // A protect of a range with a hole in it is KERN_INVALID_ADDRESS (vm_map_protect),
  // and the hole is not protected: no mprotect ran on it.
  CHECK_EQ(protect(hole, kPage, PROT_READ), 1, "protect of a free page");
  CHECK_EQ(host_prot(hole), PROT_NONE, "protection of the hole after the refused protect");
  CHECK_EQ(protect(base, 3 * kPage, PROT_READ), 1, "protect across a hole");
  CHECK_EQ(host_prot(hole), PROT_NONE, "protection of the hole after the second refusal");
  // A tail after the last mapping in the range is not a hole: vm_map_protect walks the
  // entries and stops at the end of the range.
  CHECK_EQ(protect(base, 2 * kPage, PROT_READ), 0, "protect of the mapping and the tail");
  CHECK_EQ(host_prot(base), PROT_READ, "protection of page 0");
  CHECK_EQ(protect(base + 2 * kPage, kPage, PROT_READ), 0, "protect of page 2");
  CHECK_EQ(host_prot(base + 2 * kPage), PROT_READ, "protection of page 2");

  // An empty range protects nothing (mach_vm_protect returns before the map is looked
  // at), even from an address inside a mapped page.
  CHECK_EQ(protect(base + 1, 0, PROT_WRITE), 0, "protect of an empty range");
  CHECK_EQ(host_prot(base), PROT_READ, "protection of the page after an empty protect");

  // An empty range deallocates nothing either: the page is still the guest's.
  CHECK_EQ(deallocate(base + 2 * kPage + 1, 0), 0, "deallocate of an empty range");
  CHECK_EQ(is_free(base + 2 * kPage, kPage), false, "the page after an empty deallocate");
  CHECK_EQ(deallocate(base + 2 * kPage, kPage), 0, "deallocate of page 2");
  CHECK_EQ(is_free(base + 2 * kPage, kPage), true, "the page after its deallocate");

  printf("%s\n", g_failures ? "failed" : "done");
  return g_failures ? 1 : 0;
}
