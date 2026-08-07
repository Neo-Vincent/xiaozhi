#include "config_server.h"

#include <sstream>

#include "cJSON.h"

namespace xzcli {

ConfigServer::ConfigServer(const std::string& config_path, Config& cfg)
    : config_path_(config_path), cfg_(cfg) {}

void ConfigServer::OnConfigSaved(std::function<void(const Config&)> cb) {
    on_config_saved_ = std::move(cb);
}

void ConfigServer::SetStatusProvider(
    std::function<void(std::string&, std::string&, std::string&)> cb) {
    status_provider_ = std::move(cb);
}

void ConfigServer::SetChatSender(std::function<bool(const std::string&)> cb) {
    chat_sender_ = std::move(cb);
}

void ConfigServer::SetChatHistoryProvider(
    std::function<std::vector<std::array<std::string, 3>>()> cb) {
    chat_history_provider_ = std::move(cb);
}

void ConfigServer::SetMusicStatusProvider(std::function<std::string()> cb) {
    music_status_provider_ = std::move(cb);
}

void ConfigServer::SetInputStatusProvider(std::function<void(bool&, int&)> cb) {
    input_status_provider_ = std::move(cb);
}

void ConfigServer::Attach(HttpServer& server) {
    server.OnGet("/", [this](const HttpRequest& req, HttpResponse& res) {
        HandleIndex(req, res);
    });
    server.OnGet("/config", [this](const HttpRequest& req, HttpResponse& res) {
        HandleGetConfig(req, res);
    });
    server.OnPost("/config", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostConfig(req, res);
    });
    server.OnGet("/status", [this](const HttpRequest& req, HttpResponse& res) {
        HandleStatus(req, res);
    });
    server.OnGet("/chat", [this](const HttpRequest& req, HttpResponse& res) {
        HandleChat(req, res);
    });
    server.OnGet("/log", [this](const HttpRequest& req, HttpResponse& res) {
        HandleLog(req, res);
    });
    server.OnGet("/api/log", [this](const HttpRequest& req, HttpResponse& res) {
        HandleApiLog(req, res);
    });
    server.OnPost("/api/log/clear", [this](const HttpRequest& req, HttpResponse& res) {
        HandleClearLog(req, res);
    });
    server.OnPost("/api/chat", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostChat(req, res);
    });
    server.OnGet("/api/chat", [this](const HttpRequest& req, HttpResponse& res) {
        HandleGetChatHistory(req, res);
    });
    server.OnGet("/api/status", [this](const HttpRequest& req, HttpResponse& res) {
        (void)req;
        std::string conn_state, session_id, detail;
        if (status_provider_) {
            status_provider_(conn_state, session_id, detail);
        }
        bool vad_speaking = false;
        int mic_level = 0;
        if (input_status_provider_) {
            input_status_provider_(vad_speaking, mic_level);
        }
        SystemInfo sys = system_monitor_.Sample();
        std::string music_status;
        if (music_status_provider_) {
            music_status = music_status_provider_();
        }
        std::string key_status;
        if (key_monitor_provider_) {
            key_status = key_monitor_provider_();
        }
        cJSON* root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "server_url", cfg_.server_url.c_str());
        cJSON_AddStringToObject(root, "connection", conn_state.c_str());
        cJSON_AddStringToObject(root, "session_id", session_id.c_str());
        cJSON_AddStringToObject(root, "device_id", cfg_.device_id.c_str());
        cJSON_AddStringToObject(root, "client_id", cfg_.client_id.c_str());
        cJSON_AddStringToObject(root, "wake_word", cfg_.wake_word.c_str());
        cJSON_AddNumberToObject(root, "protocol_version", cfg_.protocol_version);
        cJSON_AddStringToObject(root, "music", music_status.c_str());
        cJSON_AddStringToObject(root, "detail", detail.c_str());
        cJSON_AddBoolToObject(root, "vad_speaking", vad_speaking);
        cJSON_AddNumberToObject(root, "mic_level", mic_level);
        cJSON_AddNumberToObject(root, "cpu_percent", sys.cpu_percent);
        cJSON_AddNumberToObject(root, "mem_used_mb", sys.mem_used_mb);
        cJSON_AddNumberToObject(root, "mem_total_mb", sys.mem_total_mb);
        cJSON_AddNumberToObject(root, "uptime_seconds", sys.uptime_seconds);
        cJSON_AddNumberToObject(root, "volume", CurrentVolume());
        cJSON_AddNumberToObject(root, "aec_render_delay_ms", cfg_.aec_render_delay_ms);
        cJSON_AddStringToObject(root, "model", sys.model.c_str());
        if (!key_status.empty()) {
            cJSON* keys = cJSON_Parse(key_status.c_str());
            if (keys) {
                cJSON_AddItemToObject(root, "keys", keys);
            }
        }
        char* str = cJSON_Print(root);
        res.content_type = "application/json";
        res.body = str ? str : "{}";
        if (str) cJSON_free(str);
        cJSON_Delete(root);
    });
    server.OnGet("/api/volume", [this](const HttpRequest& req, HttpResponse& res) {
        HandleGetVolume(req, res);
    });
    server.OnPost("/api/volume", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostVolume(req, res);
    });
    server.OnPost("/api/aec/calibrate", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostAecCalib(req, res);
    });
    server.OnGet("/api/led", [this](const HttpRequest& req, HttpResponse& res) {
        HandleGetLed(req, res);
    });
    server.OnPost("/api/led", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostLed(req, res);
    });
}

