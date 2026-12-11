// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of Mach exception actions (kernel/exc.cpp): task/thread exception
// ports keep one action per exception type, and get folds the requested types
// that share a port, behavior and flavor into one entry, as XNU's
// task_get_exception_ports does (osfmk/kern/ipc_tt.c).
//   scripts/test-host.sh
#include <cstdio>
#include <cstring>

#include "../../kernel/exc.h"

using namespace idroid::exc;

static int failures;

static void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

int main() {
  // No handlers: every requested type folds into one entry with a null port, as
  // XNU's loop does (the entries compare equal: null port, behavior 0, flavor 0).
  {
    Actions act;
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    check(act.get(kValid, masks, ports, behaviors, flavors, &count) == kSuccess, "get: success");
    check(count == 1, "get: unset types fold into one entry");
    check(masks[0] == kValid && ports[0] == 0 && behaviors[0] == 0 && flavors[0] == 0,
          "get: the entry is the whole mask with a null port");
  }

  // A type with no slot requested: nothing to report.
  {
    Actions act;
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    check(act.get(0, masks, ports, behaviors, flavors, &count) == kSuccess && count == 0,
          "get: an empty mask gives no entries");
  }

  // What set stored comes back: port, behavior, flavor and its type bit.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    const uint32_t kPort = 0x103;
    check(act.set(1u << 1, kPort, 3, 6, old, &nold) == kSuccess && nold == 1 && old[0] == 0,
          "set: EXC_BAD_ACCESS from nothing");
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    check(act.get(1u << 1, masks, ports, behaviors, flavors, &count) == kSuccess, "get: success");
    check(count == 1 && masks[0] == (1u << 1) && ports[0] == kPort && behaviors[0] == 3 &&
              flavors[0] == 6,
          "get: set then get round-trips");
  }

  // Types that share an action fold into one masks entry; different ones do not,
  // and the entries come in exception-type order.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    act.set((1u << 1) | (1u << 2), 0x200, 1, 0, old, &nold);
    act.set(1u << 3, 0x300, 1, 0, old, &nold);
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    act.get(kValid, masks, ports, behaviors, flavors, &count);
    check(count == 3, "get: folded and separate entries");
    check(masks[0] == ((1u << 1) | (1u << 2)) && ports[0] == 0x200, "get: shared action folds");
    check(masks[1] == (1u << 3) && ports[1] == 0x300, "get: another action stays separate");
    check(masks[2] == (kValid & ~((1u << 1) | (1u << 2) | (1u << 3))) && ports[2] == 0,
          "get: the unset types fold together last");
  }

  // A behavior or flavor difference alone keeps entries apart.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    act.set((1u << 4) | (1u << 5), 0x400, 1, 0, old, &nold);
    act.set(1u << 5, 0x400, 2, 0, old, &nold);
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    act.get((1u << 4) | (1u << 5), masks, ports, behaviors, flavors, &count);
    check(count == 2 && masks[0] == (1u << 4) && behaviors[0] == 1 && masks[1] == (1u << 5) &&
              behaviors[1] == 2,
          "get: behavior is part of the identity");
  }

  // The caller's room limits the entries, as *CountCnt does in XNU.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    act.set(1u << 1, 0x201, 0, 0, old, &nold);
    act.set(1u << 2, 0x202, 0, 0, old, &nold);
    uint32_t masks[32] = {}, ports[32] = {}, count = 1;
    int32_t behaviors[32] = {}, flavors[32] = {};
    act.get(kValid, masks, ports, behaviors, flavors, &count);
    check(count == 1 && masks[0] == (1u << 1), "get: at most the caller's room");
  }

  // Bits outside EXC_MASK_VALID are refused by get and set, as XNU does.
  {
    Actions act;
    uint32_t masks[32], ports[32], count = 32, old[32], nold = 0;
    int32_t behaviors[32], flavors[32];
    check(act.get(1u << 0, masks, ports, behaviors, flavors, &count) == kInvalidArgument,
          "get: type 0 is invalid");
    check(act.get(0x8000, masks, ports, behaviors, flavors, &count) == kInvalidArgument,
          "get: type 15 is invalid");
    check(act.set(1u << 20, 1, 0, 0, old, &nold) == kInvalidArgument, "set: invalid type");
  }

  // set replaces only the masked types and reports the old ports.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    act.set((1u << 1) | (1u << 2), 0x210, 0, 0, old, &nold);
    act.set(1u << 1, 0x211, 0, 0, old, &nold);
    check(nold == 1 && old[0] == 0x210, "set: reports the replaced port");
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    act.get(kValid, masks, ports, behaviors, flavors, &count);
    check(ports[0] == 0x211 && masks[0] == (1u << 1), "set: the masked type changed");
    check(ports[1] == 0x210 && masks[1] == (1u << 2), "set: the other type kept its action");
  }

  // swap gives the old entries and stores the new action, as XNU's swap does.
  {
    Actions act;
    uint32_t old[32], nold = 0;
    act.set(1u << 1, 0x301, 1, 0, old, &nold);
    uint32_t masks[32] = {}, ports[32] = {}, count = 32;
    int32_t behaviors[32] = {}, flavors[32] = {};
    check(act.swap(1u << 1, 0x302, 2, 0, masks, ports, behaviors, flavors, &count) == kSuccess,
          "swap: success");
    check(count == 1 && masks[0] == (1u << 1) && ports[0] == 0x301 && behaviors[0] == 1,
          "swap: returns the old action");
    count = 32;
    act.get(1u << 1, masks, ports, behaviors, flavors, &count);
    check(count == 1 && ports[0] == 0x302 && behaviors[0] == 2, "swap: stores the new action");
  }

  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("all exception action tests passed\n");
  return 0;
}
