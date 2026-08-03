package com.xiaozhi.cli;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/**
 * Auto-starts the xiaozhi service when the device finishes booting, so the
 * assistant is available without launching the app manually.
 */
public class BootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        String action = intent.getAction();
        if (Intent.ACTION_BOOT_COMPLETED.equals(action)
                || "android.intent.action.QUICKBOOT_POWERON".equals(action)) {
            Intent service = new Intent(context, XzService.class);
            context.startService(service);
        }
    }
}
