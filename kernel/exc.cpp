// SPDX-License-Identifier: GPL-3.0-or-later

#include "exc.h"

namespace idroid::exc {

int Actions::set(uint32_t mask, uint32_t port, int32_t behavior, int32_t flavor,
                 uint32_t* old, uint32_t* nold) {
  if (mask & ~kValid) return kInvalidArgument;
  uint32_t n = 0;
  for (int i = 1; i < kTypes; ++i) {
    if (!(mask & (1u << i))) continue;
    old[n++] = a[i].port;
    a[i] = {port, behavior, flavor};
  }
  *nold = n;
  return kSuccess;
}

int Actions::get(uint32_t mask, uint32_t* masks, uint32_t* ports, int32_t* behaviors,
                 int32_t* flavors, uint32_t* count) const {
  if (mask & ~kValid) return kInvalidArgument;
  const uint32_t room = *count;
  uint32_t n = 0;
  for (int i = 1; i < kTypes; ++i) {
    if (!(mask & (1u << i))) continue;
    uint32_t j = 0;
    for (; j < n; ++j) {
      if (a[i].port == ports[j] && a[i].behavior == behaviors[j] && a[i].flavor == flavors[j]) {
        masks[j] |= 1u << i;
        break;
      }
    }
    if (j == n && n < room) {
      masks[n] = 1u << i;
      ports[n] = a[i].port;
      behaviors[n] = a[i].behavior;
      flavors[n] = a[i].flavor;
      ++n;
    }
  }
  *count = n;
  return kSuccess;
}

int Actions::swap(uint32_t mask, uint32_t port, int32_t behavior, int32_t flavor,
                  uint32_t* masks, uint32_t* ports, int32_t* behaviors, int32_t* flavors,
                  uint32_t* count) {
  if (mask & ~kValid) return kInvalidArgument;
  const uint32_t room = *count;
  uint32_t n = 0;
  for (int i = 1; i < kTypes && n < room; ++i) {
    if (!(mask & (1u << i))) continue;
    uint32_t j = 0;
    for (; j < n; ++j) {
      if (a[i].port == ports[j] && a[i].behavior == behaviors[j] && a[i].flavor == flavors[j]) {
        masks[j] |= 1u << i;
        break;
      }
    }
    if (j == n) {
      masks[n] = 1u << i;
      ports[n] = a[i].port;
      behaviors[n] = a[i].behavior;
      flavors[n] = a[i].flavor;
      ++n;
    }
    a[i] = {port, behavior, flavor};
  }
  *count = n;
  return kSuccess;
}

}  // namespace idroid::exc
