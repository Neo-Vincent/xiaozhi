#ifndef XIAOZHI_CLI_VOLUME_TOOL_H
#define XIAOZHI_CLI_VOLUME_TOOL_H

#include "audio_io.h"
#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the volume.* MCP tools on a McpServer. The audio output device is
// injected (dependency injection) so the MCP module stays decoupled from the
// core. Controls the speaker playback volume (0-100).
class VolumeTools {
public:
    // audio is borrowed; must outlive the server that holds these tools.
    explicit VolumeTools(AudioIO* audio);

    void Register(McpServer& server);

private:
    McpTool* MakeSetTool();
    McpTool* MakeGetTool();

    AudioIO* audio_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VOLUME_TOOL_H
