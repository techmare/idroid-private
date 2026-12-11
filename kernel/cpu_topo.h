// SPDX-License-Identifier: GPL-3.0-or-later

// Host big.LITTLE CPU topology detection and Darwin QoS -> Linux nice/affinity mapping.
// Initialized once in main() before launchd forks so all guest processes inherit the
// parsed cluster masks without re-reading sysfs.
#pragma once

#include <dirent.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace idroid::cpu_topo {

struct Info {
  int total = 1;
  int p_cpus = 1;
  int e_cpus = 0;
  bool heterogeneous = false;
  cpu_set_t all_mask;
  cpu_set_t p_mask;
  cpu_set_t e_mask;
};

inline Info g_info;
inline bool g_initialized = false;

inline void parse_cpu_list(const char* s, cpu_set_t* out, int* count) {
  const char* p = s;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') ++p;
    if (!*p) break;
    char* end = nullptr;
    long a = strtol(p, &end, 10);
    if (end == p) break;
    p = end;
    long b = a;
    if (*p == '-') {
      b = strtol(p + 1, &end, 10);
      if (end > p + 1) p = end;
    }
    for (long c = a; c <= b && c >= 0 && c < CPU_SETSIZE; ++c) {
      if (!CPU_ISSET(static_cast<int>(c), out)) {
        CPU_SET(static_cast<int>(c), out);
        ++(*count);
      }
    }
  }
}

inline void init() {
  if (g_initialized) return;
  g_initialized = true;

  int ncpu = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
  if (ncpu < 1) ncpu = 1;
  if (ncpu > CPU_SETSIZE) ncpu = CPU_SETSIZE;

  g_info.total = ncpu;
  g_info.p_cpus = ncpu;
  g_info.e_cpus = 0;
  g_info.heterogeneous = false;
  CPU_ZERO(&g_info.all_mask);
  CPU_ZERO(&g_info.p_mask);
  CPU_ZERO(&g_info.e_mask);
  for (int i = 0; i < ncpu; ++i) CPU_SET(i, &g_info.all_mask);

  // Read cpufreq policy max frequencies to distinguish efficiency vs performance clusters.
  struct Policy {
    long max_khz;
    cpu_set_t mask;
    int count;
  };
  Policy policies[16]{};
  int npol = 0;
  long min_khz = 0, max_khz = 0;

  DIR* dir = opendir("/sys/devices/system/cpu/cpufreq");
  if (!dir) return;
  while (dirent* e = readdir(dir)) {
    if (strncmp(e->d_name, "policy", 6) != 0 || npol >= 16) continue;
    char path[256], buf[256];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/%s/cpuinfo_max_freq", e->d_name);
    FILE* f = fopen(path, "r");
    if (!f) continue;
    long khz = 0;
    if (fscanf(f, "%ld", &khz) != 1) khz = 0;
    fclose(f);
    if (khz <= 0) continue;

    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/%s/related_cpus", e->d_name);
    f = fopen(path, "r");
    if (!f) continue;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';

    Policy& pol = policies[npol];
    pol.max_khz = khz;
    CPU_ZERO(&pol.mask);
    pol.count = 0;
    parse_cpu_list(buf, &pol.mask, &pol.count);
    if (pol.count <= 0) continue;
    if (min_khz == 0 || khz < min_khz) min_khz = khz;
    if (khz > max_khz) max_khz = khz;
    ++npol;
  }
  closedir(dir);

  // Need at least two distinct frequency clusters (at least 10% apart).
  if (npol < 2 || max_khz <= min_khz + min_khz / 10) return;

  // A partial or overlapping read (a policy that vanished, related_cpus listing a CPU
  // twice) must not produce totals that disagree with the masks: count from the masks,
  // and abandon the split entirely if any CPU is claimed by two policies.
  cpu_set_t seen;
  CPU_ZERO(&seen);
  bool overlap = false;
  for (int i = 0; i < npol; ++i) {
    // Lowest-frequency cluster(s) are efficiency cores; all faster clusters are performance cores.
    bool is_e = (policies[i].max_khz <= min_khz + min_khz / 20);
    for (int c = 0; c < ncpu; ++c) {
      if (!CPU_ISSET(c, &policies[i].mask)) continue;
      if (CPU_ISSET(c, &seen)) overlap = true;
      CPU_SET(c, &seen);
      if (is_e)
        CPU_SET(c, &g_info.e_mask);
      else
        CPU_SET(c, &g_info.p_mask);
    }
  }
  const int pc = CPU_COUNT(&g_info.p_mask), ec = CPU_COUNT(&g_info.e_mask);
  if (!overlap && pc > 0 && ec > 0) {
    g_info.p_cpus = pc;
    g_info.e_cpus = ec;
    g_info.heterogeneous = true;
  } else {
    CPU_ZERO(&g_info.p_mask);
    CPU_ZERO(&g_info.e_mask);
  }
}

