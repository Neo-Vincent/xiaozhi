package com.xiaozhi.cli;

/**
 * JNI bridge to the native xiaozhi engine.
 */
public class XzNative {
    static {
        System.loadLibrary("xiaozhi");
    }

    /** Start the engine with the given config file path and HTTP config port. */
    public static native void start(String configPath, int httpPort);

    /** Request the engine to stop. */
    public static native void stop();

    /** Whether the engine thread is running. */
    public static native boolean isRunning();

    /**
     * Report a framework KeyEvent to the engine (key monitor on /status).
     * @param keyCode   KeyEvent.getKeyCode()
     * @param scanCode  KeyEvent.getScanCode() (raw kernel scancode)
     * @param action    KeyEvent action: 0=up, 1=down, 2=repeat
     * @param timeMs    KeyEvent event time (ms, monotonic)
     */
    public static native void reportKeyEvent(int keyCode, int scanCode, int action, long timeMs);

    /** Default HTTP config port. */
    public static final int DEFAULT_HTTP_PORT = 8080;
}
