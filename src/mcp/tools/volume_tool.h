#ifndef XIAOZHI_CLI_VOLUME_TOOL_H
#define XIAOZHI_CLI_VOLUME_TOOL_H

#include "audio_io.h"
#include "mcp/mcp_server.h"
#include "volume.h"

namespace xzcli {

// Registers the volume.* MCP tools on a McpServer. The volume backends are
// injected (dependency injection) so the MCP module stays decoupled from the
// core. When a system-volume controller is available (Android APK) it drives
// the actual system volume; otherwise it falls back to the AudioIO software
// playback volume. Both are measured in percent (0-100).
class VolumeTools {
public:
    // sys_volume and audio are borrowed; must outlive the server.
    VolumeTools(IVolumeController* sys_volume, AudioIO* audio);

    void Register(McpServer& server);

private:
    McpTool* MakeSetTool();
    McpTool* MakeGetTool();

    IVolumeController* sys_volume_;
    AudioIO* audio_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VOLUME_TOOL_H
