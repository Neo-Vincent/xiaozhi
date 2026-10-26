#include "mcp_server.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

#include "log.h"

namespace xzcli {

// ---------------------------------------------------------------------------
// McpTool
// ---------------------------------------------------------------------------
void McpTool::AddParam(const std::string& name, const std::string& type,
                       const std::string& desc, bool required) {
    Param p;
    p.type = type;
    p.desc = desc;
    p.required = required;
    param_names_.push_back(name);
    params_.push_back(std::move(p));
    if (required) {
        required_.push_back(name);
    }
}

void McpTool::AddIntParam(const std::string& name, const std::string& desc, int min,
                          int max, bool required) {
    Param p;
    p.type = "integer";
    p.desc = desc;
    p.required = required;
    p.has_min = true;
    p.min = min;
    p.has_max = true;
    p.max = max;
    param_names_.push_back(name);
    params_.push_back(std::move(p));
    if (required) {
        required_.push_back(name);
    }
}

void McpTool::AddBoolParam(const std::string& name, const std::string& desc,
                           bool required) {
    AddParam(name, "boolean", desc, required);
}

void McpTool::AddEnumParam(const std::string& name, const std::string& desc,
                           std::vector<std::string> values, bool required) {
    Param p;
    p.type = "string";
    p.desc = desc;
    p.required = required;
    p.is_enum = true;
    p.enum_values = std::move(values);
    param_names_.push_back(name);
    params_.push_back(std::move(p));
    if (required) {
        required_.push_back(name);
    }
}

void McpTool::AddStringArrayParam(const std::string& name, const std::string& desc,
                                  bool required) {
    Param p;
    p.type = "array";
    p.desc = desc;
    p.required = required;
    p.is_string_array = true;
    param_names_.push_back(name);
    params_.push_back(std::move(p));
    if (required) {
        required_.push_back(name);
    }
}

void McpTool::AddStringOrArrayParam(const std::string& name, const std::string& desc,
                                    bool required) {
    Param p;
    p.type = "string";
    p.desc = desc;
    p.required = required;
    p.is_string_or_array = true;
    param_names_.push_back(name);
    params_.push_back(std::move(p));
    if (required) {
        required_.push_back(name);
    }
}

std::string McpTool::Validate(const std::map<std::string, McpArg>& args) const {
    for (size_t i = 0; i < params_.size(); i++) {
        const Param& p = params_[i];
        const std::string& name = param_names_[i];
        auto it = args.find(name);
        if (it == args.end()) {
            if (p.required) {
                return "missing required argument: " + name;
            }
            continue;
        }
        const McpArg& a = it->second;
        if (p.is_string_or_array) {
            const bool is_string = a.is_string;
            const bool is_string_array = a.is_array && a.is_string_array;
            if (!is_string && !is_string_array) {
                return "invalid type for argument " + name +
                       ": expected string or array of strings";
            }
        } else if (p.is_string_array) {
            if (!a.is_array || !a.is_string_array) {
                return "invalid type for argument " + name +
                       ": expected array of strings";
            }
        } else if (p.type == "string") {
            if (!a.is_string) {
                return "invalid type for argument " + name + ": expected string";
            }
            if (p.is_enum &&
                std::find(p.enum_values.begin(), p.enum_values.end(), a.str) ==
                    p.enum_values.end()) {
                return "invalid value for argument " + name + ": expected one of the enum";
            }
        } else if (p.type == "boolean") {
            if (!a.is_bool) {
                return "invalid type for argument " + name + ": expected boolean";
            }
        } else if (p.type == "integer" || p.type == "number") {
            if (!a.is_number) {
                return "invalid type for argument " + name + ": expected number";
            }
            if (p.type == "integer" && a.num != std::floor(a.num)) {
                return "invalid type for argument " + name + ": expected integer";
            }
            if (p.has_min && a.num < p.min) {
                return "argument " + name + " below minimum " + std::to_string(p.min);
            }
            if (p.has_max && a.num > p.max) {
                return "argument " + name + " above maximum " + std::to_string(p.max);
            }
        }
    }
    return "";
}

std::string McpTool::ToJson() const {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name_.c_str());
    cJSON_AddStringToObject(root, "description", description_.c_str());