void ConfigServer::HandleIndex(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
         << "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
         << "<title>xiaozhi-cli 配置</title>"
         << "<style>body{font-family:sans-serif;max-width:560px;margin:24px auto;"
            "padding:0 16px;color:#222}label{display:block;margin:10px 0 4px;font-weight:bold}"
            "input[type=text],input[type=password]{width:100%;padding:8px;box-sizing:border-box}"
            ".row{display:flex;gap:12px}.row>div{flex:1}"
            "button{margin-top:16px;padding:10px 18px;font-size:16px;cursor:pointer}"
            ".hint{color:#888;font-size:12px;margin-top:2px}"
            "#saved{color:#0a0;display:none;margin-top:12px;font-weight:bold}</style>"
         << "</head><body>"
         << "<h2>xiaozhi-cli 配置</h2>"
         << "<form method=\"POST\" action=\"/config\" onsubmit=\"return save(event)\">";

    auto field = [&](const char* name, const std::string& label, const std::string& value,
                     const char* hint, bool password = false) {
        html << "<label for=\"" << name << "\">" << label << "</label>";
        html << "<input type=\"" << (password ? "password" : "text") << "\" id=\"" << name
             << "\" name=\"" << name << "\" value=\"" << HtmlEscape(value) << "\"";
        if (password && !value.empty()) {
            html << " autocomplete=\"off\"";
        }
        html << ">";
        if (hint) {
            html << "<div class=\"hint\">" << hint << "</div>";
        }
    };

    field("server_url", "服务器地址 (WebSocket URL)", cfg_.server_url,
          "例如 wss://api.xiaozhi.me/ 或 ws://192.168.1.100:8000/");
    field("token", "访问令牌 (Token)", cfg_.token, "留空表示无令牌", true);
    field("device_id", "设备 ID", cfg_.device_id, "服务器用于标识设备（如 MAC）");
    field("client_id", "客户端 ID (UUID)", cfg_.client_id, "绑定激活用的客户端标识");
    field("wake_word", "唤醒词", cfg_.wake_word, "如：你好小智");
    field("prompt_dir", "提示音目录（可选）", cfg_.prompt_dir,
          "含 wake.wav（在的）/ connecting.wav（网络正在连接），留空禁用");

    html << "<div class=\"row\">"
         << "<div>";
    html << "<label for=\"protocol_version\">协议版本</label>"
         << "<select id=\"protocol_version\" name=\"protocol_version\">"
         << "<option value=\"1\"" << (cfg_.protocol_version == 1 ? " selected" : "") << ">v1</option>"
         << "<option value=\"2\"" << (cfg_.protocol_version == 2 ? " selected" : "") << ">v2</option>"
         << "<option value=\"3\"" << (cfg_.protocol_version == 3 ? " selected" : "") << ">v3</option>"
         << "</select></div><div>";
    html << "<label for=\"frame_duration_ms\">帧长 (ms)</label>"
         << "<input type=\"text\" id=\"frame_duration_ms\" name=\"frame_duration_ms\" value=\""
         << cfg_.frame_duration_ms << "\">"
         << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label><input type=\"checkbox\" name=\"use_aec\""
         << (cfg_.use_aec ? " checked" : "") << "> 启用回声抑制 (AEC)</label>";
    html << "<br><small class=\"hint\">音乐播放时唤醒需开启（音乐回声被 AEC 消除，唤醒词门控省 CPU）；关闭则音乐期唤醒词常开、占用更高 CPU</small>";
    html << "</div><div>";
    html << "<label><input type=\"checkbox\" name=\"use_ns\""
         << (cfg_.use_ns ? " checked" : "") << "> 启用噪声抑制 (NS，不开AEC)</label>";
    html << "</div></div><div class=\"row\"><div>";
    html << "<label><input type=\"checkbox\" name=\"use_audio\""
         << (cfg_.use_audio ? " checked" : "") << "> 启用音频</label>";
    html << "</div></div>";

    html << "<button type=\"submit\">保存</button>"
         << "<div id=\"saved\">已保存</div>"
         << "<div class=\"hint\" style=\"margin-top:16px\"><a href=\"/status\">状态</a> | "
            "<a href=\"/log\">日志</a></div>"
         << "</form>"
         << "<script>function save(e){e.preventDefault();const f=new FormData(e.target);"
            "fetch('/config',{method:'POST',body:new URLSearchParams(f)}).then(r=>r.json()).then("
            "j=>{if(j.ok){const d=document.getElementById('saved');d.style.display='block';"
            "setTimeout(()=>d.style.display='none',2000);}else{alert(j.error||'保存失败');}});"
            "return false;}</script>"
         << "</body></html>";
    res.content_type = "text/html; charset=utf-8";
    res.body = html.str();
}

