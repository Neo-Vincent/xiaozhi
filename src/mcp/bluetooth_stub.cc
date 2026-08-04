#include "bluetooth.h"

#include <memory>

namespace xzcli {

// Stub controller used on non-Android builds (Linux CLI / debug binaries).
// Reports "not available" so the MCP tools degrade gracefully instead of
// crashing when there is no Bluetooth stack.
class StubBluetooth : public IBluetooth {
public:
    bool Available() const override { return false; }
    bool IsEnabled() const override { return false; }
    bool Enable() override { return false; }
    bool Disable() override { return false; }
    bool SetDiscoverable(int) override { return false; }
    std::string StatusJson() const override { return "{\"available\":false}"; }
    std::string ScanJson(int) override { return "{\"available\":false,\"devices\":[]}"; }
    std::string Pair(const std::string&) override { return "无蓝牙"; }
    std::string Unpair(const std::string&) override { return "无蓝牙"; }
    std::string Disconnect(const std::string&) override { return "无蓝牙"; }
};

std::unique_ptr<IBluetooth> CreateStubBluetoothController() {
    return std::make_unique<StubBluetooth>();
}

}  // namespace xzcli