    cJSON* schema = cJSON_CreateObject();
    cJSON_AddStringToObject(schema, "type", "object");
    cJSON* props = cJSON_CreateObject();
    for (size_t i = 0; i < params_.size(); i++) {
        cJSON* p = cJSON_CreateObject();
        if (params_[i].is_string_or_array) {
            cJSON_AddStringToObject(p, "description", params_[i].desc.c_str());
            cJSON* any = cJSON_CreateArray();
            cJSON* s = cJSON_CreateObject();
            cJSON_AddStringToObject(s, "type", "string");
            cJSON_AddItemToArray(any, s);
            cJSON* arr = cJSON_CreateObject();
            cJSON_AddStringToObject(arr, "type", "array");
            cJSON* items = cJSON_CreateObject();
            cJSON_AddStringToObject(items, "type", "string");
            cJSON_AddItemToObject(arr, "items", items);
            cJSON_AddItemToArray(any, arr);
            cJSON_AddItemToObject(p, "anyOf", any);
        } else {
            cJSON_AddStringToObject(p, "type", params_[i].type.c_str());
            cJSON_AddStringToObject(p, "description", params_[i].desc.c_str());
            if (params_[i].is_string_array) {
                cJSON* items = cJSON_CreateObject();
                cJSON_AddStringToObject(items, "type", "string");
                cJSON_AddItemToObject(p, "items", items);
            }
        }
        if (params_[i].is_enum) {
            cJSON* en = cJSON_CreateArray();
            for (const auto& v : params_[i].enum_values) {
                cJSON_AddItemToArray(en, cJSON_CreateString(v.c_str()));
            }
            cJSON_AddItemToObject(p, "enum", en);
        }
        if (params_[i].has_min) {
            cJSON_AddNumberToObject(p, "minimum", params_[i].min);
        }
        if (params_[i].has_max) {
            cJSON_AddNumberToObject(p, "maximum", params_[i].max);
        }
        cJSON_AddItemToObject(props, param_names_[i].c_str(), p);
    }
    cJSON_AddItemToObject(schema, "properties", props);
    if (!required_.empty()) {
        cJSON* req = cJSON_CreateArray();
        for (const auto& r : required_) {
            cJSON_AddItemToArray(req, cJSON_CreateString(r.c_str()));
        }
        cJSON_AddItemToObject(schema, "required", req);
    }
    cJSON_AddItemToObject(root, "inputSchema", schema);

    char* str = cJSON_PrintUnformatted(root);
    std::string out = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
    return out;
}

// ---------------------------------------------------------------------------
// McpServer
// ---------------------------------------------------------------------------
void McpServer::RegisterTool(McpTool* tool) {
    tools_.emplace_back(tool);
}

std::string McpServer::BuildToolsList(const std::string& cursor, bool with_user_tools,
                                      std::string* next_cursor) const {
    // Cap a page at 8 KB like xiaozhi-esp32's GetToolsList, so a client that
    // follows the upstream pagination contract is not handed an oversized page.
    const size_t kMaxPayload = 8000;
    std::string json = "[";
    bool found_cursor = cursor.empty();
    bool first = true;
    for (const auto& t : tools_) {
        if (!found_cursor) {
            if (t->name() == cursor) {
                found_cursor = true;  // include this tool (cursor = first of page)
            } else {
                continue;
            }
        }
        if (!with_user_tools && t->user_only()) {
            continue;
        }
        std::string item = t->ToJson();
        if (!first && json.size() + item.size() + 1 > kMaxPayload) {
            if (next_cursor) {
                *next_cursor = t->name();
            }
            break;
        }
        if (!first) {
            json += ",";
        }
        json += item;
        first = false;
    }
    json += "]";
    if (next_cursor && first) {
        next_cursor->clear();
    }
    return json;
}