void ConfigServer::HandleGetConfig(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "server_url", cfg_.server_url.c_str());
    cJSON_AddStringToObject(root, "token", cfg_.token.c_str());
    cJSON_AddStringToObject(root, "device_id", cfg_.device_id.c_str());
    cJSON_AddStringToObject(root, "client_id", cfg_.client_id.c_str());
    cJSON_AddStringToObject(root, "wake_word", cfg_.wake_word.c_str());
    cJSON_AddStringToObject(root, "prompt_dir", cfg_.prompt_dir.c_str());
    cJSON_AddNumberToObject(root, "protocol_version", cfg_.protocol_version);
    cJSON_AddNumberToObject(root, "sample_rate", cfg_.sample_rate);
    cJSON_AddNumberToObject(root, "frame_duration_ms", cfg_.frame_duration_ms);
    cJSON_AddBoolToObject(root, "use_aec", cfg_.use_aec);
    cJSON_AddBoolToObject(root, "use_ns", cfg_.use_ns);
    cJSON_AddBoolToObject(root, "use_audio", cfg_.use_audio);
    char* str = cJSON_Print(root);
    res.content_type = "application/json";
    res.body = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandlePostConfig(const HttpRequest& req, HttpResponse& res) {
    auto set_str = [&](const char* key) {
        auto it = req.form.find(key);
        if (it != req.form.end()) {
            return it->second;
        }
        return std::string();
    };

    std::string server_url = set_str("server_url");
    if (!server_url.empty()) {
        // Basic validation: must start with ws:// or wss://
        if (server_url.rfind("ws://", 0) != 0 && server_url.rfind("wss://", 0) != 0) {
            res.status = 400;
            res.content_type = "application/json";
            res.body = "{\"ok\":false,\"error\":\"server_url 必须以 ws:// 或 wss:// 开头\"}";
            return;
        }
        cfg_.server_url = server_url;
    }
    std::string token = set_str("token");
    if (req.form.count("token")) cfg_.token = token;
    std::string device_id = set_str("device_id");
    if (!device_id.empty()) cfg_.device_id = device_id;
    std::string client_id = set_str("client_id");
    if (!client_id.empty()) cfg_.client_id = client_id;
    std::string ww = set_str("wake_word");
    if (!ww.empty()) cfg_.wake_word = ww;
    if (req.form.count("prompt_dir")) {
        cfg_.prompt_dir = set_str("prompt_dir");
    }

    if (req.form.count("protocol_version")) {
        cfg_.protocol_version = std::atoi(set_str("protocol_version").c_str());
    }
    if (req.form.count("frame_duration_ms")) {
        cfg_.frame_duration_ms = std::atoi(set_str("frame_duration_ms").c_str());
    }
    cfg_.use_aec = req.form.count("use_aec") > 0;
    cfg_.use_ns = req.form.count("use_ns") > 0;
    cfg_.use_audio = req.form.count("use_audio") > 0;

    bool ok = SaveConfigFile(config_path_, cfg_);
    if (on_config_saved_) {
        on_config_saved_(cfg_);
    }
    res.content_type = "application/json";
    if (ok) {
        res.body = "{\"ok\":true}";
    } else {
        res.status = 500;
        res.body = "{\"ok\":false,\"error\":\"写入配置文件失败\"}";
    }
}

