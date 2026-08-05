package com.xiaozhi.aecalib;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;
import android.widget.Toast;

public class MainActivity extends Activity {
    static {
        System.loadLibrary("aec_calib");
    }

    private static native void startMeasure();
    private static native void stopMeasure();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView tv = new TextView(this);
        tv.setText("AEC echo-path measurement running.\n"
                + "Plays a periodic burst at 20/40/60/80/100% volume,\n"
                + "records the mic, and logs the echo delay to logcat\n"
                + "(tag AecCalib). ~30s total.");
        tv.setPadding(24, 24, 24, 24);
        setContentView(tv);
        startMeasure();
    }

    @Override
    protected void onDestroy() {
        stopMeasure();
        super.onDestroy();
    }
}
