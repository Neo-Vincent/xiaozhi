#ifndef XIAOZHI_CLI_VOLUME_TOOL_H
#define XIAOZHI_CLI_VOLUME_TOOL_H

#include <functional>

#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the self.audio_speaker.* MCP tools on a McpServer. The volume
// backend is injected via callbacks (dependency injection) so the MCP module
// stays decoupled from the core: the app wires them to the effective playback
// volume (Android system volume on the APK, AudioIO software volume on the
// host) and its own mute bookkeeping. Both are measured in percent (0-100).
class VolumeTools {
public:
    using IntGetter = std::function<int()>;
    using IntSetter = std::function<void(int)>;
    using BoolGetter = std::function<bool()>;
    using BoolSetter = std::function<void(bool)>;

    VolumeTools(IntGetter get_volume, IntSetter set_volume, BoolGetter get_mute,
                BoolSetter set_mute)
        : get_volume_(std::move(get_volume)),
          set_volume_(std::move(set_volume)),
          get_mute_(std::move(get_mute)),
          set_mute_(std::move(set_mute)) {}

    void Register(McpServer& server);

private:
    IntGetter get_volume_;
    IntSetter set_volume_;
    BoolGetter get_mute_;
    BoolSetter set_mute_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VOLUME_TOOL_H
