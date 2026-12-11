// SPDX-License-Identifier: GPL-3.0-or-later

// Host big.LITTLE CPU topology detection and Darwin QoS -> Linux nice/affinity mapping.
// Initialized once in main() before launchd forks so all guest processes inherit the
// parsed cluster masks without re-reading sysfs.
#pragma once

#include <dirent.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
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
  bool can_restore_nice = false;  // true only if RLIMIT_NICE allows raising back to nice 0
  int min_nice = 0;               // lowest (highest-priority) nice allowed by RLIMIT_NICE
  cpu_set_t all_mask;
  cpu_set_t p_mask;
  cpu_set_t e_mask;
};

inline Info g_info;
inline bool g_initialized = false;
inline std::atomic<bool> g_proc_bg{false};  // set by setpriority(PRIO_DARWIN_PROCESS, 0, PRIO_DARWIN_BG)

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
  g_info.can_restore_nice = false;
  g_info.min_nice = 0;
  // Only adjust nice values when RLIMIT_NICE permits restoring at least nice 0 (Linux
  // RLIMIT_NICE encodes ceiling = 20 - min_nice, so >= 20 permits restoring nice 0;
  // Android sets RLIMIT_NICE=40, whereas unprivileged desktop Linux defaults to 0).
  struct rlimit rl {};
  if (getrlimit(RLIMIT_NICE, &rl) == 0 && rl.rlim_cur >= 20) {
    g_info.can_restore_nice = true;
    int m = 20 - static_cast<int>(rl.rlim_cur > 40 ? 40 : rl.rlim_cur);
    g_info.min_nice = m < -8 ? -8 : m;
  }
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
  // Require a complete, disjoint partition of all reported CPUs so incomplete cpufreq
  // reads never drop a cluster's CPUs from hw.perflevel*.logicalcpu.
  if (!overlap && pc > 0 && ec > 0 && pc + ec == ncpu) {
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

// Maps a Darwin thread QoS index (THREAD_QOS_MAINTENANCE=1, BACKGROUND=2, UTILITY=3,
// DEFAULT=4, USER_INITIATED=5, USER_INTERACTIVE=6) to a scheduling tier (-1..3).
inline int8_t tier_for_qos(uint32_t qos) {
  if (qos >= 6) return 3;   // THREAD_QOS_USER_INTERACTIVE
  if (qos == 5) return 2;   // THREAD_QOS_USER_INITIATED
  if (qos == 4) return 1;   // THREAD_QOS_DEFAULT / LEGACY
  if (qos == 3) return 0;   // THREAD_QOS_UTILITY
  return -1;                // THREAD_QOS_BACKGROUND (2) / MAINTENANCE (1)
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

inline bool baseline_mask(cpu_set_t* out) {
  static thread_local bool captured = false;
  static thread_local cpu_set_t base{};
  if (!captured) {
    if (sched_getaffinity(0, sizeof base, &base) != 0) return false;
    captured = true;
  }
  *out = base;
  return true;
}

// Applies a tier to the calling host thread: nice (when RLIMIT_NICE allows restoring
// nice 0) and affinity intersected with the thread's baseline inherited mask (captured
// once before its first QoS update, so transitioning background -> interactive restores
// P-cores while never widening past the inherited cpuset). On a homogeneous host nothing
// changes. Process-wide PRIO_DARWIN_BG clamps the effective tier to background (-1).
inline void apply_tier(int8_t tier) {
  const Info& t = info();
  if (!t.heterogeneous) return;
  if (g_proc_bg.load(std::memory_order_relaxed)) tier = -1;

  if (t.can_restore_nice) {
    int nv = nice_for_tier(tier);
    if (nv < t.min_nice) nv = t.min_nice;
    setpriority(PRIO_PROCESS, 0, nv);
  }

  cpu_set_t base;
  if (!baseline_mask(&base)) return;
  const cpu_set_t* want = &t.all_mask;
  if (tier <= -1 && t.e_cpus >= 2)
    want = &t.e_mask;  // background/maintenance on efficiency cores
  else if (tier >= 3 && t.p_cpus >= 4)
    want = &t.p_mask;  // interactive work off LITTLE cores when enough P-cores exist
  cpu_set_t eff;
  CPU_AND(&eff, want, &base);
  if (CPU_COUNT(&eff) == 0) eff = base;
  sched_setaffinity(0, sizeof eff, &eff);
}

// Updates process-wide backgrounding (PRIO_DARWIN_PROCESS): records the policy so future
// worker assignments also honor it, and updates existing host threads of this process.
inline void set_process_background(bool bg) {
  g_proc_bg.store(bg, std::memory_order_relaxed);
  const Info& t = info();
  if (!t.heterogeneous) return;
  const int8_t tier = bg ? -1 : 1;
  DIR* d = opendir("/proc/self/task");
  if (!d) {
    apply_tier(tier);
    return;
  }
  const int self_tid = static_cast<int>(gettid());
  cpu_set_t proc_base;
  const bool have_base = baseline_mask(&proc_base);
  while (dirent* e = readdir(d)) {
    if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
    int tid = static_cast<int>(strtol(e->d_name, nullptr, 10));
    if (tid == self_tid) {
      apply_tier(tier);
      continue;
    }
    if (t.can_restore_nice) {
      int nv = nice_for_tier(tier);
      if (nv < t.min_nice) nv = t.min_nice;
      setpriority(PRIO_PROCESS, static_cast<id_t>(tid), nv);
    }
    if (have_base) {
      const cpu_set_t* want = (bg && t.e_cpus >= 2) ? &t.e_mask : &t.all_mask;
      cpu_set_t eff;
      CPU_AND(&eff, want, &proc_base);
      if (CPU_COUNT(&eff) == 0) eff = proc_base;
      sched_setaffinity(tid, sizeof eff, &eff);
    }
  }
  closedir(d);
}

inline void apply_qos(uint32_t qos, int8_t* last_tier = nullptr) {
  int8_t tier = g_proc_bg.load(std::memory_order_relaxed) ? -1 : tier_for_qos(qos);
  if (last_tier) {
    if (*last_tier == tier) return;
    *last_tier = tier;
  }
  apply_tier(tier);
}

inline uint32_t qos_from_pthread_priority(uint64_t pp) {
  uint32_t bits = static_cast<uint32_t>((pp >> 8) & 0x3fff);
  return bits ? static_cast<uint32_t>(__builtin_ctz(bits)) + 1 : 0;
}

}  // namespace idroid::cpu_topo
