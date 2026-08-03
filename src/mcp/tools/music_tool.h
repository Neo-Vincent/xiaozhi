#ifndef XIAOZHI_CLI_MUSIC_TOOL_H
#define XIAOZHI_CLI_MUSIC_TOOL_H

#include "mcp/media_player.h"
#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the music.* MCP tools on a McpServer. The media player is injected
// (dependency injection) so the MCP module stays decoupled from the core.
class MusicTools {
public:
    // player is borrowed; must outlive the server that holds these tools.
    explicit MusicTools(IMediaPlayer* player);

    void Register(McpServer& server);

private:
    McpTool* MakePlayTool();
    McpTool* MakeVolumeTool();
    McpTool* MakeStatusTool();

    IMediaPlayer* player_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MUSIC_TOOL_H
