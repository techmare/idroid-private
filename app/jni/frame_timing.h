// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef IDROID_FRAME_TIMING_H
#define IDROID_FRAME_TIMING_H

#include <stdint.h>
#include <stdio.h>

enum { kTimingMaxMs = 200 };
struct TimingHistogram {
  uint32_t bins[kTimingMaxMs + 1];
  uint32_t count;
};

static inline void timing_record(struct TimingHistogram* h, int64_t ns) {
  if (ns < 0) return;
  int64_t ms = ns / 1000000;
  ++h->bins[ms < kTimingMaxMs ? ms : kTimingMaxMs];
  ++h->count;
}

static inline unsigned timing_percentile(const struct TimingHistogram* h, unsigned percent) {
  uint64_t rank = ((uint64_t)h->count * percent + 99) / 100;
  for (unsigned i = 0; i < kTimingMaxMs; ++i) {
    if (rank <= h->bins[i]) return i;
    rank -= h->bins[i];
  }
  return kTimingMaxMs;
}

static inline void timing_bucket(char* out, size_t cap, unsigned bucket) {
  if (bucket == kTimingMaxMs) snprintf(out, cap, ">=%u ms", bucket);
  else snprintf(out, cap, "[%u, %u) ms", bucket, bucket + 1);
}

static inline void timing_summary(char* out, size_t cap, const char* label, const struct TimingHistogram* h) {
  if (!h->count) {
    snprintf(out, cap, "%s: no samples\n", label);
    return;
  }
  char median[32], tail[32];
  timing_bucket(median, sizeof median, timing_percentile(h, 50));
  timing_bucket(tail, sizeof tail, timing_percentile(h, 95));
  snprintf(out, cap, "%s: n=%u, p50=%s, p95=%s\n", label, h->count, median, tail);
}

#endif