int ConfigServer::CurrentVolume() const {
    if (volume_getter_) {
        return volume_getter_();
    }
    return 100;
}

void ConfigServer::HandlePostAecCalib(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    res.content_type = "application/json";
    if (!aec_calib_) {
        res.body = "{\"ok\":false,\"error\":\"calibration unavailable\"}";
        return;
    }
    std::string error;
    int delay = aec_calib_(&error);
    cJSON* root = cJSON_CreateObject();
    if (delay < 0) {
        cJSON_AddBoolToObject(root, "ok", false);
        cJSON_AddStringToObject(root, "error", error.empty() ? "failed" : error.c_str());
    } else {
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddNumberToObject(root, "aec_render_delay_ms", delay);
    }
    char* str = cJSON_PrintUnformatted(root);
    res.body = str ? str : "{\"ok\":false}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandleGetLed(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    res.content_type = "application/json";
    res.body = led_status_provider_ ? led_status_provider_() : "{\"available\":false}";
}

void ConfigServer::HandlePostLed(const HttpRequest& req, HttpResponse& res) {
    res.content_type = "application/json";
    LedControl ctrl;
    auto get = [&req](const char* key) {
        auto it = req.form.find(key);
        return it != req.form.end() ? it->second : std::string();
    };
    std::string enabled = get("enabled");
    if (!enabled.empty()) {
        ctrl.has_enabled = true;
        ctrl.enabled = (enabled == "1" || enabled == "true");
    }
    std::string mode = get("mode");
    if (!mode.empty()) {
        ctrl.has_mode = true;
        ctrl.mode_auto = (mode == "auto");
    }
    std::string color = get("color");
    if (color.size() == 6) {
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int v = 0;
        bool valid = true;
        for (char c : color) {
            int h = hex(c);
            if (h < 0) { valid = false; break; }
            v = (v << 4) | h;
        }
        if (valid) {
            ctrl.has_color = true;
            ctrl.color = static_cast<uint32_t>(v);
        }
    }
    std::string brightness = get("brightness");
    if (!brightness.empty()) {
        ctrl.has_brightness = true;
        int b = std::atoi(brightness.c_str());
        if (b < 0) b = 0;
        if (b > 100) b = 100;
        ctrl.brightness = b;
    }
    if (led_control_cb_) {
        led_control_cb_(ctrl);
    }
    res.body = "{\"ok\":true}";
}

