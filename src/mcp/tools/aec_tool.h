#ifndef XIAOZHI_CLI_AEC_TOOL_H
#define XIAOZHI_CLI_AEC_TOOL_H

#include <functional>
#include <string>

#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the aec.calibrate MCP tool. The calibration itself runs in the
// application (it owns the audio backend); this tool just invokes it via an
// injected callback and returns the measured echo-path delay.
class AecTools {
public:
    // run_calib runs a calibration and returns the measured delay in ms (>= 0)
    // or -1 on failure; it sets *error on failure.
    explicit AecTools(std::function<int(std::string* error)> run_calib)
        : run_calib_(std::move(run_calib)) {}

    void Register(McpServer& server);

private:
    std::function<int(std::string* error)> run_calib_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AEC_TOOL_H
