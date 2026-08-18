package com.xiaozhi.cli;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.NetworkInfo;
import android.net.wifi.ScanResult;
import android.net.wifi.WifiConfiguration;
import android.net.wifi.WifiManager;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.lang.reflect.Method;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.util.Enumeration;
import java.util.List;

/**
 * Java-side WiFi bridge. The native engine (AP provisioning mode + the HTTP
 * config page's WiFi form) calls into these static methods over JNI. Wraps the
 * Android WifiManager / ConnectivityManager APIs, including the @hide
 * setWifiApEnabled (hotspot) method via reflection.
 *
 * Provisioning flow (no WiFi connection): the device turns its radio into an
 * OPEN access point ("XiaozhiR1"), the phone joins it and opens the local HTTP
 * config page (http://<ap-ip>:8080), enters the target SSID/password, and the
 * engine switches to STA client mode via connectWifi(). addNetwork /
 * enableNetwork need no root on Android 5.1 and persist automatically.
 *
 * init() must be called from an app component (Java thread) before any native
 * wifi.* call; it caches the app context and resolves the native bridge class.
 */
public class WifiBridge {
    private static final String TAG = "WifiBridge";

    // WIFI_AP_STATE_ENABLED (@hide constant).
    private static final int WIFI_AP_STATE_ENABLED = 13;

    private static Context sCtx;
    private static WifiManager sWifi;
    private static ConnectivityManager sConn;

    // Async connect state (volatile, written by the worker thread).
    private static volatile boolean sConnecting = false;
    private static volatile String sConnectSsid = "";
    private static volatile boolean sConnectHidden = false;
    private static volatile String sConnectError = "";
    private static volatile String sConnectIp = "";

    public static void init(Context ctx) {
        sCtx = ctx.getApplicationContext();
        sWifi = (WifiManager) sCtx.getSystemService(Context.WIFI_SERVICE);
        sConn = (ConnectivityManager) sCtx.getSystemService(Context.CONNECTIVITY_SERVICE);
        nativeInit();
    }

    private static boolean hasWifi() {
        return sWifi != null;
    }

    public static boolean wifiEnabled() {
        return hasWifi() && sWifi.isWifiEnabled();
    }

    // ---- Provisioning AP mode (open hotspot) ---------------------------