void ConfigServer::HandleGetVolume(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    cJSON* root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "volume", CurrentVolume());
    char* str = cJSON_Print(root);
    res.content_type = "application/json";
    res.body = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandlePostVolume(const HttpRequest& req, HttpResponse& res) {
    auto it = req.form.find("volume");
    res.content_type = "application/json";
    if (it == req.form.end()) {
        res.status = 400;
        res.body = "{\"ok\":false,\"error\":\"missing volume\"}";
        return;
    }
    int vol = std::atoi(it->second.c_str());
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    if (volume_setter_) {
        volume_setter_(vol);
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "volume", vol);
    char* str = cJSON_Print(root);
    res.body = str ? str : "{\"ok\":true}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandleStatus(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    // Static page: all live values are fetched by JS from /api/status every
    // second, so the server never re-renders the whole HTML per refresh.
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
         << "<title>xiaozhi-cli 状态</title>"
         << "<style>body{font-family:sans-serif;max-width:560px;margin:24px auto;padding:0 16px}"
            "table{width:100%;border-collapse:collapse}td,th{border:1px solid #ccc;padding:8px;"
            "text-align:left}th{width:160px;background:#f5f5f5}"
            ".ok{color:#0a0;font-weight:bold}.bad{color:#c00;font-weight:bold}"
            ".meter{background:#eee;border-radius:4px;height:14px;overflow:hidden;width:100%}"
            ".meter>span{display:block;height:100%;width:0%}"
             "input[type=range]{width:60%}</style></head><body>"
         << "<h2>设备状态</h2><table>"
         << "<tr><th>服务器连接</th><td id=\"conn\">-</td></tr>"
         << "<tr><th>服务器</th><td id=\"server\">-</td></tr>"
         << "<tr><th>会话 ID</th><td id=\"session\">-</td></tr>"
         << "<tr><th>设备 ID</th><td id=\"device\">-</td></tr>"
         << "<tr><th>客户端 ID</th><td id=\"client\">-</td></tr>"
         << "<tr><th>唤醒词</th><td id=\"wake\">-</td></tr>"
         << "<tr><th>协议版本</th><td id=\"proto\">-</td></tr>"
         << "<tr><th>音乐</th><td id=\"music\">-</td></tr>"
         << "<tr><th>按键监控</th><td>"
            "<div id=\"keyinfo\" style=\"font-size:12px\">未上报</div>"
            "<div id=\"keyrecent\" style=\"font-size:11px;color:#555;font-family:monospace;"
            "max-height:120px;overflow:auto;margin-top:4px\"></div></td></tr>"
         << "<tr><th>VAD 检测</th><td id=\"vad\">-</td></tr>"
         << "<tr><th>Mic 电平</th><td><div class=\"meter\"><span id=\"micbar\" "
            "style=\"background:#1E88E5\"></span></div><span id=\"micv\">0%</span></td></tr>"
         << "<tr><th>音量</th><td><input type=\"range\" id=\"vol\" min=\"0\" max=\"100\" "
            "value=\"50\"><span id=\"volv\">50%</span></td></tr>"
            "<tr><th>AEC 延迟</th><td><span id=\"aecdelay\">-</span> ms</td></tr>"
             "<tr><th>AEC 校准</th><td><button id=\"calib\">重新校准</button>"
             "<span id=\"calibres\"></span></td></tr>"
             "<tr><th>灯光</th><td>"
             "<label><input type=\"checkbox\" id=\"led_en\" checked> 灯光</label> "
             "<button id=\"led_auto\">自动</button> "
             "<button id=\"led_off\">关灯</button> "
             "<div style=\"margin-top:6px\">颜色 "
             "<input type=\"color\" id=\"led_color\" value=\"#FFB878\"> "
             "亮度 <input type=\"range\" id=\"led_bright\" min=\"0\" max=\"100\" value=\"50\" "
             "style=\"width:90px\"> <button id=\"led_set\">设置</button></div>"
             "<div class=\"hint\" id=\"led_info\" style=\"color:#888;font-size:12px\">-</div></td></tr>"
             "<tr><th>机型</th><td id=\"model\">-</td></tr>"
         << "<tr><th>CPU 使用率</th><td id=\"cpu\">-</td></tr>"
         << "<tr><th>内存</th><td id=\"mem\">-</td></tr>"
         << "<tr><th>运行时间</th><td id=\"uptime\">-</td></tr>"
         << "</table>"
         << "<p id=\"detail\" style=\"color:#888\"></p>"
         << "<script>"
            "function esc(s){return (s==null?'':String(s)).replace(/&/g,'&amp;')"
            ".replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
            "function setHtml(id,v){const e=document.getElementById(id);if(e)e.innerHTML=v;}"
            "function setText(id,v){const e=document.getElementById(id);if(e)e.textContent=v;}"
            "const v=document.getElementById('vol'),vv=document.getElementById('volv');"
            "v.oninput=()=>{vv.textContent=v.value+'%';"
            "fetch('/api/volume',{method:'POST',body:new URLSearchParams({volume:v.value})});};"
            "const cb=document.getElementById('calib'),cr=document.getElementById('calibres');"
            "cb.onclick=()=>{cb.disabled=true;cr.textContent='校准中...';"
            "fetch('/api/aec/calibrate',{method:'POST'}).then(r=>r.json()).then(j=>{"
            "if(j.ok){cr.textContent='完成: '+j.aec_render_delay_ms+' ms';"
            "document.getElementById('aecdelay').textContent=j.aec_render_delay_ms;"
            "}else{cr.textContent='失败: '+(j.error||'');}"
            "cb.disabled=false;}).catch(()=>{cr.textContent='失败';cb.disabled=false;});};"
            "const ledEn=document.getElementById('led_en'),"
            "ledAuto=document.getElementById('led_auto'),"
            "ledOff=document.getElementById('led_off'),"
            "ledSet=document.getElementById('led_set'),"
            "ledColor=document.getElementById('led_color'),"
            "ledBright=document.getElementById('led_bright'),"
            "ledInfo=document.getElementById('led_info');"
            "ledEn.onchange=()=>fetch('/api/led',{method:'POST',"
            "body:new URLSearchParams({enabled:ledEn.checked?'1':'0'})});"
            "ledAuto.onclick=()=>fetch('/api/led',{method:'POST',"
            "body:new URLSearchParams({mode:'auto'})});"
            "ledOff.onclick=()=>fetch('/api/led',{method:'POST',"
            "body:new URLSearchParams({mode:'manual',color:'000000',brightness:0})});"
            "ledSet.onclick=()=>fetch('/api/led',{method:'POST',body:new URLSearchParams("
            "{mode:'manual',color:ledColor.value.slice(1),brightness:ledBright.value})});"
            "async function ledRefresh(){try{"
            "const j=await (await fetch('/api/led')).json();"
            "if(j.available===false){ledInfo.textContent='不可用';ledEn.disabled=true;"
            "ledAuto.disabled=true;ledOff.disabled=true;ledSet.disabled=true;return;}"
            "ledEn.disabled=false;ledAuto.disabled=false;ledOff.disabled=false;ledSet.disabled=false;"
            "ledInfo.textContent=(j.enabled?'已开启':'已关闭')+' · '+(j.mode==='auto'?'自动':'手动')"
            "+' · '+j.scene+' · #'+j.color+' · 峰值'+j.brightness+'%';"
            "ledEn.checked=j.enabled;"
            "if(document.activeElement!==ledColor)ledColor.value='#'+j.color;"
            "}catch(e){}}setInterval(ledRefresh,1000);ledRefresh();"
            "async function refresh(){try{"
            "const j=await (await fetch('/api/status')).json();"
            "setHtml('conn',j.connection==='已连接'?'<span class=\"ok\">已连接</span>':"
            "'<span class=\"bad\">'+esc(j.connection)+'</span>');"
            "setText('server',j.server_url);setText('session',j.session_id);"
            "setText('device',j.device_id);setText('client',j.client_id);"
            "setText('wake',j.wake_word);setText('proto','v'+j.protocol_version);"
            "setText('music',j.music||'未播放');"
            "setHtml('vad',j.vad_speaking?'<span class=\"ok\">有人说话</span>':"
            "'<span class=\"bad\">无人说话</span>');"
            "const l=j.mic_level||0;setText('micv',l+'%');"
            "document.getElementById('micbar').style.width=l+'%';"
            "if(document.activeElement!==v){const vol=j.volume||0;"
            "v.value=vol;vv.textContent=vol+'%';}"
            "setText('aecdelay',j.aec_render_delay_ms!=null?j.aec_render_delay_ms:'-');"
            "if(j.keys){const k=j.keys;"
            "document.getElementById('keyinfo').innerHTML='OK 按下 <b>'+k.ok_down+'</b> 次 · 唤醒 <b>'"
            "+k.wake_down+'</b> 次 · 总计 <b>'+k.total+'</b>';"
            "const rec=(k.recent||[]);let rows='';"
            "for(const e of rec){rows+=esc((e.name?e.name+'('+e.scan_code+')':'scan='+e.scan_code"
            "+' key='+e.key_code)+' '+e.action)+'<br>';}"
            "document.getElementById('keyrecent').innerHTML=rows||'暂无按键事件';"
            "}else{document.getElementById('keyinfo').textContent='未上报';}"
            "setText('model',j.model);"
            "const cpu=(j.cpu_percent||0);setText('cpu',cpu.toFixed(2)+' %');"
            "const used=(j.mem_used_mb||0),total=(j.mem_total_mb||0);"
            "const memPct=total>0?((used/total)*100):0;"
            "setText('mem',used.toFixed(2)+' / '+total.toFixed(2)+' MB ('+memPct.toFixed(2)+' %)');"
            "const upH=(j.uptime_seconds||0)/3600;setText('uptime',upH.toFixed(2)+' 小时');"
            "setText('detail',j.detail||'');"
            "}catch(e){}}setInterval(refresh,1000);refresh();"
         << "</script>"
         << "<p><a href=\"/\">返回配置</a> | <a href=\"/chat\">对话</a> | <a href=\"/log\">日志</a> | <a href=\"/status\">刷新</a></p></body></html>";
    res.content_type = "text/html; charset=utf-8";
    res.body = html.str();
}

