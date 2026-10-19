#ifndef XIAOZHI_CLI_VERSION_H
#define XIAOZHI_CLI_VERSION_H

namespace xzcli {

// Firmware identity reported in the MCP `initialize` serverInfo and the
// `self.get_device_status` / `self.get_system_info` tools. Bump manually; the
// build has no generated version header.
constexpr const char* kFirmwareName = "xiaozhi-cli";
constexpr const char* kFirmwareVersion = "1.1.0";

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VERSION_H
