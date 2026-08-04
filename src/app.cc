#include "app.h"

#include <termios.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "cJSON.h"
#include "log.h"
#include "mcp/media_player_impl.h"
#include "mcp/bluetooth.h"
#include "mcp/tools/bluetooth_tool.h"
#include "mcp/tools/music_tool.h"
#include "mcp/tools/volume_tool.h"

namespace xzcli {

namespace {
// After this many consecutive silent frames in the idle state (60 ms each)
// we reset the wake-word detector. While the neural KWS is gated by the VAD we
// don't feed silence to it, so resetting here both clears stale decoder state
// (avoiding false triggers) and prevents any feature backlog from building up.
constexpr int kKwsResetAfterSilentFrames = 15;  // ~0.9 s

// Fallback emotion label -> emoji mapping (used when the "llm" message carries
// an emotion label but no emoji text).
std::string EmotionToEmoji(const std::string& emotion) {
    static const struct {
        const char* name;
        const char* emoji;
    } kMap[] = {
        {"happy", "\xF0\x9F\x99\x82"},    // 🙂
        {"satisfied", "\xF0\x9F\x98\x8A"}, // 😊
        {"pleased", "\xF0\x9F\x98\x84"},  // 😄
        {"neutral", "\xF0\x9F\x98\x90"},  // 😐
        {"calm", "\xF0\x9F\x98\x8C"},     // 😌
        {"sad", "\xF0\x9F\x98\xA2"},      // 😢
        {"angry", "\xF0\x9F\x98\xA0"},    // 😠
        {"surprised", "\xF0\x9F\x98\xB2"},// 😲
        {"fear", "\xF0\x9F\x98\xA8"},     // 😨
    };
    for (const auto& e : kMap) {
        if (emotion == e.name) {
            return e.emoji;
        }
    }
    return std::string();
}
}  // namespace

App::App(const Config& config) : config_(config) {}

App::~App() {
    running_ = false;
    if (poll_thread_.joinable()) poll_thread_.join();
    if (keyboard_thread_.joinable()) keyboard_thread_.join();
    if (encoder_thread_.joinable()) encoder_thread_.join();
    if (audio_) {
        audio_->Stop();
    }
}

void App::SetState(DeviceState s) {
    state_ = s;
    const char* names[] = {"idle", "connecting", "listening", "speaking", "aborting"};
    fprintf(stderr, "\r[state] %s\n", names[static_cast<int>(s)]);
}

void App::InitAudio() {
    if (!config_.use_audio) {
        fprintf(stderr, "[app] audio disabled; running headless\n");
        return;
    }
    audio_ = CreateAudioIO();
    if (!config_.input_device.empty() || !config_.output_device.empty()) {
        audio_->SetDevices(config_.input_device, config_.output_device);
    }
    if (config_.playback_rate > 0) {
        audio_->SetPlaybackRate(config_.playback_rate);
    }
    if (!audio_->Init(config_.sample_rate, config_.sample_rate * config_.frame_duration_ms / 1000)) {
        fprintf(stderr, "[app] audio init failed; running without audio\n");
        audio_.reset();
        return;
    }
    audio_->SetCaptureCallback([this](const int16_t* data, size_t samples) {
        AudioCaptureHandler(data, samples);
    });

    if (config_.use_aec) {
        aec_ = std::make_unique<Aec>();
        if (!aec_->Init(config_.sample_rate, config_.frame_duration_ms)) {
            fprintf(stderr, "[app] AEC3 init failed; continuing without AEC\n");
            aec_.reset();
        } else {
            fprintf(stderr, "[app] AEC3 enabled (%d Hz, %d ms)\n", config_.sample_rate,
                    config_.frame_duration_ms);
        }
    }

    encoder_ = std::make_unique<OpusCodec>();
    if (!encoder_->InitEncoder(config_.sample_rate, config_.frame_duration_ms)) {
        fprintf(stderr, "[app] opus encoder init failed\n");
        encoder_.reset();
    }
    decode_codec_ = std::make_unique<OpusCodec>();
    // Initialize the decode codec; the server may negotiate a different
    // downlink sample rate, so (re)initialize on server hello if needed.
    if (!decode_codec_->InitDecoder(config_.sample_rate)) {
        XZ_LOGE("[app] opus decoder init failed (%d Hz)", config_.sample_rate);
    }
}

void App::InitProtocol() {
    protocol_ = std::make_unique<Protocol>();
    protocol_->OnIncomingAudio([this](std::unique_ptr<AudioStreamPacket> packet) {
        if (!audio_) {
            XZ_LOGW("[app] incoming audio but audio_=null, dropping (len=%zu)",
                    packet->payload.size());
            return;  // headless mode: drop audio
        }
        std::lock_guard<std::mutex> lock(decoder_mutex_);
        // Re-init the decoder if the server changed the downlink sample rate.
        if (packet->sample_rate > 0 &&
            packet->sample_rate != decode_codec_->decoder_sample_rate()) {
            if (!decode_codec_->InitDecoder(packet->sample_rate)) {
                XZ_LOGE("[app] re-init decoder failed @ %d Hz", packet->sample_rate);
                return;
            }
        }
        if (!decode_codec_->Decode(packet->payload.data(), packet->payload.size(), decode_pcm_)) {
            XZ_LOGE("[app] opus decode failed (len=%zu)", packet->payload.size());
            return;
        }
        if (decode_pcm_.empty()) {
            return;
        }
        XZ_LOGD("[app] decoded %zu samples -> audio_->Play", decode_pcm_.size());
        audio_->Play(decode_pcm_.data(), decode_pcm_.size());
        // Feed far-end signal to AEC so it can cancel the echo.
        if (aec_) {
            for (size_t off = 0; off + aec_->frame_samples() <= decode_pcm_.size();
                 off += aec_->frame_samples()) {
                aec_->ProcessRender(decode_pcm_.data() + off, aec_->frame_samples());
            }
        }
    });
    protocol_->OnIncomingJson([this](const cJSON* root) { HandleServerJson(root); });
    protocol_->OnDisconnected([this]() {
        fprintf(stderr, "\n[app] disconnected from server\n");
        SetState(DeviceState::kIdle);
    });
}

// Initializes the MCP server + media player (dependency injection).
// Media player is constructed first, then injected into the MCP tools.
void App::InitMcp() {
    mcp_server_ = std::make_unique<McpServer>();

    // The media player needs an audio output device; if none (headless) we
    // still create it but it will silently drop PCM (OutputLoop guarded).
    media_player_ = std::make_unique<MediaPlayer>(audio_.get());

    // Register music tools.
    MusicTools music_tools(media_player_.get());
    music_tools.Register(*mcp_server_);

    // Register volume tools (speaker playback volume).
    VolumeTools volume_tools(audio_.get());
    volume_tools.Register(*mcp_server_);

    // Register Bluetooth tools (adapter/pairing/scan). On the APK this drives
    // the real BluetoothAdapter via JNI; on the CLI it reports "not available".
    bluetooth_ = CreateBluetoothController();
    BluetoothTools bluetooth_tools(bluetooth_.get());
    bluetooth_tools.Register(*mcp_server_);
    if (bluetooth_ && bluetooth_->Available()) {
        XZ_LOGI("[bt] controller ready: %s", bluetooth_->StatusJson().c_str());
    } else {
        XZ_LOGI("[bt] controller not available (stub)");
    }

    // Send MCP replies back over the WebSocket transport.
    mcp_server_->OnReply([this](const std::string& reply) {
        if (protocol_) {
            protocol_->SendMcpMessage(reply);
        }
    });
}

void App::HandleServerJson(const cJSON* root) {
    const cJSON* type = cJSON_GetObjectItem(root, "type");
    if (type == nullptr || !cJSON_IsString(type)) {
        return;
    }
    std::string t = type->valuestring;
    if (t == "mcp") {
        // MCP: payload is JSON-RPC 2.0.
        if (mcp_server_) {
            const cJSON* payload = cJSON_GetObjectItem(root, "payload");
            if (payload != nullptr) {
                mcp_server_->HandleMessage(payload);
            }
        }
        return;
    }
    if (t == "tts") {
        const cJSON* st = cJSON_GetObjectItem(root, "state");
        if (st != nullptr && cJSON_IsString(st)) {
            if (std::strcmp(st->valuestring, "start") == 0) {
                SetState(DeviceState::kSpeaking);
                // Pause music while the assistant speaks; the R1 has a single
                // speaker, so the two cannot overlap.
                if (media_player_ && media_player_->Active()) {
                    media_player_->Pause();
                }
            } else if (std::strcmp(st->valuestring, "stop") == 0) {
                SetState(DeviceState::kIdle);
                if (media_player_ && media_player_->Active()) {
                    media_player_->Resume();
                }
            } else if (std::strcmp(st->valuestring, "sentence_start") == 0) {
                // The assistant's reply text arrives in TTS sentence_start
                // messages. (The "llm" message only carries the emotion; its
                // "text" field is the emotion emoji, not the reply.)
                const cJSON* text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text)) {
                    fprintf(stderr, "\n[llm] %s\n", text->valuestring);
                    std::lock_guard<std::mutex> lock(chat_mutex_);
                    chat_history_.push_back({"assistant", text->valuestring});
                    chat_done_ = chat_history_.size();
                }
            }
        }
    } else if (t == "stt") {
        const cJSON* text = cJSON_GetObjectItem(root, "text");
        if (cJSON_IsString(text)) {
            fprintf(stderr, "\n[asr] %s\n", text->valuestring);
        }
    } else if (t == "llm") {
        // The "llm" message carries the emotion for display, e.g.
        // {"type":"llm","text":"🙂","emotion":"happy"}. Attach the emotion
        // emoji to the most recent user message so the chat page can show it
        // next to the "我" bubble.
        std::string emoji;
        const cJSON* text = cJSON_GetObjectItem(root, "text");
        if (cJSON_IsString(text)) {
            emoji = text->valuestring;
        }
        const cJSON* emotion = cJSON_GetObjectItem(root, "emotion");
        if (cJSON_IsString(emotion)) {
            fprintf(stderr, "\n[emotion] %s\n", emotion->valuestring);
            if (emoji.empty()) {
                emoji = EmotionToEmoji(emotion->valuestring);
            }
        }
        if (!emoji.empty()) {
            std::lock_guard<std::mutex> lock(chat_mutex_);
            for (auto it = chat_history_.rbegin(); it != chat_history_.rend(); ++it) {
                if (it->role == "user") {
                    it->emotion = emoji;
                    break;
                }
            }
        }
    } else if (t == "system") {
        const cJSON* cmd = cJSON_GetObjectItem(root, "command");
        if (cmd != nullptr && cJSON_IsString(cmd) && std::strcmp(cmd->valuestring, "reboot") == 0) {
            fprintf(stderr, "[app] server requested reboot, ignoring\n");
        }
    } else if (t == "alert") {
        const cJSON* msg = cJSON_GetObjectItem(root, "message");
        const cJSON* status = cJSON_GetObjectItem(root, "status");
        fprintf(stderr, "\n[alert] %s: %s\n",
                status && cJSON_IsString(status) ? status->valuestring : "",
                msg && cJSON_IsString(msg) ? msg->valuestring : "");
    } else {
        fprintf(stderr, "[server] %s\n", t.c_str());
    }
}

