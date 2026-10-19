#ifndef XIAOZHI_CLI_MCP_TOOL_ARGS_H
#define XIAOZHI_CLI_MCP_TOOL_ARGS_H

// Small helpers shared by the MCP tool implementations to read a tool
// argument with a default when it is absent or of the wrong type. Schema
// validation (McpTool::Validate) has already rejected malformed arguments, so
// these are mostly for optional parameters and safe fallbacks.
#include <map>
#include <string>

#include "mcp/mcp_server.h"

namespace xzcli {

inline std::string ArgStr(const std::map<std::string, McpArg>& args, const char* key,
                          const std::string& def = "") {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_string) {
        return it->second.str;
    }
    return def;
}

inline int ArgInt(const std::map<std::string, McpArg>& args, const char* key, int def) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_number) {
        return static_cast<int>(it->second.num);
    }
    return def;
}

inline bool ArgBool(const std::map<std::string, McpArg>& args, const char* key, bool def) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_bool) {
        return it->second.boolean;
    }
    return def;
}

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MCP_TOOL_ARGS_H
