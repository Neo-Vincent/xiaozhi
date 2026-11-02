#include "config_server.h"

#include <sstream>

#include "cJSON.h"
#include "wake_word_keywords.h"

namespace xzcli {

namespace {
int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
double ClampDouble(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
float ClampFloat(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Lock the App's shared config mutex while cfg_ is read/written. The pointer is
// null in standalone tests, in which case this is a no-op lock.
std::unique_lock<std::mutex> LockConfig(std::mutex* m) {
    return m != nullptr ? std::unique_lock<std::mutex>(*m)
                        : std::unique_lock<std::mutex>();
}
}  // namespace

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

void ConfigServer::SetInputStatusProvider(
    std::function<void(bool&, int&, int&, int&, bool&)> cb) {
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
#if XZ_ENABLE_LOG_PAGE
    server.OnGet("/log", [this](const HttpRequest& req, HttpResponse& res) {
        HandleLog(req, res);
    });
    server.OnGet("/api/log", [this](const HttpRequest& req, HttpResponse& res) {
        HandleApiLog(req, res);
    });
    server.OnPost("/api/log/clear", [this](const HttpRequest& req, HttpResponse& res) {
        HandleClearLog(req, res);
    });
#endif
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
        int wake_count = 0;
        int wake_ago_s = -1;
        bool kws_ready = false;
        if (input_status_provider_) {
            input_status_provider_(vad_speaking, mic_level, wake_count, wake_ago_s,
                                   kws_ready);
        }
        bool uplink_gate_open = false;
        int followup_remaining_ms = 0;
        if (conversation_status_provider_) {
            conversation_status_provider_(uplink_gate_open, followup_remaining_ms);
        }
        std::string capture_info;
        bool capture_4mic = false;
        if (capture_status_provider_) {
            capture_status_provider_(capture_info, capture_4mic);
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
        bool aec_calibrating = false;
        int aec_calib_result = -1;
        std::string aec_calib_error;
        if (aec_calib_status_) {
            aec_calib_status_(aec_calibrating, aec_calib_result, aec_calib_error);
        }
        // Volume read before taking cfg_mutex_ (it may call into Java/JNI).
        const int cur_volume = CurrentVolume();
        // Serialize cfg_ reads against the engine's writers/readers.
        auto cfg_lock = LockConfig(cfg_mutex_);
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
        cJSON_AddBoolToObject(root, "uplink_gate_open", uplink_gate_open);
        cJSON_AddNumberToObject(root, "followup_remaining_ms", followup_remaining_ms);
        cJSON_AddStringToObject(root, "capture", capture_info.c_str());
        cJSON_AddBoolToObject(root, "capture_4mic", capture_4mic);
        cJSON_AddNumberToObject(root, "wake_count", wake_count);
        cJSON_AddNumberToObject(root, "wake_ago_s", wake_ago_s);
        cJSON_AddBoolToObject(root, "kws_ready", kws_ready);
        cJSON_AddNumberToObject(root, "cpu_percent", sys.cpu_percent);
        cJSON_AddNumberToObject(root, "mem_used_mb", sys.mem_used_mb);
        cJSON_AddNumberToObject(root, "mem_total_mb", sys.mem_total_mb);
        cJSON_AddNumberToObject(root, "app_rss_mb", sys.app_rss_mb);
        cJSON_AddNumberToObject(root, "uptime_seconds", sys.uptime_seconds);
        cJSON_AddNumberToObject(root, "volume", cur_volume);
        cJSON_AddNumberToObject(root, "max_volume", cfg_.max_volume);
        cJSON_AddNumberToObject(root, "aec_render_delay_ms", cfg_.aec_render_delay_ms);
        cJSON_AddBoolToObject(root, "aec_calibrating", aec_calibrating);
        cJSON_AddNumberToObject(root, "aec_calib_result", aec_calib_result);
        cJSON_AddStringToObject(root, "aec_calib_error", aec_calib_error.c_str());
        cJSON_AddNumberToObject(root, "mic_gain", cfg_.mic_gain_db);
        cJSON_AddNumberToObject(root, "vad_pre_gate_db", cfg_.vad_pre_gate_db);
        cJSON_AddNumberToObject(root, "vad_threshold", cfg_.vad_threshold);
        cJSON_AddNumberToObject(root, "kws_preroll_frames", cfg_.kws_preroll_frames);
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
    server.OnPost("/api/aec/test", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostAecTest(req, res);
    });
    server.OnPost("/api/aec/delay", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostAecDelay(req, res);
    });
    server.OnGet("/api/led", [this](const HttpRequest& req, HttpResponse& res) {
        HandleGetLed(req, res);
    });
    server.OnPost("/api/led", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostLed(req, res);
    });
    server.OnGet("/api/wifi/status", [this](const HttpRequest& req, HttpResponse& res) {
        HandleWifiStatus(req, res);
    });
    server.OnPost("/api/wifi/connect", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostWifiConnect(req, res);
    });
    server.OnPost("/api/wifi/ap", [this](const HttpRequest& req, HttpResponse& res) {
        HandlePostWifiAp(req, res);
    });
}

