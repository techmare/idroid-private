// SPDX-License-Identifier: GPL-3.0-or-later

// Mach exception actions: the handler, behavior and flavor stored for each
// exception type by task_set_exception_ports / thread_set_exception_ports, and
// what task_get_exception_ports / thread_get_exception_ports give back.
//
// XNU keeps one action per exception type (EXC_TYPES_COUNT slots, slot 0 unused).
// Its get folds the requested types that share a port, behavior and flavor into
// one entry: masks gets a bit per type folded there, and *count becomes the
// number of entries, at most the caller's room. A null port is an entry too.
// These are the rules of XNU's thread_get_exception_ports_internal,
// task_get_exception_ports_internal and the swap variants
// (osfmk/kern/ipc_tt.c), written afresh.
#pragma once

#include <cstdint>

namespace idroid::exc {

// KERN_* results used here.
inline constexpr int kSuccess = 0;
inline constexpr int kInvalidArgument = 4;

inline constexpr int kTypes = 14;          // EXC_TYPES_COUNT: a slot per exception type
inline constexpr uint32_t kValid = 0x3FFE;  // EXC_MASK_VALID: types 1..13

struct Action {
  uint32_t port = 0;  // port id in the IPC tables (0: MACH_PORT_NULL)
  int32_t behavior = 0;
  int32_t flavor = 0;
};

// The actions of one task or thread.
struct Actions {
  Action a[kTypes]{};

  // Stores one action for every type in mask; the caller has taken the port's
  // right once per type and releases the ones this replaced. old[0..*nold) gets
  // the replaced port ids.
  int set(uint32_t mask, uint32_t port, int32_t behavior, int32_t flavor,
          uint32_t* old, uint32_t* nold);

  // XNU's get: entries for the requested types, folded as described above.
  // *count is the caller's room in and the entries returned out.
  int get(uint32_t mask, uint32_t* masks, uint32_t* ports, int32_t* behaviors,
          int32_t* flavors, uint32_t* count) const;

  // XNU's swap: the entries mask had, then the new action stored.
  int swap(uint32_t mask, uint32_t port, int32_t behavior, int32_t flavor,
           uint32_t* masks, uint32_t* ports, int32_t* behaviors, int32_t* flavors,
           uint32_t* count);
};

}  // namespace idroid::exc
