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

    public static void init(Context ctx) {
        try {
            sAudio = (AudioManager) ctx.getApplicationContext()
                    .getSystemService(Context.AUDIO_SERVICE);
        } catch (Throwable t) {
            Log.e(TAG, "getSystemService failed", t);
            sAudio = null;
        }
        nativeInit();
    }

    private static int maxIndex() {
        if (sAudio == null) return 0;
        try {
            return sAudio.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
        } catch (Throwable t) {
            return 0;
        }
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
        int index = (int) Math.round(percent * max / 100.0);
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