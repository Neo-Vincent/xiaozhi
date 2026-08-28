package com.xiaozhi.cli;

import android.app.Notification;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;

/**
 * Foreground service that hosts the native xiaozhi engine. The engine starts
 * in onCreate (auto-start: app launch or boot) and runs until the service is
 * stopped. Keeping it a foreground service prevents the system from killing it
 * in the background.
 */
public class XzService extends Service {

    private static final int NOTIF_ID = 1;

    @Override
    public void onCreate() {
        super.onCreate();
        // Extract bundled models + default config on first run (owned by the
        // app, so the web page can save config later).
        AssetExtractor.extract(this);
        // Initialise the Bluetooth bridge (registers the pairing auto-confirm
        // receiver + resolves the JNI bridge) before the engine starts, so the
        // native bt.* MCP tools can reach BluetoothAdapter.
        BluetoothBridge.init(this);
        // Initialise the WiFi bridge (caches WifiManager + resolves the JNI
        // bridge) so the engine's AP provisioning mode and the config page's
        // WiFi form can reach WifiManager.
        WifiBridge.init(this);
        // Initialise the system-volume bridge (caches AudioManager + resolves
        // the JNI bridge) so the status-page slider / volume.* MCP tools /
        // physical volume keys control the actual system volume.
        VolumeBridge.init(this);
        // Auto-start the engine — no manual "start" button needed.
        XzNative.start(getFilesDir() + "/config.json", XzNative.DEFAULT_HTTP_PORT);
        startForegroundCompat();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        // Ensure engine is running even if the service is restarted by the OS.
        if (!XzNative.isRunning()) {
            AssetExtractor.extract(this);
            BluetoothBridge.init(this);
            WifiBridge.init(this);
            VolumeBridge.init(this);
            XzNative.start(getFilesDir() + "/config.json", XzNative.DEFAULT_HTTP_PORT);
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        XzNative.stop();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void startForegroundCompat() {
        Notification.Builder builder;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.JELLY_BEAN) {
            builder = new Notification.Builder(this);
        } else {
            builder = new Notification.Builder(this);
        }
        builder.setSmallIcon(R.drawable.ic_launcher)
                .setContentTitle("小智")
                .setContentText("语音助手运行中");
        // Tapping the notification opens the config page.
        Intent activityIntent = new Intent(this, MainActivity.class);
        PendingIntent pi = PendingIntent.getActivity(this, 0, activityIntent, 0);
        builder.setContentIntent(pi);

        Notification notif = Build.VERSION.SDK_INT >= Build.VERSION_CODES.JELLY_BEAN
                ? builder.build() : builder.getNotification();
        startForeground(NOTIF_ID, notif);
    }
}
