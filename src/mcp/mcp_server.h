#ifndef XIAOZHI_CLI_MCP_SERVER_H
#define XIAOZHI_CLI_MCP_SERVER_H

// MCP (Model Context Protocol) framework.
//
// This module is intentionally decoupled from the xiaozhi core:
//   - It speaks JSON-RPC 2.0 over whatever transport the app provides.
//   - Tools are registered as independent objects (see McpTool).
//   - Tools access device capabilities through injected interfaces, not by
//     reaching into the core.
//
// The app wires it up:
//   mcp_server.HandleMessage(json)  // parse + dispatch incoming MCP message
//   mcp_server.OnReply(cb)          // app sends the reply back to the server
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "cJSON.h"

namespace xzcli {

// Argument value in a tools/call request.
struct McpArg {
    bool is_string = false;
    bool is_number = false;
    std::string str;
    double num = 0;
};

// Result of a tool call. Text is returned to the AI as the tool result.
struct McpResult {
    bool is_error = false;
    std::string text;
};

// A single MCP tool.
class McpTool {
public:
    using Callback = std::function<McpResult(const std::map<std::string, McpArg>&)>;

    McpTool(std::string name, std::string description)
        : name_(std::move(name)), description_(std::move(description)) {}

    const std::string& name() const { return name_; }
    const std::string& description() const { return description_; }

    // inputSchema fields: name -> {type, description}.
    void AddParam(const std::string& name, const std::string& type,
                  const std::string& desc, bool required = true);

    void SetCallback(Callback cb) { callback_ = std::move(cb); }

    McpResult Call(const std::map<std::string, McpArg>& args) {
        return callback_ ? callback_(args) : McpResult{true, "no callback"};
    }

    // tools/list JSON object for this tool.
    std::string ToJson() const;

private:
    struct Param {
        std::string type;
        std::string desc;
        bool required;
    };
    std::string name_;
    std::string description_;
    std::vector<Param> params_;
    std::vector<std::string> param_names_;
    std::vector<std::string> required_;
    Callback callback_;
};

// JSON-RPC 2.0 MCP server.
class McpServer {
public:
    McpServer() = default;

    // Register a tool (takes ownership).
    void RegisterTool(McpTool* tool);

    // Handle an incoming MCP message (the "payload" of a {"type":"mcp"} frame).
    // Replies are produced via on_reply_.
    void HandleMessage(const cJSON* payload);

    // Called by the app to register a reply callback.
    void OnReply(std::function<void(const std::string& reply_json)> cb) {
        on_reply_ = std::move(cb);
    }

    // Send a tool result (used internally by tools via the server).
    void SendResult(int id, const McpResult& result);
    void SendError(int id, const std::string& message);

    // Serialize tools/list result.
    std::string BuildToolsList() const;

private:
    void HandleInitialize(const cJSON* payload);
    void HandleToolsList(const cJSON* payload);
    void HandleToolsCall(const cJSON* payload);
    void HandleNotificationsList(const cJSON* payload);
    void SendJson(int id, const cJSON* result_obj, const cJSON* error_obj);

    std::vector<std::unique_ptr<McpTool>> tools_;
    std::function<void(const std::string&)> on_reply_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MCP_SERVER_H
