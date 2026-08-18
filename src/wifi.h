#ifndef XIAOZHI_CLI_WIFI_H
#define XIAOZHI_CLI_WIFI_H

#include <memory>
#include <string>

namespace xzcli {

// WiFi controller interface (dependency-injected, mirrors IBluetooth). The
// Android APK build links the JNI bridge (real WifiManager via Java
// WifiBridge); host/CLI builds get a stub that reports "not available".
//
// Provisioning mode (no WiFi connection): EnableAp() turns the radio into an
// OPEN access point so the phone can reach the local HTTP config page and send
// the target network credentials; StartConnect() then switches to STA client
// mode via WifiManager.addNetwork + enableNetwork (no root on Android 5.1).
class IWifi {
public:
    virtual ~IWifi() = default;

    // True when this build has a working WiFi controller.
    virtual bool Available() const = 0;

    // Provisioning AP mode: turn the WiFi radio into an OPEN access point
    // (no password) with the given SSID, so the phone can reach the HTTP
    // config page and enter the target network credentials. Returns false on
    // failure.
    virtual bool EnableAp(const std::string& ssid) = 0;
    virtual bool DisableAp() = 0;
    virtual bool IsApEnabled() const = 0;

    // The provisioning AP's own IP (default 192.168.43.1), shown on the config
    // page so the phone knows which address to visit.
    virtual std::string ApIp() const = 0;

    // True when the system has at least one saved/configured WiFi network.
    // Used to auto-enter provisioning mode only when there is nothing to
    // connect to.
    virtual bool HasConfiguredNetworks() const = 0;

    // Start (async) connecting to the given network. Returns an empty string
    // on success (the attempt runs on a background thread); the web UI polls
    // StatusJson() until connected. Returns an error string on immediate
    // failure.
    virtual std::string StartConnect(const std::string& ssid,
                                     const std::string& password,
                                     bool hidden) = 0;

    // Full status as JSON for GET /api/wifi/status:
    //   {"available":true,"wifi_enabled":true,"connected":false,"ssid":"",
    //    "ip":"","ap_enabled":true,"ap_ip":"192.168.43.1","configured":0,
    //    "connecting":false,"connect_error":""}
    virtual std::string StatusJson() const = 0;

    // Scan nearby networks (2.4 GHz): {"networks":[...]}.
    virtual std::string ScanJson(int timeout_ms) = 0;
};

// Factory: JNI (Android) or stub (host/CLI). Ownership transfers to the caller.
std::unique_ptr<IWifi> CreateWifiController();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WIFI_H
