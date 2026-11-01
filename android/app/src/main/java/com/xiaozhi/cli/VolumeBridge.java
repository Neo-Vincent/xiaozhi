package com.xiaozhi.cli;

import android.content.Context;
import android.media.AudioManager;
import android.util.Log;

/**
 * Java-side system-volume bridge. The native engine's volume control (status
 * page slider, volume.* MCP tools, physical volume keys) maps onto the Android
 * MUSIC stream volume through AudioManager, so the xiaozhi volume is the actual
 * speaker volume of the device (0-100% over the stream's index range).
 *
 * init() must be called from an app component (Java thread) before any native
 * volume.* call; it caches the app context and resolves the native bridge.
 */
public class VolumeBridge {
    private static final String TAG = "VolumeBridge";

    private static AudioManager sAudio;
    private static int sMaxVolume = -1;

    public static void init(Context ctx) {
        try {
            sAudio = (AudioManager) ctx.getApplicationContext()
                    .getSystemService(Context.AUDIO_SERVICE);
        } catch (Throwable t) {
            Log.e(TAG, "getSystemService failed", t);
            sAudio = null;
        }
        sMaxVolume = -1;  // re-read from the (possibly new) AudioManager
        nativeInit();
    }

    private static int maxIndex() {
        if (sAudio == null) return 0;
        // The max index is constant for a stream; cache it so the frequent
        // volume() calls (AEC render scale, /api/status) do one binder call at
        // most instead of two.
        if (sMaxVolume > 0) return sMaxVolume;
        try {
            sMaxVolume = sAudio.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
        } catch (Throwable t) {
            sMaxVolume = 0;
        }
        return sMaxVolume;
    }

    /** Current system MUSIC volume as a percentage (0-100), or -1 if unavailable. */
    public static int volume() {
        if (sAudio == null) return -1;
        int max = maxIndex();
        if (max <= 0) return 0;
        int cur = sAudio.getStreamVolume(AudioManager.STREAM_MUSIC);
        int pct = (int) Math.round(cur * 100.0 / max);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        return pct;
    }

    /** Set the system MUSIC stream volume from a percentage (0-100). */
    public static void setVolume(int percent) {
        if (sAudio == null) return;
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        int max = maxIndex();
        if (max <= 0) return;
        // Floor, not round: the MUSIC stream has only ~15 steps, so rounding
        // 70% up to index 11 reads back as 73%. That overshoots a max_volume
        // ceiling and made the engine re-clamp the same value every 500 ms.
        // Flooring keeps the effective level at or below the requested one.
        int index = (int) (percent * max / 100.0);
        if (index < 0) index = 0;
        if (index > max) index = max;
        try {
            sAudio.setStreamVolume(AudioManager.STREAM_MUSIC, index, 0);
            Log.i(TAG, "set volume " + percent + "% -> index " + index + "/" + max);
        } catch (Throwable t) {
            Log.e(TAG, "setStreamVolume failed", t);
        }
    }

    static {
        System.loadLibrary("xiaozhi");
    }

    private static native void nativeInit();
}