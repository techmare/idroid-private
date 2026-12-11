// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.widget.Toast;
import android.content.pm.PackageManager;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;

final class MicLink {
    private static final String KEY = "guestMicrophone";
    static final int REQUEST = 396;
    private static final String PCM = "private/var/idroid-mic-pcm";
    private static final String DEMAND = "private/var/idroid-mic-demand";
    private final MainActivity panel;
    private volatile Thread worker;

    static boolean optedIn(Context c) {
        return c.getSharedPreferences("panel", 0).getBoolean(KEY, false);
    }

    static boolean enabled(Context c) {
        return optedIn(c) &&
                c.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    static void toggle(Activity a, boolean on) {
        if (on && a.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            a.requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, REQUEST);
            return;
        }
        a.getSharedPreferences("panel", 0).edit().putBoolean(KEY, on).apply();
        if (a instanceof MainActivity) {
            MainActivity main = (MainActivity)a;
            main.mic.focus(false);
            main.mic.focus(main.hasWindowFocus());
        }
    }

    MicLink(MainActivity panel) { this.panel = panel; }

    static void prepare(File root) {
        for (String name : new String[]{PCM, DEMAND}) {
            try {
                Os.mkfifo(new File(root, name).getPath(), 0600);
            } catch (ErrnoException e) {
                if (e.errno != OsConstants.EEXIST) Log.w("MicLink", "FIFO unavailable", e);
            }
        }
    }

    void focus(boolean focused) {
        if (!focused) {
            Thread old = worker;
            worker = null;
            if (old != null) old.interrupt();
        } else if (worker == null && Device.current(panel) == Device.PHONE) {
            worker = new Thread(this::serve, "mic-link");
            worker.start();
        }
    }

    private FileDescriptor pipe(String name, int mode) throws Exception {
        File file = new File(panel.getFilesDir().getCanonicalFile(), "root/" + name);
        if (!file.getCanonicalFile().equals(file.getAbsoluteFile())) throw new IOException("Unexpected path");
        FileDescriptor fd = Os.open(file.getPath(), mode | OsConstants.O_CLOEXEC |
                OsConstants.O_NOFOLLOW | OsConstants.O_NONBLOCK, 0);
        try {
            if (!OsConstants.S_ISFIFO(Os.fstat(fd).st_mode)) throw new IOException("Expected pipe");
            return fd;
        } catch (Exception e) {
            Os.close(fd);
            throw e;
        }
    }

    private static int read(FileDescriptor fd, byte[] demand) throws Exception {
        try { return Os.read(fd, demand, 0, demand.length); }
        catch (ErrnoException e) {
            if (e.errno != OsConstants.EAGAIN) throw e;
            return 0;
        }
    }

    // 只有前台窗口读请求，录音设备随客体的输入周期启停。
    private synchronized void serve() {
        Thread current = Thread.currentThread();
        try {
            while (worker == current) {
                try {
                    serveDemand();
                } catch (InterruptedException e) {
                    break;
                } catch (Exception e) {
                    if (worker != current) break;
                    Log.w("MicLink", "Input unavailable, waiting for fresh demand: "
                            + e.getClass().getSimpleName());
                }
                if (worker != current) break;
                try { Thread.sleep(1000); } catch (InterruptedException e) { break; }
            }
        } finally {
            panel.runOnUiThread(() -> {
                if (worker == current) worker = null;
            });
        }
    }

    private void serveDemand() throws Exception {
        FileDescriptor demand = null, pcm = null;
        AudioRecord recorder = null;
        try {
            if (worker != Thread.currentThread()) return;
            demand = pipe(DEMAND, OsConstants.O_RDONLY);
            byte[] requests = new byte[65536];
            read(demand, requests); // 丢弃切到后台期间积累的请求。
            short[] samples = new short[480];
            byte[] data = new byte[1920];
            long last = 0;
            boolean warned = false;
            while (worker == Thread.currentThread()) {
                if (read(demand, requests) > 0) last = SystemClock.elapsedRealtime();
                if (last != 0 && !enabled(panel)) {
                    if (!warned) {
                        warned = true;
                        panel.runOnUiThread(() -> Toast.makeText(panel, R.string.mic_off, Toast.LENGTH_LONG).show());
                    }
                    if (recorder == null) {
                        Thread.sleep(200);
                        last = 0;
                        continue;
                    }
                    last = 0;
                }
                if (last == 0 || SystemClock.elapsedRealtime() - last > 200) {
                    if (recorder != null) {
                        recorder.release();
                        recorder = null;
                        Os.close(pcm);
                        pcm = null;
                    }
                    Thread.sleep(enabled(panel) ? 20 : 200);
                    continue;
                }
                if (recorder == null) {
                    pcm = pipe(PCM, OsConstants.O_RDWR);
                    // 上一段录音结束时宿主可能已多送了几帧，不能带入下一段。
                    read(pcm, requests);
                    Os.write(pcm, new byte[3840], 0, 3840);
                    int min = AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_MONO,
                            AudioFormat.ENCODING_PCM_16BIT);
                    recorder = new AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION, 48000,
                            AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, Math.max(min, 7680));
                    if (worker != Thread.currentThread() || !enabled(panel)) return;
                    recorder.startRecording();
                    if (recorder.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING)
                        throw new IOException("AudioRecord did not start");
                }
                int n = recorder.read(samples, 0, samples.length);
                if (n <= 0 || worker != Thread.currentThread()) break;
                for (int i = 0; i < n; i++) {
                    // 数字麦克风输入会再经过客体的增益处理，预留余量。
                    int v = samples[i] / 8;
                    data[4*i] = data[4*i+2] = (byte)v;
                    data[4*i+1] = data[4*i+3] = (byte)(v >> 8);
                }
                try { Os.write(pcm, data, 0, n * 4); }
                catch (ErrnoException e) { if (e.errno != OsConstants.EAGAIN) throw e; }
            }
        } finally {
            if (recorder != null) recorder.release();
            try { if (pcm != null) Os.close(pcm); } catch (ErrnoException ignored) {}
            try { if (demand != null) Os.close(demand); } catch (ErrnoException ignored) {}
        }
    }
}