void App::StartWakeWord() {
    if (wake_word_ == nullptr) {
        return;
    }
    wake_word_->SetDetectedCallback([this](const std::string& ww) {
        fprintf(stderr, "\n[wake] detected: %s\n", ww.c_str());
        if (state_ == DeviceState::kIdle) {
            StartListening();
        }
    });
    wake_word_enabled_ = true;
}

void App::StopWakeWord() {
    wake_word_enabled_ = false;
}

void App::AudioCaptureHandler(const int16_t* data, size_t samples) {
    // Run AEC first so the VAD and the wake-word KWS see echo-cancelled audio
    // (same order as the ESP32 AFE: AEC -> VAD). Without this the device's own
    // TTS/music echo would be picked up by the mic and counted as speech.
    std::vector<int16_t> buf(data, data + samples);
    if (aec_) {
        for (size_t off = 0; off + aec_->frame_samples() <= buf.size();
             off += aec_->frame_samples()) {
            aec_->ProcessCapture(buf.data() + off, aec_->frame_samples());
        }
    }

    // Local VAD + mic level meter, driven from the (echo-cancelled) PCM.
    vad_.Process(buf.data(), buf.size());

    if (state_ == DeviceState::kListening) {
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        pcm_queue_.insert(pcm_queue_.end(), buf.begin(), buf.end());
        return;
    }

    // Idle: wake-word only, gated by the VAD. The neural KWS is only fed while
    // speech is present, which is where almost all of its CPU cost goes; during
    // silence we skip it entirely. After a sustained silence we also reset the
    // detector so stale decoder state can't cause a false trigger or a decode
    // backlog when speech resumes.
    if (wake_word_enabled_ && state_ == DeviceState::kIdle) {
        if (vad_.speaking()) {
            wake_word_->Feed(buf.data(), buf.size());
            idle_silent_frames_ = 0;
        } else if (++idle_silent_frames_ > kKwsResetAfterSilentFrames) {
            wake_word_->Reset();
        }
    }
}