void ConfigServer::HandleIndex(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    auto cfg_lock = LockConfig(cfg_mutex_);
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
    // Wake word presets (see src/wake_word_keywords.h); the field stays free
    // text so custom pinyin-mapped words still work, and several wake words can
    // be enabled at once with commas.
    html << "<label for=\"wake_word\">唤醒词</label>"
         << "<input type=\"text\" id=\"wake_word\" name=\"wake_word\" list=\"wake_word_list\""
         << " value=\"" << HtmlEscape(cfg_.wake_word) << "\">"
         << "<datalist id=\"wake_word_list\">";
    for (const char* word : kSupportedWakeWords) {
        html << "<option value=\"" << word << "\"></option>";
    }
    html << "</datalist>"
         << "<div class=\"hint\">内置唤醒词：天猫精灵、小爱同学、你好小智。"
            "同时启用多个时用逗号分隔，如：天猫精灵,小爱同学</div>";
    field("prompt_dir", "提示音目录（可选）", cfg_.prompt_dir,
          "含 network.wav（网络未连接）/ alarm.wav（定时提醒），留空禁用");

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
    html << "<label for=\"max_volume\">最大音量上限 (0-100)</label>"
         << "<input type=\"text\" id=\"max_volume\" name=\"max_volume\" value=\""
         << cfg_.max_volume << "\">"
         << "<div class=\"hint\">网页/语音/按键能调到的最高音量。默认 70：R1 音量过高时音乐回声会盖过唤醒词，"
            "麦克风也容易削顶。调到 100 可解除限制</div>";
    html << "</div><div></div></div>";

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
    html << "</div><div>";
    html << "<label><input type=\"checkbox\" name=\"barge_in\""
         << (cfg_.barge_in ? " checked" : "") << "> 允许说话打断助手 (本地VAD)</label>";
    html << "<br><small class=\"hint\">默认关闭：R1 回声未完全消除时，扬声器声音会被 VAD 误判为说话而打断播报。关闭后仅“唤醒词”可打断（推荐）</small>";
    html << "</div></div>";

    html << "<div class=\"row\" style=\"margin-top:6px\"><div>";
    html << "<label for=\"mic_gain\">麦克风增益 (dB)</label>"
         << "<input type=\"text\" id=\"mic_gain\" name=\"mic_gain\" value=\""
         << cfg_.mic_gain_db << "\">"
         << "<div class=\"hint\">R1 4 麦阵列原始信号低，建议 +12~+18；太小唤醒/识别都差，太大会放大底噪。以状态页 mic_level 在正常人声时 ~70-80% 为准</div>";
    html << "</div><div>";
    html << "<label for=\"vad_threshold\">VAD 阈值 (0-1)</label>"
         << "<input type=\"text\" id=\"vad_threshold\" name=\"vad_threshold\" value=\""
         << cfg_.vad_threshold << "\">"
         << "<div class=\"hint\">Silero 语音检测阈值，默认 0.25。唤醒不灵可调低（更灵敏），环境噪声大可调高</div>";
    html << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label for=\"vad_pre_gate_db\">VAD 能量预门控 (dBFS)</label>"
         << "<input type=\"text\" id=\"vad_pre_gate_db\" name=\"vad_pre_gate_db\" value=\""
         << cfg_.vad_pre_gate_db << "\">"
         << "<div class=\"hint\">整帧 RMS 低于它即视为静音、跳过神经 VAD（省 CPU），默认 -50</div>";
    html << "</div><div>";
    html << "<label for=\"kws_preroll_frames\">唤醒词预滚窗口 (帧)</label>"
         << "<input type=\"text\" id=\"kws_preroll_frames\" name=\"kws_preroll_frames\" value=\""
         << cfg_.kws_preroll_frames << "\">"
         << "<div class=\"hint\">VAD 门控下的 KWS 预滚帧数（60ms/帧），默认 10=600ms</div>";
    html << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label for=\"tx_resume_guard_ms\">播报尾巴抑制 (ms)</label>"
         << "<input type=\"text\" id=\"tx_resume_guard_ms\" name=\"tx_resume_guard_ms\" value=\""
         << cfg_.tx_resume_guard_ms << "\">"
         << "<div class=\"hint\">TTS 结束/被打断后，屏蔽麦克风上行的时间：等扬声器尾音离开采集链路，"
            "避免服务器把设备自己的声音当成用户（默认 400，0=关闭）。尾巴仍被识别就调大，回复后第一个字被吃掉就调小</div>";
    html << "</div><div></div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label for=\"continuous_mode\">连续对话模式</label>"
         << "<select id=\"continuous_mode\" name=\"continuous_mode\">"
         << "<option value=\"followup\""
         << (cfg_.continuous_mode != "always" ? " selected" : "") << ">追问窗口（推荐）</option>"
         << "<option value=\"always\""
         << (cfg_.continuous_mode == "always" ? " selected" : "") << ">始终聆听（旧行为）</option>"
         << "</select>"
         << "<div class=\"hint\">追问窗口：回答结束后只开一小段时间；没人说话就结束会话，"
            "电视/旁人说话不会被当成指令。始终聆听=旧行为，麦克风一直上传到服务器结束会话</div>";
    html << "</div><div>";
    html << "<label for=\"session_idle_timeout_s\">会话空闲结束 (秒)</label>"
         << "<input type=\"text\" id=\"session_idle_timeout_s\" name=\"session_idle_timeout_s\" value=\""
         << cfg_.session_idle_timeout_s << "\">"
         << "<div class=\"hint\">兜底：用户和服务器都静音超过该时间就结束会话；0=只靠服务器/120s</div>";
    html << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label for=\"first_turn_window_ms\">首轮窗口 (ms)</label>"
         << "<input type=\"text\" id=\"first_turn_window_ms\" name=\"first_turn_window_ms\" value=\""
         << cfg_.first_turn_window_ms << "\">"
         << "<div class=\"hint\">唤醒后等待用户开口的时间；超时结束会话（默认 10000）</div>";
    html << "</div><div>";
    html << "<label for=\"followup_window_ms\">追问窗口 (ms)</label>"
         << "<input type=\"text\" id=\"followup_window_ms\" name=\"followup_window_ms\" value=\""
         << cfg_.followup_window_ms << "\">"
         << "<div class=\"hint\">助手回答完后等待下一句的时间；窗口内可直接说话，无需再唤醒（默认 8000）</div>";
    html << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label><input type=\"checkbox\" name=\"uplink_vad_gate\""
         << (cfg_.uplink_vad_gate ? " checked" : "") << "> 本地 VAD 上行门控</label>"
         << "<div class=\"hint\">聆听时先由本地 VAD 确认有人说话才上传；等待期间上传静音，"
            "避免环境噪声被服务器 ASR 成指令。建议保持开启</div>";
    html << "</div><div>";
    html << "<label for=\"uplink_open_ms\">开麦最短语音 (ms)</label>"
         << "<input type=\"text\" id=\"uplink_open_ms\" name=\"uplink_open_ms\" value=\""
         << cfg_.uplink_open_ms << "\">"
         << "<div class=\"hint\">连续检测到语音多久才打开上行，过滤咳嗽/碰撞/短噪声（默认 300）</div>";
    html << "</div></div>";

    html << "<div class=\"row\"><div>";
    html << "<label for=\"uplink_preroll_ms\">上行预滚 (ms)</label>"
         << "<input type=\"text\" id=\"uplink_preroll_ms\" name=\"uplink_preroll_ms\" value=\""
         << cfg_.uplink_preroll_ms << "\">"
         << "<div class=\"hint\">打开上行前补传的音频，避免 VAD 延迟吃掉第一个字（默认 500）</div>";
    html << "</div><div>";
    html << "<label for=\"uplink_max_turn_ms\">单轮最长上传 (ms)</label>"
         << "<input type=\"text\" id=\"uplink_max_turn_ms\" name=\"uplink_max_turn_ms\" value=\""
         << cfg_.uplink_max_turn_ms << "\">"
         << "<div class=\"hint\">安全阀：单轮上传超过该时间仍无服务器回复就关闭上行（默认 15000）</div>";
    html << "</div></div>";

    // WiFi provisioning: AP hotspot status + target network form. Shown only
    // when the WiFi bridge is available (Android APK). The phone reaches this
    // page over the open hotspot, enters the target SSID/password, and the
    // device switches to STA client mode (the hotspot turns off).
    html << "<div id=\"wifi\" style=\"display:none;margin-top:20px;border-top:1px solid #eee;"
            "padding-top:12px\">"
         << "<h3 style=\"margin:0 0 8px\">WiFi 配网</h3>"
         << "<div id=\"wifi_status\" class=\"hint\" style=\"margin-bottom:8px\"></div>"
         << "<label for=\"wifi_ssid\">WiFi 名称 (SSID)</label>"
         << "<input type=\"text\" id=\"wifi_ssid\" name=\"wifi_ssid\" value=\""
         << HtmlEscape(cfg_.wifi_ssid) << "\">"
         << "<label for=\"wifi_password\">WiFi 密码</label>"
         << "<input type=\"password\" id=\"wifi_password\" name=\"wifi_password\" value=\"\">"
         << "<div style=\"margin-top:10px\">"
         << "<button type=\"button\" id=\"wifi_connect\">保存并连接 WiFi</button> "
         << "<button type=\"button\" id=\"wifi_ap_on\" style=\"display:none\">开启配网热点</button> "
         << "<button type=\"button\" id=\"wifi_ap_off\" style=\"display:none\">关闭热点</button>"
         << "<span id=\"wifi_res\" style=\"color:#0a0\"></span></div>"
         << "</div>";

    html << "<button type=\"submit\">保存</button>"
         << "<div id=\"saved\">已保存</div>"
         << "<div class=\"hint\" style=\"margin-top:16px\"><a href=\"/status\">状态</a>";
#if XZ_ENABLE_LOG_PAGE
    html << " | <a href=\"/log\">日志</a>";
#endif
    html << "</div>"
         << "</form>"
         << "<script>function save(e){e.preventDefault();const f=new FormData(e.target);"
            "fetch('/config',{method:'POST',body:new URLSearchParams(f)}).then(r=>r.json()).then("
            "j=>{if(j.ok){const d=document.getElementById('saved');d.style.display='block';"
            "setTimeout(()=>d.style.display='none',2000);}else{alert(j.error||'保存失败');}});"
            "return false;}"
            // WiFi provisioning page logic (shown when the APK exposes the bridge).
            "const wifiBox=document.getElementById('wifi');"
            "const ws=document.getElementById('wifi_status'),"
            "wr=document.getElementById('wifi_res');"
            "async function wifiRefresh(){try{"
            "const j=await (await fetch('/api/wifi/status')).json();"
            "if(!j.available){wifiBox.style.display='none';return;}"
            "wifiBox.style.display='block';"
            "document.getElementById('wifi_ap_on').style.display=j.ap_enabled?'none':'inline';"
            "document.getElementById('wifi_ap_off').style.display=j.ap_enabled?'inline':'none';"
            "let s='';"
            "if(j.ap_enabled){s='配网热点已开启：手机连接热点后访问 <b>http://192.168.43.1:8080</b>（本页）。';}"
            "if(j.connecting){s+='正在连接 '+j.connect_ssid+'...';}"
            "else if(j.connected){s+='已连接 '+j.ssid+' ('+j.ip+')';}"
            "else if(j.connect_error){s+='<b style=\"color:#c00\">'+j.connect_error+'</b>';}"
            "ws.innerHTML=s;"
            "if(j.connected){document.getElementById('wifi_res').textContent='连接成功';}"
            "}catch(e){}}setInterval(wifiRefresh,2000);wifiRefresh();"
            "document.getElementById('wifi_connect').onclick=()=>{"
            "const ssid=document.getElementById('wifi_ssid').value.trim();"
            "if(!ssid){alert('请输入 WiFi 名称');return;}"
            "const pw=document.getElementById('wifi_password').value;"
            "wr.textContent='连接中...';wr.style.color='#0a0';"
            "fetch('/api/wifi/connect',{method:'POST',body:new URLSearchParams("
            "{ssid:ssid,password:pw})}).then(r=>r.json()).then(j=>{"
            "if(j.ok){wr.textContent='已开始连接';}else{wr.textContent=j.error;wr.style.color='#c00';}});};"
            "document.getElementById('wifi_ap_on').onclick=()=>{"
            "fetch('/api/wifi/ap',{method:'POST',body:new URLSearchParams({enable:'1'})})"
            ".then(r=>r.json()).then(j=>wr.textContent=j.ok?'已开启':'开启失败');};"
            "document.getElementById('wifi_ap_off').onclick=()=>{"
            "fetch('/api/wifi/ap',{method:'POST',body:new URLSearchParams({enable:'0'})})"
            ".then(r=>r.json()).then(j=>wr.textContent=j.ok?'已关闭':'关闭失败');};"
            "</script>"
         << "</body></html>";
    res.content_type = "text/html; charset=utf-8";
    res.body = html.str();
}

