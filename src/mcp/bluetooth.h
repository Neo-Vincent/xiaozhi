#ifndef XIAOZHI_CLI_MCP_BLUETOOTH_H
#define XIAOZHI_CLI_MCP_BLUETOOTH_H

#include <memory>
#include <string>

namespace xzcli {

// Bluetooth controller interface. MCP tools depend only on this interface; the
// concrete implementation is provided by the app (dependency injection).
//
//   - Android APK : JniBluetoothController, a JNI bridge to BluetoothBridge
//                   (Java) which talks to BluetoothAdapter / BluetoothDevice.
//   - CLI / Linux : a stub that reports "not available" (no BT stack).
class IBluetooth {
public:
    virtual ~IBluetooth() = default;

    // True when this build has a working Bluetooth controller.
    virtual bool Available() const = 0;

    // Adapter power.
    virtual bool IsEnabled() const = 0;
    virtual bool Enable() = 0;
    virtual bool Disable() = 0;

    // Make the adapter discoverable for `timeout_seconds` (0 = never expires,
    // negative = use the system default). Returns false on failure.
    virtual bool SetDiscoverable(int timeout_seconds) = 0;

    // Adapter + bonded/connected devices, as a JSON object:
    //   {"enabled":true,"state":"ON","name":"...","address":"...",
    //    "discoverable":true,"bonded":[{"name":"..","address":".."}],
    //    "connected":[{"name":"..","address":".."}]}
    virtual std::string StatusJson() const = 0;

    // Run an inquiry for `timeout_ms` and return found devices as a JSON array:
    //   {"devices":[{"name":"..","address":"..","rssi":-68,"bonded":false}]}
    virtual std::string ScanJson(int timeout_ms) = 0;

    // Initiate pairing with a device. Returns a human-readable result.
    virtual std::string Pair(const std::string& mac) = 0;

    // Forget a bonded device. Returns a human-readable result.
    virtual std::string Unpair(const std::string& mac) = 0;

    // Disconnect the ACL link to a device. Returns a human-readable result.
    virtual std::string Disconnect(const std::string& mac) = 0;
};

// Factory: JNI (Android) or stub (host/CLI). Ownership transfers to the caller.
std::unique_ptr<IBluetooth> CreateBluetoothController();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MCP_BLUETOOTH_H
