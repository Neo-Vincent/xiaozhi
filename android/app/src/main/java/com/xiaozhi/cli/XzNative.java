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

    /** Default HTTP config port. */
    public static final int DEFAULT_HTTP_PORT = 8080;
}