    public static boolean enableAp(String ssid) {
        if (!hasWifi()) return false;
        try {
            WifiConfiguration cfg = new WifiConfiguration();
            cfg.SSID = "\"" + ssid + "\"";
            cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE);
            Method m = WifiManager.class.getMethod(
                    "setWifiApEnabled", WifiConfiguration.class, boolean.class);
            Object r = m.invoke(sWifi, cfg, true);
            boolean ok = Boolean.TRUE.equals(r);
            Log.i(TAG, "enableAp(" + ssid + ") -> " + ok);
            return ok;
        } catch (Throwable t) {
            Log.e(TAG, "enableAp failed", t);
            return false;
        }
    }

    public static boolean disableAp() {
        if (!hasWifi()) return false;
        try {
            Method m = WifiManager.class.getMethod(
                    "setWifiApEnabled", WifiConfiguration.class, boolean.class);
            Object r = m.invoke(sWifi, null, false);
            return Boolean.TRUE.equals(r);
        } catch (Throwable t) {
            Log.e(TAG, "disableAp failed", t);
            return false;
        }
    }

    public static boolean apEnabled() {
        if (!hasWifi()) return false;
        try {
            Method m = WifiManager.class.getMethod("getWifiApState");
            int st = (Integer) m.invoke(sWifi);
            return st == WIFI_AP_STATE_ENABLED;
        } catch (Throwable t) {
            return false;
        }
    }

    public static String apIp() {
        // Android tethering default subnet is 192.168.43.1; resolve the actual
        // IPv4 of the (up) WiFi interface where possible.
        try {
            Enumeration<NetworkInterface> nets = NetworkInterface.getNetworkInterfaces();
            while (nets != null && nets.hasMoreElements()) {
                NetworkInterface ni = nets.nextElement();
                if (!ni.isUp()) continue;
                Enumeration<InetAddress> addrs = ni.getInetAddresses();
                while (addrs.hasMoreElements()) {
                    InetAddress a = addrs.nextElement();
                    if (a instanceof Inet4Address && !a.isLoopbackAddress()) {
                        byte[] b = a.getAddress();
                        if ((b[0] & 0xFF) == 192) {  // private 192.x (tethering)
                            return a.getHostAddress();
                        }
                    }
                }
            }
        } catch (Throwable t) {
            // ignore
        }
        return "192.168.43.1";
    }

    // ---- Connectivity --------------------------------------------------

    public static boolean connected() {
        if (sConn == null) return false;
        NetworkInfo ni = sConn.getActiveNetworkInfo();
        return ni != null && ni.isConnected()
                && ni.getType() == ConnectivityManager.TYPE_WIFI;
    }

    public static String currentSsid() {
        if (sWifi == null) return "";
        String ssid = sWifi.getConnectionInfo() != null
                ? sWifi.getConnectionInfo().getSSID() : "";
        if (ssid == null) return "";
        if (ssid.length() >= 2 && ssid.startsWith("\"") && ssid.endsWith("\"")) {
            ssid = ssid.substring(1, ssid.length() - 1);
        }
        return ssid;
    }

    public static String currentIp() {
        if (sWifi == null) return "";
        int ip = sWifi.getConnectionInfo() != null
                ? sWifi.getConnectionInfo().getIpAddress() : 0;
        return intToIp(ip);
    }

    private static String intToIp(int ip) {
        return (ip & 0xFF) + "." + ((ip >> 8) & 0xFF) + "."
                + ((ip >> 16) & 0xFF) + "." + ((ip >> 24) & 0xFF);
    }

    public static boolean hasConfiguredNetworks() {
        if (sWifi == null) return false;
        List<WifiConfiguration> list = sWifi.getConfiguredNetworks();
        return list != null && !list.isEmpty();
    }

    public static int configuredCount() {
        if (sWifi == null) return 0;
        List<WifiConfiguration> list = sWifi.getConfiguredNetworks();
        return list == null ? 0 : list.size();
    }

    // ---- Async connect to a WiFi network -------------------------------

    public static String startConnect(String ssid, String password, boolean hidden) {
        if (!hasWifi()) return "无 WiFi 适配器";
        if (sConnecting) return "正在连接中...";
        if (ssid == null || ssid.isEmpty()) return "SSID 为空";
        sConnecting = true;
        sConnectSsid = ssid;
        sConnectHidden = hidden;
        sConnectError = "";
        sConnectIp = "";
        final String fssid = ssid;
        final String fpass = password == null ? "" : password;
        final boolean fhidden = hidden;
        new Thread(new Runnable() {
            @Override public void run() {
                doConnect(fssid, fpass, fhidden);
            }
        }, "wifi-connect").start();
        return "";
    }

    private static void doConnect(String ssid, String password, boolean hidden) {
        try {
            WifiConfiguration cfg = new WifiConfiguration();
            cfg.SSID = "\"" + ssid + "\"";
            if (password.isEmpty()) {
                cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.NONE);
            } else {
                cfg.preSharedKey = "\"" + password + "\"";
                cfg.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.WPA_PSK);
            }
            cfg.hiddenSSID = hidden;
            int netId = sWifi.addNetwork(cfg);
            if (netId == -1) {
                sConnectError = "addNetwork 失败";
                sConnecting = false;
                return;
            }
            sWifi.saveConfiguration();
            sWifi.disconnect();
            if (!sWifi.enableNetwork(netId, true)) {
                sConnectError = "enableNetwork 失败";
                sConnecting = false;
                return;
            }
            // Poll until connected (or ~25 s timeout).
            long deadline = System.currentTimeMillis() + 25000;
            while (System.currentTimeMillis() < deadline) {
                if (connected()) {
                    sConnectIp = currentIp();
                    sConnecting = false;
                    return;
                }
                Thread.sleep(1000);
            }
            sConnectError = "连接超时（请检查密码）";
            sConnecting = false;
        } catch (Throwable t) {
            sConnectError = "连接异常: " + t.getMessage();
            sConnecting = false;
        }
    }

    // ---- Status / scan JSON --------------------------------------------

    public static String statusJson() {
        JSONObject o = new JSONObject();
        try {
            o.put("available", hasWifi());
            if (hasWifi()) {
                o.put("wifi_enabled", wifiEnabled());
                o.put("connected", connected());
                o.put("ssid", currentSsid());
                o.put("ip", currentIp());
                o.put("ap_enabled", apEnabled());
                o.put("ap_ip", apIp());
                o.put("configured", configuredCount());
                o.put("connecting", sConnecting);
                o.put("connect_ssid", sConnecting ? sConnectSsid : "");
                o.put("connect_error", sConnecting ? "" : sConnectError);
            }
        } catch (JSONException e) {
            // never
        }
        return o.toString();
    }

    public static String scanJson(int timeoutMs) {
        JSONObject o = new JSONObject();
        try {
            if (!hasWifi() || !sWifi.isWifiEnabled()) {
                o.put("networks", new JSONArray());
                o.put("error", "wifi disabled");
                return o.toString();
            }
            sWifi.startScan();
            try {
                Thread.sleep(Math.max(1500, timeoutMs));
            } catch (InterruptedException e) {
                // ignore
            }
            List<ScanResult> results = sWifi.getScanResults();
            JSONArray arr = new JSONArray();
            if (results != null) {
                for (ScanResult r : results) {
                    if (r.SSID == null || r.SSID.isEmpty()) continue;
                    JSONObject j = new JSONObject();
                    j.put("ssid", r.SSID);
                    j.put("bssid", r.BSSID);
                    j.put("rssi", r.level);
                    arr.put(j);
                }
            }
            o.put("networks", arr);
        } catch (JSONException e) {
            // never
        }
        return o.toString();
    }

    static {
        System.loadLibrary("xiaozhi");
    }

    private static native void nativeInit();
}