void ConfigServer::HandleChat(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
         << "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
         << "<title>小智 对话</title>"
         << "<style>"
            "body{font-family:sans-serif;max-width:640px;margin:0 auto;height:100vh;display:flex;"
            "flex-direction:column;padding:0 12px;box-sizing:border-box}"
            "#log{flex:1;overflow-y:auto;padding:12px 0}"
            ".msg{margin:6px 0;padding:10px 12px;border-radius:12px;max-width:80%}"
            ".user{align-self:flex-end;background:#1E88E5;color:#fff;margin-left:auto}"
            ".assistant{align-self:flex-start;background:#eee;color:#222}"
            ".role{font-size:11px;color:#888;margin-bottom:2px}"
            ".emotion{font-size:20px}"
            "form{display:flex;gap:8px;padding:10px 0}"
            "input{flex:1;padding:10px;border:1px solid #ccc;border-radius:8px;font-size:16px}"
            "button{padding:10px 18px;border:none;border-radius:8px;background:#1E88E5;color:#fff;"
            "font-size:16px;cursor:pointer}"
         << "</style></head><body>"
         << "<div id=\"log\"></div>"
         << "<form onsubmit=\"send(event)\"><input id=\"input\" autocomplete=\"off\" "
            "placeholder=\"输入消息...\"><button>发送</button></form>"
         << "<script>"
            "function esc(s){return s.replace(/&/g,'&amp;').replace(/</g,'&lt;')"
            ".replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
            "function add(role,text,emoji){const log=document.getElementById('log');"
            "const d=document.createElement('div');d.className='msg '+role;"
            "d.innerHTML='<div class=\"role\">'+(role==='user'?'我':'小智')+'</div>'+esc(text)"
            "+(role==='user'&&emoji?'&nbsp;<span class=\"emotion\">'+esc(emoji)+'</span>':'');"
            "log.appendChild(d);log.scrollTop=log.scrollHeight;}"
            "async function load(){const r=await fetch('/api/chat');const j=await r.json();"
            "const log=document.getElementById('log');log.innerHTML='';"
            "for(const m of j.messages){add(m.role,m.text,m.emotion);}}"
            "async function send(e){e.preventDefault();const inp=document.getElementById('input');"
            "const t=inp.value.trim();if(!t)return;inp.value='';"
            "const r=await fetch('/api/chat',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},"
            "body:new URLSearchParams({text:t})});await r.json();await load();}"
            "setInterval(load,2000);load();"
         << "</script></body></html>";
    res.content_type = "text/html; charset=utf-8";
    res.body = html.str();
}

