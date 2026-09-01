#include "mcp_server.h"

#include <sstream>

#include "log.h"

namespace xzcli {

// ---------------------------------------------------------------------------
// McpTool
// ---------------------------------------------------------------------------
void McpTool::AddParam(const std::string& name, const std::string& type,
                       const std::string& desc, bool required) {
    param_names_.push_back(name);
    params_.push_back({type, desc, required});
    if (required) {
        required_.push_back(name);
    }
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
        cJSON_AddStringToObject(p, "type", params_[i].type.c_str());
        cJSON_AddStringToObject(p, "description", params_[i].desc.c_str());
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

std::string McpServer::BuildToolsList() const {
    cJSON* arr = cJSON_CreateArray();
    for (const auto& t : tools_) {
        cJSON* item = cJSON_Parse(t->ToJson().c_str());
        if (item) {
            cJSON_AddItemToArray(arr, item);
        }
    }
    char* str = cJSON_PrintUnformatted(arr);
    std::string out = str ? str : "[]";
    if (str) cJSON_free(str);
    cJSON_Delete(arr);
    return out;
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

void McpServer::SendError(int id, const std::string& message) {
    cJSON* err = cJSON_CreateObject();
    cJSON_AddNumberToObject(err, "code", -32000);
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
    cJSON_AddBoolToObject(caps, "tools", true);
    cJSON_AddItemToObject(res, "capabilities", caps);
    SendJson(id->valueint, res, nullptr);
    cJSON_Delete(res);
}

void McpServer::HandleToolsList(const cJSON* payload) {
    const cJSON* id = cJSON_GetObjectItem(payload, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        return;
    }
    cJSON* res = cJSON_CreateObject();
    cJSON* tools = cJSON_Parse(BuildToolsList().c_str());
    cJSON_AddItemToObject(res, "tools", tools ? tools : cJSON_CreateArray());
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
        SendError(id->valueint, "missing tool name");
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
        SendError(id->valueint, "unknown tool: " + std::string(name->valuestring));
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
            } else if (cJSON_IsTrue(a)) {
                arg.is_string = true;
                arg.str = "true";
            } else if (cJSON_IsFalse(a)) {
                arg.is_string = true;
                arg.str = "false";
            } else {
                // Nested object/array: serialize compactly.
                char* s = cJSON_PrintUnformatted(a);
                arg.is_string = true;
                arg.str = s ? s : "";
                if (s) cJSON_free(s);
            }
            args[a->string] = arg;
            a = a->next;
        }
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
            SendError(id->valueint, "method not supported: " + m);
        }
    }
}

}  // namespace xzcli
