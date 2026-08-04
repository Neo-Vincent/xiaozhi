#ifndef XIAOZHI_CLI_BLUETOOTH_TOOL_H
#define XIAOZHI_CLI_BLUETOOTH_TOOL_H

#include "mcp/bluetooth.h"
#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the bt.* MCP tools on a McpServer. The controller is injected
// (dependency injection) so the MCP module stays decoupled from the core.
class BluetoothTools {
public:
    // controller is borrowed; must outlive the server that holds these tools.
    explicit BluetoothTools(IBluetooth* bt);

    void Register(McpServer& server);

private:
    IBluetooth* bt_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_BLUETOOTH_TOOL_H