inline const Info& info() {
  if (!g_initialized) init();
  return g_info;
}

// Maps a QoS value to a scheduling tier (-1 background .. 3 user-interactive). Two
// encodings reach here: the small indexes our own callers pass (PRIO_DARWIN_BG handling,
// pthread priorities via qos_from_pthread_priority) and the QOS_CLASS_* values the
// workqueue upcall flags carry (0x05 maintenance, 0x09 background, 0x11 utility, 0x15
// default, 0x19 user-initiated, 0x21 user-interactive). The latter must not fall through
// the small-value ranges: 0x09 background read as >=6 would run at the top tier.
inline int8_t tier_for_qos(uint32_t qos) {
  switch (qos) {
    case 0x21: return 3;   // QOS_CLASS_USER_INTERACTIVE
    case 0x19: return 2;   // QOS_CLASS_USER_INITIATED
    case 0x15: return 1;   // QOS_CLASS_DEFAULT
    case 0x11: return 0;   // QOS_CLASS_UTILITY
    case 0x09:             // QOS_CLASS_BACKGROUND
    case 0x05: return -1;  // QOS_CLASS_MAINTENANCE
    default: break;
  }
  if (qos >= 6) return 3;   // USER_INTERACTIVE
  if (qos == 5) return 2;   // USER_INITIATED
  if (qos >= 3) return 1;   // LEGACY / DEFAULT
  if (qos == 2) return 0;   // UTILITY
  return -1;                // BACKGROUND / MAINTENANCE
}

inline int nice_for_tier(int8_t tier) {
  switch (tier) {
    case 3: return -8;
    case 2: return -4;
    case 1: return 0;
    case 0: return 6;
    default: return 15;
  }
}

// Applies a tier to one host thread (tid 0 = calling thread): nice, plus affinity on
// heterogeneous hosts only. The affinity is intersected with the thread's current mask,
// so a tier change narrows but never widens what the guest (or its spawn) inherited; a
// disjoint inheritance is left alone. On a homogeneous host nothing changes at all -
// QoS is a no-op there, so guests see the scheduling they would on a one-level part.
inline void apply_tier_to(int tid, int8_t tier) {
  const Info& t = info();
  if (!t.heterogeneous) return;
  setpriority(PRIO_PROCESS, tid, nice_for_tier(tier));

  const cpu_set_t* want = &t.all_mask;
  if (tier <= -1 && t.e_cpus >= 2)
    want = &t.e_mask;  // background/maintenance on efficiency cores
  else if (tier >= 3 && t.p_cpus >= 4)
    want = &t.p_mask;  // interactive work off LITTLE cores when enough P-cores exist
  cpu_set_t cur;
  if (sched_getaffinity(tid, sizeof cur, &cur) != 0) return;
  cpu_set_t eff;
  CPU_AND(&eff, want, &cur);
  if (CPU_COUNT(&eff) == 0) return;
  sched_setaffinity(tid, sizeof eff, &eff);
}

inline void apply_tier(int8_t tier) { apply_tier_to(0, tier); }

// The tier for every host thread of this process: PRIO_DARWIN_PROCESS backgrounds the
// process, all its threads, not only the caller's.
inline void apply_tier_all(int8_t tier) {
  const Info& t = info();
  if (!t.heterogeneous) return;
  DIR* d = opendir("/proc/self/task");
  if (!d) {
    apply_tier(tier);
    return;
  }
  while (dirent* e = readdir(d)) {
    if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
    apply_tier_to(static_cast<int>(strtol(e->d_name, nullptr, 10)), tier);
  }
  closedir(d);
}

inline void apply_qos(uint32_t qos, int8_t* last_tier = nullptr) {
  int8_t tier = tier_for_qos(qos);
  if (last_tier) {
    if (*last_tier == tier) return;
    *last_tier = tier;
  }
  apply_tier(tier);
}

inline void apply_qos_all(uint32_t qos) { apply_tier_all(tier_for_qos(qos)); }

inline uint32_t qos_from_pthread_priority(uint64_t pp) {
  uint32_t bits = static_cast<uint32_t>((pp >> 8) & 0x3fff);
  return bits ? static_cast<uint32_t>(__builtin_ctz(bits)) + 1 : 0;
}

}  // namespace idroid::cpu_topo