void McpServer::SendJson(int id, const cJSON* result_obj, const cJSON* error_obj) {
    if (!on_reply_) {
        return;
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id", id);
    if (result_obj) {
        cJSON_AddItemToObject(root, "result", cJSON_Duplicate(result_obj, 1));
    }
    if (error_obj) {
        cJSON_AddItemToObject(root, "error", cJSON_Duplicate(error_obj, 1));
    }
    char* str = cJSON_PrintUnformatted(root);
    if (str) {
        on_reply_(str);
        cJSON_free(str);
    }
    cJSON_Delete(root);
}

void McpServer::SendResult(int id, const McpResult& result) {
    cJSON* res = cJSON_CreateObject();
    cJSON* content = cJSON_CreateArray();
    cJSON* text = cJSON_CreateObject();
    cJSON_AddStringToObject(text, "type", "text");
    cJSON_AddStringToObject(text, "text", result.text.c_str());
    cJSON_AddItemToArray(content, text);
    cJSON_AddItemToObject(res, "content", content);
    cJSON_AddBoolToObject(res, "isError", result.is_error);
    SendJson(id, res, nullptr);
    cJSON_Delete(res);
}

void McpServer::SendError(int id, int code, const std::string& message) {
    cJSON* err = cJSON_CreateObject();
    cJSON_AddNumberToObject(err, "code", code);
    cJSON_AddStringToObject(err, "message", message.c_str());
    SendJson(id, nullptr, err);
    cJSON_Delete(err);
}

void McpServer::HandleInitialize(const cJSON* payload) {
    const cJSON* id = cJSON_GetObjectItem(payload, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        return;
    }
    cJSON* res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "protocolVersion", "2024-11-05");
    cJSON* caps = cJSON_CreateObject();
    // capabilities.tools is an object (may carry "listChanged"); {} matches the
    // spec / xiaozhi-esp32 (a bare `true` is not spec-shaped).
    cJSON_AddItemToObject(caps, "tools", cJSON_CreateObject());
    cJSON_AddItemToObject(res, "capabilities", caps);
    cJSON* info = cJSON_CreateObject();
    cJSON_AddStringToObject(info, "name", server_name_.c_str());
    cJSON_AddStringToObject(info, "version", server_version_.c_str());
    cJSON_AddItemToObject(res, "serverInfo", info);
    SendJson(id->valueint, res, nullptr);
    cJSON_Delete(res);
}

void McpServer::HandleToolsList(const cJSON* payload) {
    const cJSON* id = cJSON_GetObjectItem(payload, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        return;
    }
    std::string cursor;
    bool with_user_tools = false;
    const cJSON* params = cJSON_GetObjectItem(payload, "params");
    if (cJSON_IsObject(params)) {
        const cJSON* c = cJSON_GetObjectItem(params, "cursor");
        if (cJSON_IsString(c)) {
            cursor = c->valuestring;
        }
        const cJSON* w = cJSON_GetObjectItem(params, "withUserTools");
        if (cJSON_IsBool(w)) {
            with_user_tools = cJSON_IsTrue(w);
        }
    }
    std::string next;
    std::string arr = BuildToolsList(cursor, with_user_tools, &next);
    cJSON* res = cJSON_CreateObject();
    cJSON* tools = cJSON_Parse(arr.c_str());
    cJSON_AddItemToObject(res, "tools", tools ? tools : cJSON_CreateArray());
    if (!next.empty()) {
        cJSON_AddStringToObject(res, "nextCursor", next.c_str());
    }
    SendJson(id->valueint, res, nullptr);
    cJSON_Delete(res);
}

void McpServer::HandleNotificationsList(const cJSON* payload) {
    const cJSON* id = cJSON_GetObjectItem(payload, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        return;
    }
    cJSON* res = cJSON_CreateObject();
    cJSON_AddItemToObject(res, "notifications", cJSON_CreateArray());
    SendJson(id->valueint, res, nullptr);
    cJSON_Delete(res);
}

McpServer::~McpServer() {
    StopAsyncWorker();
}

void McpServer::StopAsyncWorker() {
    bool do_join = false;
    {
        std::lock_guard<std::mutex> lock(async_mutex_);
        async_stop_ = true;
        async_cv_.notify_all();
        do_join = async_thread_.joinable();
    }
    if (do_join) {
        async_thread_.join();
    }
    std::lock_guard<std::mutex> lock(async_mutex_);
    async_stop_ = false;
    async_thread_ = std::thread();
    async_queue_.clear();
}

void McpServer::EnqueueAsync(int id, McpTool* tool, std::map<std::string, McpArg> args) {
    std::lock_guard<std::mutex> lock(async_mutex_);
    if (async_stop_) {
        return;
    }
    if (!async_thread_.joinable()) {
        async_stop_ = false;
        async_thread_ = std::thread(&McpServer::AsyncWorkerLoop, this);
    }
    async_queue_.push_back(AsyncJob{id, tool, std::move(args)});
    async_cv_.notify_one();
}