void ConfigServer::HandlePostChat(const HttpRequest& req, HttpResponse& res) {
    auto it = req.form.find("text");
    res.content_type = "application/json";
    if (it == req.form.end() || it->second.empty()) {
        res.body = "{\"ok\":false,\"error\":\"empty text\"}";
        return;
    }
    if (!chat_sender_) {
        res.body = "{\"ok\":false,\"error\":\"chat unavailable\"}";
        return;
    }
    bool ok = chat_sender_(it->second);
    res.body = ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"not connected\"}";
}

void ConfigServer::HandleGetChatHistory(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    cJSON* root = cJSON_CreateObject();
    cJSON* arr = cJSON_CreateArray();
    if (chat_history_provider_) {
        auto history = chat_history_provider_();
        for (const auto& m : history) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "role", m[0].c_str());
            cJSON_AddStringToObject(item, "text", m[1].c_str());
            if (!m[2].empty()) {
                cJSON_AddStringToObject(item, "emotion", m[2].c_str());
            }
            cJSON_AddItemToArray(arr, item);
        }
    }
    cJSON_AddItemToObject(root, "messages", arr);
    char* str = cJSON_PrintUnformatted(root);
    res.content_type = "application/json";
    res.body = str ? str : "{\"messages\":[]}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandleLog(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    // Static page: JS polls /api/log?since=<last_seq> every second and appends
    // the new entries, so the server never re-renders the whole HTML.
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>xiaozhi-cli 日志</title>"
            "<style>"
            "body{font-family:ui-monospace,Menlo,Consolas,monospace;background:#1e1e1e;"
            "color:#d4d4d4;margin:0}"
            "header{position:sticky;top:0;background:#252526;padding:10px 16px;display:flex;"
            "gap:12px;align-items:center;border-bottom:1px solid #333}"
            "h1{font-size:16px;margin:0;font-weight:600;flex:1}"
            "button{padding:4px 12px;background:#0e639c;color:#fff;border:none;border-radius:4px;"
            "cursor:pointer;font-size:12px}"
            "#log{max-width:1100px;margin:0 auto;padding:8px 16px}"
            ".row{padding:3px 0;border-bottom:1px dashed #2a2a2a;font-size:13px;display:flex;"
            "gap:10px;white-space:pre-wrap;word-break:break-all}"
            ".time{color:#6a9955;flex-shrink:0}"
            ".badge{flex-shrink:0;font-size:11px;padding:0 6px;border-radius:3px;"
            "align-self:flex-start}"
            ".badge.state{background:#4a4a4a;color:#e8e8e8}"
            ".badge.server{background:#0e639c;color:#fff}"
            ".badge.send{background:#1a6b1a;color:#fff}"
            ".msg{color:#d4d4d4}"
            "</style></head><body>"
         << "<header><h1>设备日志</h1><span id=\"count\" "
            "style=\"color:#888;font-size:12px\"></span><button id=\"clear\">清空</button></header>"
         << "<div id=\"log\"></div>"
         << "<script>"
            "let lastSeq=0,busy=false;"
            "function esc(s){return (s==null?'':String(s)).replace(/&/g,'&amp;')"
            ".replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
            "const badges={state:'状态',server:'服务器',send:'发送'};"
            "async function refresh(){if(busy)return;busy=true;try{"
            "const r=await fetch('/api/log?since='+lastSeq);"
            "const j=await r.json();"
            "const box=document.getElementById('log');"
            "for(const e of j.entries){"
            "const row=document.createElement('div');row.className='row';"
            "row.innerHTML='<span class=\"time\">'+esc(e.time)+'</span>'"
            "+'<span class=\"badge '+esc(e.category)+'\">'+esc(badges[e.category]||e.category)+'</span>'"
            "+'<span class=\"msg\">'+esc(e.message)+'</span>';"
            "box.appendChild(row);"
            "}"
            "if(j.entries.length){box.scrollTop=box.scrollHeight;}"
            "lastSeq=j.last_seq;"
            "document.getElementById('count').textContent=j.last_seq+' 条';"
            "}catch(e){}busy=false;}"
            "document.getElementById('clear').onclick=()=>{"
            "fetch('/api/log/clear',{method:'POST'});"
            "lastSeq=0;document.getElementById('log').innerHTML='';};"
            "setInterval(refresh,1000);refresh();"
         << "</script>"
         << "<p style=\"text-align:center;font-size:12px;color:#888\">"
            "<a href=\"/status\" style=\"color:#888\">状态</a> | "
            "<a href=\"/\" style=\"color:#888\">配置</a> | "
            "<a href=\"/chat\" style=\"color:#888\">对话</a></p></body></html>";
    res.content_type = "text/html; charset=utf-8";
    res.body = html.str();
}