void ConfigServer::HandleGetConfig(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    auto cfg_lock = LockConfig(cfg_mutex_);
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "server_url", cfg_.server_url.c_str());
    cJSON_AddStringToObject(root, "token", cfg_.token.c_str());
    cJSON_AddStringToObject(root, "device_id", cfg_.device_id.c_str());
    cJSON_AddStringToObject(root, "client_id", cfg_.client_id.c_str());
    cJSON_AddStringToObject(root, "wake_word", cfg_.wake_word.c_str());
    cJSON_AddStringToObject(root, "prompt_dir", cfg_.prompt_dir.c_str());
    cJSON_AddNumberToObject(root, "protocol_version", cfg_.protocol_version);
    cJSON_AddNumberToObject(root, "sample_rate", cfg_.sample_rate);
    cJSON_AddNumberToObject(root, "max_volume", cfg_.max_volume);
    cJSON_AddNumberToObject(root, "frame_duration_ms", cfg_.frame_duration_ms);
    cJSON_AddBoolToObject(root, "use_aec", cfg_.use_aec);
    cJSON_AddBoolToObject(root, "use_ns", cfg_.use_ns);
    cJSON_AddBoolToObject(root, "use_audio", cfg_.use_audio);
    cJSON_AddBoolToObject(root, "barge_in", cfg_.barge_in);
    cJSON_AddNumberToObject(root, "mic_gain", cfg_.mic_gain_db);
    cJSON_AddNumberToObject(root, "vad_pre_gate_db", cfg_.vad_pre_gate_db);
    cJSON_AddNumberToObject(root, "vad_threshold", cfg_.vad_threshold);
    cJSON_AddNumberToObject(root, "kws_preroll_frames", cfg_.kws_preroll_frames);
    cJSON_AddNumberToObject(root, "tx_resume_guard_ms", cfg_.tx_resume_guard_ms);
    cJSON_AddNumberToObject(root, "session_idle_timeout_s", cfg_.session_idle_timeout_s);
    cJSON_AddStringToObject(root, "continuous_mode", cfg_.continuous_mode.c_str());
    cJSON_AddNumberToObject(root, "first_turn_window_ms", cfg_.first_turn_window_ms);
    cJSON_AddNumberToObject(root, "followup_window_ms", cfg_.followup_window_ms);
    cJSON_AddBoolToObject(root, "uplink_vad_gate", cfg_.uplink_vad_gate);
    cJSON_AddNumberToObject(root, "uplink_open_ms", cfg_.uplink_open_ms);
    cJSON_AddNumberToObject(root, "uplink_preroll_ms", cfg_.uplink_preroll_ms);
    cJSON_AddNumberToObject(root, "uplink_max_turn_ms", cfg_.uplink_max_turn_ms);
    char* str = cJSON_Print(root);
    res.content_type = "application/json";
    res.body = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandlePostConfig(const HttpRequest& req, HttpResponse& res) {
    auto cfg_lock = LockConfig(cfg_mutex_);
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
        cfg_.protocol_version = ClampInt(std::atoi(set_str("protocol_version").c_str()), 1, 3);
    }
    if (req.form.count("frame_duration_ms")) {
        // A hostile value (0, negative, huge) made the KWS pre-roll / encoder
        // compute a zero-divisor or a multi-GB vector; bound it and require an
        // integer number of samples per frame at the configured sample rate.
        int ms = ClampInt(std::atoi(set_str("frame_duration_ms").c_str()), 20, 100);
        if ((static_cast<long long>(cfg_.sample_rate) * ms) % 1000 != 0) {
            ms = 60;
        }
        cfg_.frame_duration_ms = ms;
    }
    if (req.form.count("max_volume")) {
        cfg_.max_volume = ClampInt(std::atoi(set_str("max_volume").c_str()), 0, 100);
    }
    cfg_.use_aec = req.form.count("use_aec") > 0;
    cfg_.use_ns = req.form.count("use_ns") > 0;
    cfg_.use_audio = req.form.count("use_audio") > 0;
    cfg_.barge_in = req.form.count("barge_in") > 0;

    if (req.form.count("mic_gain")) {
        cfg_.mic_gain_db = ClampInt(std::atoi(set_str("mic_gain").c_str()), -20, 40);
    }
    if (req.form.count("vad_threshold")) {
        cfg_.vad_threshold =
            ClampFloat(static_cast<float>(std::atof(set_str("vad_threshold").c_str())), 0.0f, 1.0f);
    }
    if (req.form.count("vad_pre_gate_db")) {
        cfg_.vad_pre_gate_db =
            ClampDouble(std::atof(set_str("vad_pre_gate_db").c_str()), -120.0, 0.0);
    }
    if (req.form.count("kws_preroll_frames")) {
        cfg_.kws_preroll_frames = ClampInt(std::atoi(set_str("kws_preroll_frames").c_str()), 1, 50);
    }
    if (req.form.count("tx_resume_guard_ms")) {
        cfg_.tx_resume_guard_ms =
            ClampInt(std::atoi(set_str("tx_resume_guard_ms").c_str()), 0, 2000);
    }
    if (req.form.count("continuous_mode")) {
        const std::string mode = set_str("continuous_mode");
        if (mode == "followup" || mode == "always") {
            cfg_.continuous_mode = mode;
        }
    }
    if (req.form.count("session_idle_timeout_s")) {
        cfg_.session_idle_timeout_s =
            ClampInt(std::atoi(set_str("session_idle_timeout_s").c_str()), 0, 3600);
    }
    if (req.form.count("first_turn_window_ms")) {
        cfg_.first_turn_window_ms = ClampInt(
            std::atoi(set_str("first_turn_window_ms").c_str()), 0, 60000);
    }
    if (req.form.count("followup_window_ms")) {
        cfg_.followup_window_ms = ClampInt(
            std::atoi(set_str("followup_window_ms").c_str()), 0, 60000);
    }
    cfg_.uplink_vad_gate = req.form.count("uplink_vad_gate") > 0;
    if (req.form.count("uplink_open_ms")) {
        cfg_.uplink_open_ms =
            ClampInt(std::atoi(set_str("uplink_open_ms").c_str()), 0, 5000);
    }
    if (req.form.count("uplink_preroll_ms")) {
        cfg_.uplink_preroll_ms =
            ClampInt(std::atoi(set_str("uplink_preroll_ms").c_str()), 0, 3000);
    }
    if (req.form.count("uplink_max_turn_ms")) {
        cfg_.uplink_max_turn_ms =
            ClampInt(std::atoi(set_str("uplink_max_turn_ms").c_str()), 0, 120000);
    }

    // Snapshot under the lock, then release before disk I/O and the user
    // callback (which posts an event) so neither runs holding config_mutex_.
    Config snapshot = cfg_;
    cfg_lock.unlock();
    bool ok = SaveConfigFile(config_path_, snapshot);
    if (on_config_saved_) {
        on_config_saved_(snapshot);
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
    if (!aec_calib_start_) {
        res.body = "{\"ok\":false,\"error\":\"calibration unavailable\"}";
        return;
    }
    // Start asynchronously: the calibration itself runs on the app's worker
    // thread, so this endpoint must not block the HTTP thread for ~12 s.
    std::string error;
    aec_calib_start_(&error);
    cJSON* root = cJSON_CreateObject();
    const bool started = error.empty();
    cJSON_AddBoolToObject(root, "ok", started);
    cJSON_AddBoolToObject(root, "started", started);
    if (!started) {
        cJSON_AddStringToObject(root, "error", error.c_str());
    }
    char* str = cJSON_PrintUnformatted(root);
    res.body = str ? str : "{\"ok\":false}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
}

