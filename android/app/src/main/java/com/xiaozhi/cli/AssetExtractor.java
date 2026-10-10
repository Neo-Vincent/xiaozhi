package com.xiaozhi.cli;

import android.content.Context;
import android.content.res.AssetManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Copies the bundled models and default config out of the APK's assets into
 * the app data dir on first run, so the engine works right after install with
 * no manual file copying. Files created here are owned by the app, so the web
 * config page can overwrite config.json later.
 */
public class AssetExtractor {

    private AssetExtractor() {}

    /** Copy assets/models/* -> files/models/*, assets/prompts/* -> files/prompts/* and,
     *  if absent, config.json. */
    public static void extract(Context ctx) {
        File filesDir = ctx.getFilesDir();
        copyTree(ctx.getAssets(), "models", new File(filesDir, "models"));
        copyTree(ctx.getAssets(), "prompts", new File(filesDir, "prompts"));
        File cfg = new File(filesDir, "config.json");
        if (!cfg.exists()) {
            copyFile(ctx.getAssets(), "config.json", cfg);
        }
        // Root helper for the R1 4-mic capture (started via su by the native
        // engine when capture_backend=="uni4mic"). Must be executable.
        File helper = new File(filesDir, "uni4mic_helper");
        copyFile(ctx.getAssets(), "uni4mic_helper", helper);
        helper.setExecutable(true, false);
    }

    private static void copyTree(AssetManager am, String assetPath, File destDir) {
        String[] children;
        try {
            children = am.list(assetPath);
        } catch (IOException e) {
            return;
        }
        if (children == null || children.length == 0) {
            // A file, not a directory.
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

    private static void copyFile(AssetManager am, String assetPath, File dest) {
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
            // Best effort; engine logs if a model is missing.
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