void ConfigServer::HandleApiLog(const HttpRequest& req, HttpResponse& res) {
    // Parse ?since=<seq>&limit=<n> from the query string.
    int64_t since = 0;
    int limit = 200;
    std::istringstream qs(req.query);
    std::string kv;
    while (std::getline(qs, kv, '&')) {
        size_t eq = kv.find('=');
        std::string key = (eq == std::string::npos) ? kv : kv.substr(0, eq);
        std::string val = (eq == std::string::npos) ? "" : kv.substr(eq + 1);
        if (key == "since") {
            since = std::atoll(val.c_str());
        } else if (key == "limit") {
            int n = std::atoi(val.c_str());
            if (n > 0 && n <= 1000) {
                limit = n;
            }
        }
    }
    cJSON* root = cJSON_CreateObject();
    std::vector<LogEntry> entries;
    int64_t last_seq = 0;
    if (log_store_) {
        log_store_->Since(since, limit, entries, last_seq);
    }
    cJSON_AddNumberToObject(root, "last_seq", last_seq);
    cJSON* arr = cJSON_CreateArray();
    for (const auto& e : entries) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "seq", e.seq);
        cJSON_AddStringToObject(item, "time", e.time.c_str());
        cJSON_AddStringToObject(item, "category", e.category.c_str());
        cJSON_AddStringToObject(item, "message", e.message.c_str());
        cJSON_AddItemToArray(arr, item);
    }
    cJSON_AddItemToObject(root, "entries", arr);
    char* str = cJSON_PrintUnformatted(root);
    res.content_type = "application/json";
    res.body = str ? str : "{\"last_seq\":0,\"entries\":[]}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandleClearLog(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    if (log_store_) {
        log_store_->Clear();
    }
    res.content_type = "application/json";
    res.body = "{\"ok\":true}";
}

}  // namespace xzcli