void ConfigServer::HandlePostAecTest(const HttpRequest& req, HttpResponse& res) {
    res.content_type = "application/json";
    if (!aec_self_test_) {
        res.body = "{\"ok\":false,\"error\":\"test unavailable\"}";
        return;
    }
    int seconds = 10;
    auto it = req.form.find("seconds");
    if (it != req.form.end()) {
        seconds = std::atoi(it->second.c_str());
    }
    if (seconds < 1) seconds = 1;
    if (seconds > 30) seconds = 30;
    auto sig = req.form.find("signal");
    const bool use_prompt = (sig != req.form.end() && sig->second == "prompt");
    aec_self_test_(seconds, use_prompt);
    res.body = std::string("{\"ok\":true,\"seconds\":") + std::to_string(seconds) +
               ",\"signal\":\"" + (use_prompt ? "prompt" : "noise") + "\"}";
}

void ConfigServer::HandlePostAecDelay(const HttpRequest& req, HttpResponse& res) {
    res.content_type = "application/json";
    auto it = req.form.find("ms");
    if (it == req.form.end()) {
        res.status = 400;
        res.body = "{\"ok\":false,\"error\":\"missing ms\"}";
        return;
    }
    int ms = std::atoi(it->second.c_str());
    if (ms < 0) ms = 0;
    if (ms > 2000) ms = 2000;
    if (aec_delay_setter_) {
        ms = aec_delay_setter_(ms);
    }
    res.body = std::string("{\"ok\":true,\"aec_render_delay_ms\":") +
               std::to_string(ms) + "}";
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

void ConfigServer::HandleWifiStatus(const HttpRequest& req, HttpResponse& res) {
    (void)req;
    res.content_type = "application/json";
    res.body = wifi_status_provider_ ? wifi_status_provider_()
                                     : "{\"available\":false}";
}

void ConfigServer::HandlePostWifiConnect(const HttpRequest& req, HttpResponse& res) {
    res.content_type = "application/json";
    auto get = [&req](const char* key) {
        auto it = req.form.find(key);
        return it != req.form.end() ? it->second : std::string();
    };
    std::string ssid = get("ssid");
    if (ssid.empty()) {
        res.body = "{\"ok\":false,\"error\":\"missing ssid\"}";
        return;
    }
    if (!wifi_connect_cb_) {
        res.body = "{\"ok\":false,\"error\":\"wifi unavailable\"}";
        return;
    }
    // Remember the credentials in config.json so the web page can show them on
    // the next visit (the system store owns the real network config). The
    // mutation is snapshotted under the config mutex and the (potentially
    // blocking) connect callback runs after it is released.
    Config snapshot;
    std::string password;
    {
        auto cfg_lock = LockConfig(cfg_mutex_);
        cfg_.wifi_ssid = ssid;
        if (req.form.count("password")) {
            cfg_.wifi_password = get("password");
        }
        password = cfg_.wifi_password;
        snapshot = cfg_;
    }
    if (!config_path_.empty()) {
        SaveConfigFile(config_path_, snapshot);
    }
    std::string err = wifi_connect_cb_(ssid, password, false);
    if (!err.empty()) {
        res.body = "{\"ok\":false,\"error\":\"" + err + "\"}";
        return;
    }
    res.body = "{\"ok\":true}";
}

void ConfigServer::HandlePostWifiAp(const HttpRequest& req, HttpResponse& res) {
    res.content_type = "application/json";
    auto it = req.form.find("enable");
    if (it == req.form.end()) {
        res.body = "{\"ok\":false,\"error\":\"missing enable\"}";
        return;
    }
    bool enable = (it->second == "1" || it->second == "true");
    if (!wifi_ap_cb_) {
        res.body = "{\"ok\":false,\"error\":\"wifi unavailable\"}";
        return;
    }
    bool ok = wifi_ap_cb_(enable);
    res.body = ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"AP 操作失败\"}";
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
        volume_setter_(vol);  // the app clamps to max_volume
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    // Report the effective value (the app's max_volume ceiling and the system
    // volume step mapping may both change it from the requested value).
    cJSON_AddNumberToObject(root, "volume", CurrentVolume());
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
         << "<tr><th>连续对话</th><td id=\"followup\">-</td></tr>"
         << "<tr><th>唤醒引擎</th><td id=\"kwsready\">-</td></tr>"
         << "<tr><th>唤醒次数</th><td id=\"wakecnt\">0</td></tr>"
         << "<tr><th>最近唤醒</th><td id=\"wakeago\">未唤醒</td></tr>"
         << "<tr><th id=\"miclabel\">Mic 电平</th><td><div class=\"meter\">"
            "<span id=\"micbar\" style=\"background:#1E88E5\"></span></div>"
            "<span id=\"micv\">0%</span>"
            "<div id=\"capinfo\" style=\"color:#666;font-size:12px;margin-top:4px\">-</div>"
            "</td></tr>"
         << "<tr><th>音量</th><td><input type=\"range\" id=\"vol\" min=\"0\" max=\"100\" "
            "value=\"50\"><span id=\"volv\">50%</span></td></tr>"
            "<tr><th>AEC 延迟</th><td><span id=\"aecdelay\">-</span> ms</td></tr>"
             "<tr><th>调参（唤醒/VAD）</th>"
             "<td id=\"tuning\">含义见配置页 · mic_gain <span id=\"t_mic\">-</span>dB · "
             "VAD阈值 <span id=\"t_vad\">-</span> · 预门控 <span id=\"t_pregate\">-</span> dBFS · "
             "预滚 <span id=\"t_preroll\">-</span>帧</td></tr>"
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
            "if(!j.ok||!j.started){cr.textContent='启动失败: '+(j.error||'');cb.disabled=false;return;}"
            "const poll=setInterval(()=>{"
            "fetch('/api/status').then(r=>r.json()).then(s=>{"
            "if(s.aec_calibrating)return;"
            "clearInterval(poll);"
            "if(s.aec_calib_result>=0){cr.textContent='完成: '+s.aec_calib_result+' ms';"
            "document.getElementById('aecdelay').textContent=s.aec_calib_result;"
            "}else{cr.textContent='失败: '+(s.aec_calib_error||'');}"
            "cb.disabled=false;}).catch(()=>{clearInterval(poll);cr.textContent='失败';cb.disabled=false;});"
            "},1000);}).catch(()=>{cr.textContent='失败';cb.disabled=false;});};"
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
            "setHtml('followup',j.uplink_gate_open?'<span class=\"ok\">正在上传语音</span>':"
            "((j.followup_remaining_ms||0)>0?'追问窗口 '"
            "+Math.ceil((j.followup_remaining_ms||0)/1000)+'s':'未开麦'));"
            "const l=j.mic_level||0;setText('micv',l+'%');"
            "document.getElementById('micbar').style.width=l+'%';"
            "setText('miclabel',j.capture_4mic?'Mic 电平（uni4mic）':'Mic 电平');"
            "setText('capinfo',j.capture||'-');"
            "setText('wakecnt',j.wake_count||0);"
            "setHtml('kwsready',j.kws_ready?'<span class=\"ok\">已就绪</span>':'<span class=\"bad\">未就绪</span>');"
            "setText('wakeago',(j.wake_ago_s>=0)?(j.wake_ago_s+' 秒前'):'未唤醒');"
            "v.max=(j.max_volume!=null?j.max_volume:100);"
            "if(document.activeElement!==v){const vol=j.volume||0;"
            "v.value=vol;vv.textContent=vol+'%';}"
            "setText('aecdelay',j.aec_render_delay_ms!=null?j.aec_render_delay_ms:'-');"
            "setText('t_mic',j.mic_gain!=null?j.mic_gain:'-');"
            "setText('t_vad',j.vad_threshold!=null?j.vad_threshold:'-');"
            "setText('t_pregate',j.vad_pre_gate_db!=null?j.vad_pre_gate_db:'-');"
            "setText('t_preroll',j.kws_preroll_frames!=null?j.kws_preroll_frames:'-');"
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
         << "<p><a href=\"/\">返回配置</a> | <a href=\"/chat\">对话</a>"
#if XZ_ENABLE_LOG_PAGE
         << " | <a href=\"/log\">日志</a>"
#endif
         << " | <a href=\"/status\">刷新</a></p></body></html>";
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

#if XZ_ENABLE_LOG_PAGE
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
#endif  // XZ_ENABLE_LOG_PAGE

}  // namespace xzcli
