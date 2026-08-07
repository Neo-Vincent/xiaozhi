package com.xiaozhi.cli;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.TextView;

/**
 * Launcher: on open, starts the xiaozhi foreground service automatically (the
 * engine boots with no manual button tap) and shows the local HTTP config /
 * chat page in a WebView.
 */
public class MainActivity extends Activity {
    private WebView webView;
    private Button btnStart;
    private Button btnStop;
    private TextView status;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Runnable statusRunnable = new Runnable() {
        @Override
        public void run() {
            updateStatus();
            ui.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        webView = (WebView) findViewById(R.id.webview);
        btnStart = (Button) findViewById(R.id.btn_start);
        btnStop = (Button) findViewById(R.id.btn_stop);
        status = (TextView) findViewById(R.id.status);

        webView.getSettings().setJavaScriptEnabled(true);
        webView.setWebViewClient(new WebViewClient());

        // Auto-start the engine service — no manual button needed.
        startService(new Intent(this, XzService.class));

        btnStart.setOnClickListener(new android.view.View.OnClickListener() {
            @Override
            public void onClick(android.view.View v) { startService(new Intent(MainActivity.this, XzService.class)); }
        });
        btnStop.setOnClickListener(new android.view.View.OnClickListener() {
            @Override
            public void onClick(android.view.View v) { XzNative.stop(); }
        });

        // Give the engine a moment to start its HTTP server before loading it.
        webView.postDelayed(new Runnable() {
            @Override
            public void run() {
                webView.loadUrl("http://127.0.0.1:" + XzNative.DEFAULT_HTTP_PORT + "/");
            }
        }, 1500);
        ui.postDelayed(statusRunnable, 500);
    }

    private void updateStatus() {
        boolean running = XzNative.isRunning();
        status.setText(running ? "运行中" : "已停止");
        btnStart.setEnabled(!running);
        btnStop.setEnabled(running);
    }

    /**
     * Report physical key events to the engine's key monitor. The window must
     * have focus (this activity is the launcher/front activity) for the
     * framework to dispatch KeyEvents here; that is the only no-root path on
     * the R1 (untrusted_app cannot read /dev/input directly under SELinux).
     * Report before dispatching to the view hierarchy so keys consumed by the
     * WebView are still captured.
     */
    @Override
    public boolean dispatchKeyEvent(android.view.KeyEvent event) {
        try {
            XzNative.reportKeyEvent(event.getKeyCode(), event.getScanCode(),
                    event.getAction(), event.getEventTime());
        } catch (Throwable t) {
            // Engine not loaded yet / JNI not ready: ignore.
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        ui.removeCallbacks(statusRunnable);
    }
}
