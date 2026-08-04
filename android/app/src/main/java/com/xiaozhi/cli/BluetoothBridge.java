package com.xiaozhi.cli;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.provider.Settings;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;

/**
 * Java-side Bluetooth bridge. The native MCP tools (bt.*) call into these
 * static methods over JNI; this class wraps the Android BluetoothAdapter /
 * BluetoothDevice APIs (including @hide methods via reflection) so the native
 * engine never touches the Android framework directly.
 *
 * init() must be called from an app component (Java thread) before any native
 * bt.* tool is invoked; it caches the app context, registers a pairing-request
 * auto-confirm receiver and resolves the native bridge class.
 */
public class BluetoothBridge {
    private static final String TAG = "BTBridge";

    // BluetoothDevice connection states (not exposed publicly in API 22).
    private static final int STATE_CONNECTED = 2;
    private static final int STATE_DISCONNECTED = 0;

    private static Context sCtx;
    private static BluetoothAdapter sAdapter;

    private static final List<BluetoothDevice> sFound = new ArrayList<>();

    private static final BroadcastReceiver sReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context ctx, Intent intent) {
            String action = intent.getAction();
            if (BluetoothDevice.ACTION_FOUND.equals(action)) {
                BluetoothDevice d = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                if (d != null) {
                    synchronized (sFound) {
                        sFound.add(d);
                    }
                }
            } else if (BluetoothDevice.ACTION_PAIRING_REQUEST.equals(action)) {
                BluetoothDevice d = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                if (d != null) {
                    autoConfirmPairing(d);
                }
            }
        }
    };

    public static void init(Context ctx) {
        sCtx = ctx.getApplicationContext();
        sAdapter = BluetoothAdapter.getDefaultAdapter();
        if (sAdapter == null) {
            Log.w(TAG, "no Bluetooth adapter");
            return;
        }
        // The R1 is a speaker: keep Bluetooth on so a phone can connect and
        // stream music at any time (the user pairs once, reconnects later).
        if (!sAdapter.isEnabled()) {
            sAdapter.enable();
            Log.i(TAG, "adapter was off; enabling");
        }
        IntentFilter f = new IntentFilter();
        f.addAction(BluetoothDevice.ACTION_FOUND);
        f.addAction(BluetoothDevice.ACTION_PAIRING_REQUEST);
        try {
            sCtx.registerReceiver(sReceiver, f);
        } catch (Throwable t) {
            Log.w(TAG, "registerReceiver failed: " + t);
        }
        nativeInit();
    }

    // ---- Adapter power ---------------------------------------------------

    public static boolean enabled() {
        return sAdapter != null && sAdapter.isEnabled();
    }

    public static boolean enable() {
        if (sAdapter == null) return false;
        if (sAdapter.isEnabled()) return true;
        return sAdapter.enable();
    }

    public static boolean disable() {
        if (sAdapter == null) return false;
        return sAdapter.disable();
    }

    // ---- Discoverable ----------------------------------------------------

    public static boolean setDiscoverable(int seconds) {
        if (sAdapter == null) return false;
        try {
            int ms = seconds <= 0 ? 0 : seconds * 1000;
            Settings.Global.putInt(sCtx.getContentResolver(),
                    "bluetooth_discoverable_timeout", ms);
            Method m = BluetoothAdapter.class.getMethod("setScanMode", int.class);
            return (Boolean) m.invoke(sAdapter, BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE);
        } catch (Throwable t) {
            Log.e(TAG, "setDiscoverable failed", t);
            return false;
        }
    }

    // ---- Status ----------------------------------------------------------

    public static String statusJson() {
        JSONObject o = new JSONObject();
        try {
            o.put("available", sAdapter != null);
            if (sAdapter != null) {
                o.put("enabled", sAdapter.isEnabled());
                o.put("state", stateName(sAdapter.getState()));
                o.put("name", sAdapter.getName());
                o.put("address", sAdapter.getAddress());
                int mode = sAdapter.getScanMode();
                o.put("discoverable",
                        mode == BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE);

                JSONArray bonded = new JSONArray();
                JSONArray connected = new JSONArray();
                Set<BluetoothDevice> set = sAdapter.getBondedDevices();
                if (set != null) {
                    for (BluetoothDevice d : set) {
                        JSONObject jd = new JSONObject();
                        jd.put("name", safeName(d));
                        jd.put("address", d.getAddress());
                        int cs = connectionState(d);
                        jd.put("connected", cs == STATE_CONNECTED);
                        bonded.put(jd);
                        if (cs == STATE_CONNECTED) {
                            connected.put(jd);
                        }
                    }
                }
                o.put("bonded", bonded);
                o.put("connected", connected);
            }
        } catch (JSONException e) {
            // never
        }
        return o.toString();
    }

    // ---- Scan ------------------------------------------------------------

    public static String scanJson(int timeoutMs) {
        JSONObject o = new JSONObject();
        try {
            if (sAdapter == null || !sAdapter.isEnabled()) {
                o.put("devices", new JSONArray());
                o.put("error", "adapter not enabled");
                return o.toString();
            }
            sFound.clear();
            if (!sAdapter.startDiscovery()) {
                o.put("devices", new JSONArray());
                o.put("error", "startDiscovery failed");
                return o.toString();
            }
            try {
                Thread.sleep(Math.max(1000, timeoutMs));
            } catch (InterruptedException e) {
                // ignore
            }
            sAdapter.cancelDiscovery();

            JSONArray arr = new JSONArray();
            synchronized (sFound) {
                for (BluetoothDevice d : sFound) {
                    JSONObject jd = new JSONObject();
                    jd.put("name", safeName(d));
                    jd.put("address", d.getAddress());
                    jd.put("bonded", d.getBondState() == BluetoothDevice.BOND_BONDED);
                    arr.put(jd);
                }
            }
            o.put("devices", arr);
        } catch (JSONException e) {
            // never
        }
        return o.toString();
    }

    // ---- Pairing / unpair / disconnect -----------------------------------

    public static String pair(String mac) {
        if (sAdapter == null) return "无蓝牙适配器";
        BluetoothDevice d = getRemoteDevice(mac);
        if (d == null) return "无效 MAC: " + mac;
        if (d.getBondState() == BluetoothDevice.BOND_BONDED) {
            return "已配对: " + mac;
        }
        try {
            Method m = BluetoothDevice.class.getMethod("createBond");
            boolean ok = (Boolean) m.invoke(d);
            return ok ? "ok, 正在配对 " + mac : "配对发起失败: " + mac;
        } catch (Throwable t) {
            return "配对异常: " + t.getMessage();
        }
    }

    public static String unpair(String mac) {
        if (sAdapter == null) return "无蓝牙适配器";
        BluetoothDevice d = getRemoteDevice(mac);
        if (d == null) return "无效 MAC: " + mac;
        try {
            Method m = BluetoothDevice.class.getMethod("removeBond");
            boolean ok = (Boolean) m.invoke(d);
            return ok ? "ok, 已解除配对 " + mac : "解除配对失败: " + mac;
        } catch (Throwable t) {
            return "解除配对异常: " + t.getMessage();
        }
    }

    public static String disconnect(String mac) {
        if (sAdapter == null) return "无蓝牙适配器";
        BluetoothDevice d = getRemoteDevice(mac);
        if (d == null) return "无效 MAC: " + mac;
        try {
            Method m = BluetoothDevice.class.getMethod("disconnect");
            boolean ok = (Boolean) m.invoke(d);
            return ok ? "ok, 已断开 " + mac : "断开失败: " + mac;
        } catch (Throwable t) {
            return "断开异常: " + t.getMessage();
        }
    }

    // ---- Helpers ---------------------------------------------------------

    private static void autoConfirmPairing(BluetoothDevice d) {
        try {
            Method m = BluetoothDevice.class.getMethod("setPairingConfirmation", boolean.class);
            m.invoke(d, true);
            Log.i(TAG, "auto-confirmed pairing with " + d.getAddress());
        } catch (Throwable t) {
            Log.w(TAG, "auto-confirm failed: " + t);
        }
    }

    private static BluetoothDevice getRemoteDevice(String mac) {
        try {
            Method m = BluetoothAdapter.class.getMethod("getRemoteDevice", String.class);
            return (BluetoothDevice) m.invoke(sAdapter, mac);
        } catch (Throwable t) {
            return null;
        }
    }

    private static int connectionState(BluetoothDevice d) {
        try {
            Method m = BluetoothDevice.class.getMethod("getConnectionState");
            return (Integer) m.invoke(d);
        } catch (Throwable t) {
            return STATE_DISCONNECTED;
        }
    }

    private static String safeName(BluetoothDevice d) {
        try {
            String n = d.getName();
            return n == null ? "" : n;
        } catch (Throwable t) {
            return "";
        }
    }

    private static String stateName(int s) {        switch (s) {
            case BluetoothAdapter.STATE_OFF: return "OFF";
            case BluetoothAdapter.STATE_TURNING_ON: return "TURNING_ON";
            case BluetoothAdapter.STATE_ON: return "ON";
            case BluetoothAdapter.STATE_TURNING_OFF: return "TURNING_OFF";
            default: return "UNKNOWN";
        }
    }

    static {
        System.loadLibrary("xiaozhi");
    }

    private static native void nativeInit();
}
