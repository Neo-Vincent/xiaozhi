package com.xiaozhi.waketest;

import android.app.Activity;
import android.content.Context;
import android.content.res.AssetManager;
import android.os.Bundle;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

public class MainActivity extends Activity {
    static {
        System.loadLibrary("wake_test");
    }

    private static native void startTest(String modelDir, String keyword,
            String vadModel, int micGainDb, int vadGate, String wavPath);
    private static native void stopTest();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView tv = new TextView(this);
        tv.setText("Wake-word test running.\n"
                + "Say the wake word into the mic; results are logged to\n"
                + "logcat with tag WakeTest (mic level, VAD state, detections).\n"
                + "Raw mic PCM is dumped to the app files dir for offline replay.\n"
                + "\nSettings: mic_gain=+18dB, KWS ungated (always fed).");
        tv.setPadding(24, 24, 24, 24);
        setContentView(tv);

        extractModel();
        File filesDir = getFilesDir();
        String modelDir = new File(filesDir, "models/" +
                "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01").getAbsolutePath();
        String vadModel = new File(filesDir, "models/silero_vad.onnx").getAbsolutePath();
        String wavPath = new File(filesDir, "waketest_mic.wav").getAbsolutePath();

        // vadGate=1 + Silero VAD: mirror the engine's real idle path, where the
        // KWS is ONLY fed while the VAD reports speech. mic_gain=18 (R1 measured).
        startTest(modelDir, "你好小智", vadModel, 18, 1, wavPath);
    }

    @Override
    protected void onDestroy() {
        stopTest();
        super.onDestroy();
    }

    /** Copy assets/models/* -> files/models/* (same as the main app). */
    private void extractModel() {
        copyTree(getAssets(), "models", new File(getFilesDir(), "models"));
    }

    private void copyTree(AssetManager am, String assetPath, File destDir) {
        String[] children;
        try {
            children = am.list(assetPath);
        } catch (IOException e) {
            return;
        }
        if (children == null || children.length == 0) {
            copyFile(am, assetPath, destDir);
            return;
        }
        if (!destDir.exists() && !destDir.mkdirs()) {
            return;
        }
        for (String child : children) {
            copyTree(am, assetPath + "/" + child, new File(destDir, child));
        }
    }

    private void copyFile(AssetManager am, String assetPath, File dest) {
        InputStream in = null;
        OutputStream out = null;
        try {
            in = am.open(assetPath);
            if (dest.getParentFile() != null && !dest.getParentFile().exists()) {
                dest.getParentFile().mkdirs();
            }
            out = new FileOutputStream(dest);
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) != -1) {
                out.write(buf, 0, n);
            }
        } catch (IOException e) {
            // Best effort; native logs if the model is missing.
        } finally {
            if (in != null) {
                try { in.close(); } catch (IOException ignored) {}
            }
            if (out != null) {
                try { out.close(); } catch (IOException ignored) {}
            }
        }
    }
}