void App::RunEncoderLoop() {
    const size_t frame_samples =
        static_cast<size_t>(config_.sample_rate) * config_.frame_duration_ms / 1000;
    std::vector<int16_t> frame;
    frame.reserve(frame_samples);

    while (running_) {
        int16_t sample;
        {
            std::lock_guard<std::mutex> lock(pcm_mutex_);
            if (pcm_queue_.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            sample = pcm_queue_.front();
            pcm_queue_.erase(pcm_queue_.begin());
        }
        frame.push_back(sample);
        if (frame.size() == frame_samples) {
            if (encoder_) {
                std::vector<uint8_t> opus;
                if (encoder_->Encode(frame.data(), frame.size(), opus) && !opus.empty()) {
                    auto packet = std::make_unique<AudioStreamPacket>();
                    packet->sample_rate = config_.sample_rate;
                    packet->frame_duration = config_.frame_duration_ms;
                    packet->timestamp = 0;
                    packet->payload = std::move(opus);
                    protocol_->SendAudio(std::move(packet));
                }
            }
            frame.clear();
        }
    }
}

void App::StartListening() {
    if (state_ != DeviceState::kIdle && state_ != DeviceState::kSpeaking) {
        return;
    }
    if (protocol_ == nullptr || !protocol_->IsConnected()) {
        fprintf(stderr, "[app] not connected to server\n");
        return;
    }
    if (state_ == DeviceState::kSpeaking) {
        protocol_->SendAbortSpeaking();
    }
    // Buffer the mic audio already arriving before the listen command lands.
    SetState(DeviceState::kListening);
    protocol_->SendStartListening(kListeningModeAutoStop);
    audio_->FlushPlayback();
}

void App::StopListening() {
    if (state_ != DeviceState::kListening) {
        return;
    }
    protocol_->SendStopListening();
    SetState(DeviceState::kIdle);
    vad_.Reset();
    std::lock_guard<std::mutex> lock(pcm_mutex_);
    pcm_queue_.clear();
}

bool App::SendChatText(const std::string& text) {
    if (protocol_ == nullptr || !protocol_->IsConnected()) {
        fprintf(stderr, "[chat] not connected to server\n");
        return false;
    }
    // Record the user message, then forward it to the server.
    {
        std::lock_guard<std::mutex> lock(chat_mutex_);
        chat_history_.push_back({"user", text});
        chat_done_ = chat_history_.size();
    }
    fprintf(stderr, "[chat] user: %s\n", text.c_str());
    return protocol_->SendTextMessage(text);
}

void App::ProtocolPollLoop() {
    bool ever_connected = false;
    while (running_) {
        if (protocol_ == nullptr) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        if (protocol_->IsConnected()) {
            ever_connected = true;
            if (!protocol_->Poll(50)) {
                fprintf(stderr, "\n[app] connection lost\n");
                SetState(DeviceState::kIdle);
                // Fall through to reconnect below.
            } else {
                continue;
            }
        }
        // Not connected (initial connect failed, or was dropped): retry.
        if (running_) {
            fprintf(stderr, "[app] reconnecting to %s...\n", config_.server_url.c_str());
            SetState(DeviceState::kConnecting);
            std::this_thread::sleep_for(std::chrono::seconds(3));
            if (running_ && protocol_->Connect(config_.server_url, config_.token,
                                               config_.device_id, config_.client_id,
                                               config_.protocol_version)) {
                fprintf(stderr, "[app] reconnected\n");
                SetState(DeviceState::kIdle);
            }
        }
    }
}

void App::KeyboardLoop() {
    // Put stdin into raw mode for space-bar handling.
    termios oldt, newt;
    tcgetattr(STDIN_FILENO, &oldt);
    newt = oldt;
    newt.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
    tcsetattr(STDIN_FILENO, TCSANOW, &newt);

    while (running_) {
        char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n <= 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (c == ' ') {
            if (state_ == DeviceState::kListening) {
                StopListening();
            } else {
                StartListening();
            }
        } else if (c == 'q') {
            running_ = false;
            break;
        }
    }
    tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
}

int App::Run() {
    // Apply the configured verbosity before any engine log lines. Clamp so a
    // bad config value can't index out of range in the logger.
    int level = config_.log_level;
    if (level < static_cast<int>(LogLevel::kError)) {
        level = static_cast<int>(LogLevel::kError);
    }
    if (level > static_cast<int>(LogLevel::kDebug)) {
        level = static_cast<int>(LogLevel::kDebug);
    }
    SetLogLevel(static_cast<LogLevel>(level));

    fprintf(stderr, "xiaozhi-cli: server=%s\n", config_.server_url.c_str());

    // Start the HTTP config server first so the device can be configured even
    // before connecting to the xiaozhi server.
    if (config_.http_port > 0) {
        if (config_.config_path.empty()) {
            config_.config_path = "xiaozhi_config.json";
        }
        http_server_ = std::make_unique<HttpServer>(config_.http_port);
        config_server_ = std::make_unique<ConfigServer>(config_.config_path, config_);
        config_server_->Attach(*http_server_);
        config_server_->OnConfigSaved([this](const Config& cfg) {
            fprintf(stderr, "\n[config] saved by web UI; server_url=%s\n",
                    cfg.server_url.c_str());
        });
        config_server_->SetStatusProvider([this](std::string& conn, std::string& sid,
                                                 std::string& detail) {
            if (protocol_ != nullptr && protocol_->IsConnected()) {
                conn = "已连接";
                sid = protocol_->session_id();
            } else {
                conn = "未连接";
            }
            switch (state_.load()) {
                case DeviceState::kIdle: detail = "空闲"; break;
                case DeviceState::kConnecting: detail = "连接中"; break;
                case DeviceState::kListening: detail = "聆听中"; break;
                case DeviceState::kSpeaking: detail = "播报中"; break;
                case DeviceState::kAborting: detail = "中断中"; break;
            }
        });
        config_server_->SetChatSender([this](const std::string& text) {
            return SendChatText(text);
        });
        config_server_->SetChatHistoryProvider([this]() {
            std::vector<std::array<std::string, 3>> out;
            std::lock_guard<std::mutex> lock(chat_mutex_);
            for (const auto& e : chat_history_) {
                out.push_back({e.role, e.text, e.emotion});
            }
            return out;
        });
        config_server_->SetMusicStatusProvider([this]() {
            if (!media_player_ || !media_player_->Active()) {
                return std::string();
            }
            const char* state = "播放中";
            if (media_player_->State() == IMediaPlayer::PlayerState::kPaused) {
                state = "已暂停";
            }
            std::string url = media_player_->CurrentUrl();
            size_t slash = url.find_last_of('/');
            std::string name = (slash != std::string::npos) ? url.substr(slash + 1) : url;
            return std::string(state) + " · " + name;
        });
        config_server_->SetInputStatusProvider([this](bool& vad, int& level) {
            // While the device itself is playing TTS, don't report "someone is
            // speaking": the mic hears our own output. The VAD still runs (post
            // AEC) for the wake-word gate in idle.
            vad = state_.load() == DeviceState::kSpeaking ? false : vad_.speaking();
            level = vad_.level();
        });
        // Volume control: the web UI slider drives the software playback volume.
        config_server_->SetVolumeGetter([this]() {
            return audio_ ? audio_->Volume() : 20;
        });
        config_server_->SetVolumeSetter([this](int vol) {
            if (audio_) {
                audio_->SetVolume(vol);
            }
        });
        if (http_server_->Start()) {
            fprintf(stderr, "[config] web UI: http://0.0.0.0:%d/\n", config_.http_port);
        } else {
            fprintf(stderr, "[config] failed to bind HTTP port %d\n", config_.http_port);
            http_server_.reset();
        }
    }

    InitAudio();
    InitProtocol();
    InitMcp();
    if (!config_.wake_word_model.empty()) {
        wake_word_ = WakeWordEngine::Create();
        std::vector<std::string> keywords;
        if (!config_.wake_word.empty()) {
            keywords.push_back(config_.wake_word);
        }
        if (!wake_word_->Init(config_.wake_word_model, config_.sample_rate, keywords)) {
            fprintf(stderr, "[app] wake word init failed; continuing without it\n");
            wake_word_.reset();
        } else {
            fprintf(stderr, "[app] wake word engine ready: %s\n",
                    config_.wake_word.c_str());
            StartWakeWord();
        }
    }
    // Neural VAD (energy pre-gate + Silero). Falls back to energy-only if the
    // model is missing or sherpa-onnx was not compiled in.
    if (!config_.vad_model.empty()) {
        vad_.Init(config_.vad_model, config_.sample_rate, config_.frame_duration_ms);
    }

    // Start the poll thread first; it performs the initial connect and all
    // reconnects automatically (also handles server-not-ready right after boot).
    poll_thread_ = std::thread(&App::ProtocolPollLoop, this);
    encoder_thread_ = std::thread(&App::RunEncoderLoop, this);
    if (config_.use_keyboard) {
        keyboard_thread_ = std::thread(&App::KeyboardLoop, this);
    }

    if (audio_) {
        audio_->Start();
        audio_started_ = true;
    }

    fprintf(stderr, "\nReady. Press SPACE to talk, q to quit.\n");
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}

}  // namespace xzcli
