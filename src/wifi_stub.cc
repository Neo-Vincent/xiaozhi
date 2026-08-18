#include "wifi.h"

#include <memory>

namespace xzcli {

// Stub controller used on non-Android builds (Linux CLI / debug binaries).
// Reports "not available" so the web UI / MCP tools degrade gracefully instead
// of crashing when there is no WiFi stack.
class StubWifi : public IWifi {
public:
    bool Available() const override { return false; }
    bool EnableAp(const std::string&) override { return false; }
    bool DisableAp() override { return false; }
    bool IsApEnabled() const override { return false; }
    std::string ApIp() const override { return ""; }
    bool HasConfiguredNetworks() const override { return false; }
    std::string StartConnect(const std::string&, const std::string&, bool) override {
        return "当前环境无 WiFi（非 Android APK）";
    }
    std::string StatusJson() const override { return "{\"available\":false}"; }
    std::string ScanJson(int) override { return "{\"available\":false,\"networks\":[]}"; }
};

std::unique_ptr<IWifi> CreateStubWifiController() {
    return std::make_unique<StubWifi>();
}

}  // namespace xzcli