void McpServer::AsyncWorkerLoop() {
    while (true) {
        AsyncJob job;
        {
            std::unique_lock<std::mutex> lock(async_mutex_);
            async_cv_.wait(lock, [this] { return async_stop_ || !async_queue_.empty(); });
            if (async_stop_) {
                break;
            }
            job = std::move(async_queue_.front());
            async_queue_.pop_front();
        }
        // A long-running tool executes here, never on the event loop / HTTP
        // thread. It may take seconds (BT scan, music open) or ~12 s (AEC
        // calibration) without freezing the device.
        McpResult result = job.tool->Call(job.args);
        SendResult(job.id, result);
    }
}

void McpServer::HandleToolsCall(const cJSON* payload) {
    const cJSON* id = cJSON_GetObjectItem(payload, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        return;
    }
    const cJSON* params = cJSON_GetObjectItem(payload, "params");
    const cJSON* name = params ? cJSON_GetObjectItem(params, "name") : nullptr;
    if (name == nullptr || !cJSON_IsString(name)) {
        SendError(id->valueint, -32602, "missing tool name");
        return;
    }

    McpTool* tool = nullptr;
    for (const auto& t : tools_) {
        if (t->name() == name->valuestring) {
            tool = t.get();
            break;
        }
    }
    if (tool == nullptr) {
        SendError(id->valueint, -32602, "unknown tool: " + std::string(name->valuestring));
        return;
    }

    std::map<std::string, McpArg> args;
    const cJSON* arguments = params ? cJSON_GetObjectItem(params, "arguments") : nullptr;
    if (cJSON_IsObject(arguments)) {
        const cJSON* a = arguments->child;
        while (a != nullptr) {
            McpArg arg;
            if (cJSON_IsString(a)) {
                arg.is_string = true;
                arg.str = a->valuestring;
            } else if (cJSON_IsNumber(a)) {
                arg.is_number = true;
                arg.num = a->valuedouble;
            } else if (cJSON_IsBool(a)) {
                arg.is_bool = true;
                arg.boolean = cJSON_IsTrue(a);
            } else if (cJSON_IsArray(a)) {
                // String arrays are decoded element-wise so tools can consume
                // them directly (e.g. a music playlist).
                arg.is_array = true;
                arg.is_string_array = true;
                for (const cJSON* e = a->child; e != nullptr; e = e->next) {
                    if (cJSON_IsString(e)) {
                        arg.strings.push_back(e->valuestring);
                    } else {
                        arg.is_string_array = false;
                        break;
                    }
                }
            } else {
                // Nested object: serialize compactly.
                char* s = cJSON_PrintUnformatted(a);
                arg.is_string = true;
                arg.str = s ? s : "";
                if (s) cJSON_free(s);
            }
            args[a->string] = arg;
            a = a->next;
        }
    }

    // Schema validation (missing / wrong type / out of range / bad enum).
    std::string verr = tool->Validate(args);
    if (!verr.empty()) {
        SendError(id->valueint, -32602, verr);
        return;
    }

    if (tool->async()) {
        // Run on the async worker so the event loop / HTTP thread never blocks
        // for a potentially long tool call; the reply is sent when it finishes.
        EnqueueAsync(id->valueint, tool, std::move(args));
        return;
    }

    McpResult result = tool->Call(args);
    XZ_LOGI("[mcp] tools/call %s -> %s", name->valuestring,
            result.is_error ? result.text.c_str() : "ok");
    SendResult(id->valueint, result);
}

void McpServer::HandleMessage(const cJSON* payload) {
    if (payload == nullptr) {
        return;
    }
    const cJSON* jr = cJSON_GetObjectItem(payload, "jsonrpc");
    if (jr != nullptr && (!cJSON_IsString(jr) || std::strcmp(jr->valuestring, "2.0") != 0)) {
        return;  // not JSON-RPC 2.0
    }
    const cJSON* method = cJSON_GetObjectItem(payload, "method");
    if (method == nullptr || !cJSON_IsString(method)) {
        // Notifications have no id; ignore non-method frames.
        return;
    }
    std::string m = method->valuestring;
    if (m == "initialize") {
        HandleInitialize(payload);
    } else if (m == "tools/list") {
        HandleToolsList(payload);
    } else if (m == "tools/call") {
        HandleToolsCall(payload);
    } else if (m == "notifications/list") {
        HandleNotificationsList(payload);
    } else {
        const cJSON* id = cJSON_GetObjectItem(payload, "id");
        if (cJSON_IsNumber(id)) {
            SendError(id->valueint, -32601, "method not supported: " + m);
        }
    }
}

}  // namespace xzcli
