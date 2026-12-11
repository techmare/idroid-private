// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.Locale;

/** Bounded timing capture. No clock reads or sample allocations on the inactive frame path. */
final class FrameTiming {
    static final int DURATION_SECONDS = 60;
    private static final long SECOND = 1_000_000_000L;
    private static volatile Capture current;

    private static final class Capture {
        final long start = System.nanoTime();
        volatile boolean recording = true;
        final Histogram cpu = new Histogram();
        final Histogram touch = new Histogram();
    }

    private FrameTiming() {}

    static synchronized void start() {
        DisplayLink.startTiming(DURATION_SECONDS);
        current = new Capture();
    }

    /** A timestamp used to discard samples that crossed a capture reset. */
    static long ticket() {
        Capture capture = current;
        if (capture == null || !capture.recording) return 0;
        long now = System.nanoTime();
        if (now - capture.start < DURATION_SECONDS * SECOND) return now;
        capture.recording = false;
        return 0;
    }

    static void onCpuFrame(long started) {
        if (started != 0) sample(started, started, false);
    }

    static void onTouch(long observed, long eventTime) {
        if (observed != 0) sample(observed, eventTime, true);
    }

    private static synchronized void sample(long observed, long started, boolean touch) {
        Capture capture = current;
        if (capture == null || observed - capture.start < 0) return;
        long now = touch ? observed : System.nanoTime();
        if (now - capture.start >= DURATION_SECONDS * SECOND || now - started < 0) return;
        (touch ? capture.touch : capture.cpu).record(now - started);
    }

    static synchronized String report() {
        Capture capture = current;
        if (capture == null) return null;
        long elapsed = Math.min(DURATION_SECONDS, (System.nanoTime() - capture.start) / SECOND);
        return "Capture elapsed: " + elapsed + " s of " + DURATION_SECONDS + " s\n"
                + capture.touch.describe("Android MOVE event age at panel input")
                + capture.cpu.describe("CPU panel frame handling (bitmap copy and draw attempt)")
                + DisplayLink.timingReport()
                + "\nStages are independent. These figures do not measure touch-to-photon latency.\n";
    }

    static final class Histogram {
        private static final int MAX_MS = 200;
        private final int[] bins = new int[MAX_MS + 1];
        private int count;

        void record(long nanos) {
            if (nanos < 0) return;
            int bucket = (int) Math.min(MAX_MS, nanos / 1_000_000L);
            ++bins[bucket];
            ++count;
        }

        String describe(String name) {
            if (count == 0) return name + ": no samples\n";
            return String.format(Locale.ROOT, "%s: n=%d, p50=%s, p95=%s\n",
                    name, count, percentile(50), percentile(95));
        }

        private String percentile(int percent) {
            long rank = ((long) count * percent + 99) / 100;
            for (int i = 0; i < MAX_MS; ++i) {
                rank -= bins[i];
                if (rank <= 0) return "[" + i + ", " + (i + 1) + ") ms";
            }
            return "≥" + MAX_MS + " ms";
        }
    }
}
