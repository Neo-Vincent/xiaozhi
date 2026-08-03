package com.xiaozhi.cli;

import android.Manifest;
import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.TextView;

/**
 * Simple launcher: starts the native engine and shows the local HTTP config
 * page in a WebView. Android 5.1 (API 22) grants RECORD_AUDIO at install time,
 * so no runtime permission request is needed.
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

    private String configPath() {
        return getFilesDir() + "/config.json";
    }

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
        webView.loadUrl("http://127.0.0.1:" + XzNative.DEFAULT_HTTP_PORT + "/");

        btnStart.setOnClickListener(new android.view.View.OnClickListener() {
            @Override
            public void onClick(android.view.View v) { startEngine(); }
        });
        btnStop.setOnClickListener(new android.view.View.OnClickListener() {
            @Override
            public void onClick(android.view.View v) { stopEngine(); }
        });
    }

    private void startEngine() {
        XzNative.start(configPath(), XzNative.DEFAULT_HTTP_PORT);
        ui.removeCallbacks(statusRunnable);
        ui.postDelayed(statusRunnable, 500);
        // Reload the web UI after the server starts.
        webView.postDelayed(new Runnable() {
            @Override
            public void run() {
                webView.loadUrl("http://127.0.0.1:" + XzNative.DEFAULT_HTTP_PORT + "/");
            }
        }, 1500);
    }

    private void stopEngine() {
        XzNative.stop();
    }

    private void updateStatus() {
        boolean running = XzNative.isRunning();
        status.setText(running ? "运行中" : "已停止");
        btnStart.setEnabled(!running);
        btnStop.setEnabled(running);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        ui.removeCallbacks(statusRunnable);
    }
}
