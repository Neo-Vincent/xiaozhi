#include "app.h"

#include <termios.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#include "cJSON.h"
#include "log.h"
#include "mcp/media_player_impl.h"
#include "mcp/bluetooth.h"
#include "mcp/tools/aec_tool.h"
#include "mcp/tools/bluetooth_tool.h"
#include "mcp/tools/led_tool.h"
#include "mcp/tools/music_tool.h"
#include "mcp/tools/volume_tool.h"
#include "wifi.h"

namespace xzcli {

namespace {
// Max mic PCM buffered for upload (whole frames only). Real-time audio is
// dropped oldest-first instead of blocking the capture path (ESP32 behaviour).
constexpr size_t kMaxPcmQueueSamples = 16000 * 10;  // ~10 s of backlog

// (KWS pre-roll window length is now a config value: kws_preroll_frames,
// default 10 frames x 60 ms = 600 ms. The old hardcoded kKwsPrerollFrames here
// was replaced so it can be tuned on-device without recompiling.)

// Session end: like the ESP32 (Protocol::IsTimeout), a continuous session ends
// when no server data has arrived for this long (during kListening/kSpeaking).
constexpr int64_t kSessionTimeoutMs = 120 * 1000;

// Music heartbeat interval: the server drops a session after ~120-180 s without
// voice, so while a track plays we ping it (music.playing MCP) well inside that
// window to keep the session alive.
constexpr int64_t kMusicHeartbeatMs = 60 * 1000;

// Wake-over-music rule: when the wake word suspends a playing track, if no
// speech is detected for this long the session ends and the interrupted track
// resumes ("说你好小智 -> 暂停聆听 -> 5s 无声音 -> 继续播放").
constexpr int64_t kMusicInterruptSilenceMs = 5 * 1000;

// Speaking stall: if the server sent tts:start but then no data arrives (a hang
// mid-reply, e.g. a music search that died), the device would otherwise sit in
// kSpeaking until the 120 s session timeout. A real reply never triggers this:
// TTS audio streams continuously, so there is no >20 s gap with zero server
// data (a server-side fetch happens in kListening, after tts:stop).
constexpr int64_t kSpeakingStallMs = 20 * 1000;

// Steady-clock epoch milliseconds.
int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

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

App::App(const Config& config) : config_(config) {
    // Centralized state-change logging: every transition funnels through the
    // state machine, so a single listener records /log entries + stderr.
    state_machine_.AddStateChangeListener([this](DeviceState old_state, DeviceState new_state) {
        fprintf(stderr, "\r[state] %s -> %s\n", StateName(old_state), StateName(new_state));
        if (log_store_) {
            char buf[128];
            snprintf(buf, sizeof(buf), "%s -> %s", StateName(old_state), StateName(new_state));
            log_store_->Add("state", buf);
        }
    });
}

App::~App() {
    running_ = false;
    // Stop the HTTP server FIRST: its thread runs config handlers that touch
    // config_server_/log_store_/media_player_/protocol_, and member destruction
    // order is reverse-declaration (those die before http_server_). Joining here
    // guarantees no handler can touch a destroyed object at shutdown.
    if (http_server_) {
        http_server_->Stop();
    }
    // Long-running MCP tools (AEC calibration, BT scan, music open/stop) run on
    // the McpServer async worker; join it now so no in-flight tool outlives the
    // App members its callback captures.
    if (mcp_server_) {
        mcp_server_->StopAsyncWorker();
    }
    // Background web-UI AEC calibration worker.
    if (aec_calib_thread_.joinable()) {
        aec_calib_thread_.join();
    }
    if (event_thread_.joinable()) event_thread_.join();
    if (keyboard_thread_.joinable()) keyboard_thread_.join();
    if (encoder_thread_.joinable()) encoder_thread_.join();
    if (audio_) {
        audio_->Stop();
    }
    CloseWavDump();
}

namespace {
std::atomic<App*> g_current_app{nullptr};
}  // namespace

App* App::Current() { return g_current_app.load(); }
void App::SetCurrent(App* app) { g_current_app.store(app); }

void App::SetState(DeviceState s) {
    if (state_machine_.TransitionTo(s) && led_) {
        // Mirror the device state onto the LED. TransitionTo also returns true
        // for a same-state no-op, so this re-asserts the scene harmlessly.
        led_->ApplyScene(LedSceneOf(s));
    }
}

void App::PostEvent(const AppEvent& ev) {
    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        event_queue_.push_back(ev);
    }
    event_cv_.notify_one();
}

DeviceState App::IdleOrMusic() const {
    return media_player_ &&
                   media_player_->State() == IMediaPlayer::PlayerState::kPlaying
               ? DeviceState::kMusic
               : DeviceState::kIdle;
}

void App::TouchServerActivity() {
    last_server_activity_ms_.store(NowMs());
}

// Music-playback state observer. Always runs on the event-loop thread: inline
// for changes originating there (MCP music tools, tts pause/resume, session
// end), or queued for the decode thread (natural track end). It drives the
// kMusic state and enforces the TTS/music mutual exclusion. NOTE: it must never
// call media_player_->Stop() (Stop joins the decode thread; calling it from the
// decode thread deadlocks).
void App::OnMediaState(IMediaPlayer::PlayerState ps) {
    if (ps == IMediaPlayer::PlayerState::kPlaying) {
        // A new track is playing (music.play / music.resume). The music command
        // ends the current listening turn: enter kMusic. With the server's
        // tts-before-mcp ordering this normally arrives from kListening (after
        // tts:stop); if it arrives while still speaking (server ordering
        // violated) abort the speech so the two never overlap.
        if (State() == DeviceState::kSpeaking) {
            if (protocol_) {
                protocol_->SendAbortSpeaking();
            }
            if (audio_) {
                audio_->FlushPlayback();
            }
        }
        // The playing track is now the session's activity: any old music that
        // the wake suspended is superseded by this play.
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        session_active_ = true;
        SetState(DeviceState::kMusic);
    } else if (ps == IMediaPlayer::PlayerState::kPaused) {
        // A pause that was not ours (the server's music.pause tool): the track
        // is no longer the active activity. (App-initiated pauses - tts:start,
        // session start, session end - re-set the state explicitly afterwards,
        // so on the same thread this transition is simply overridden.)
        if (State() == DeviceState::kMusic) {
            music_suspended_ = false;
            SetState(DeviceState::kListening);
        }
    } else if (ps == IMediaPlayer::PlayerState::kIdle) {
        // Track stopped (music.stop tool) or ended. The session continues: if
        // we were in kMusic, go back to kListening so the server can decide the
        // next action (music.play / TTS) and the 120 s timeout applies.
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        if (State() == DeviceState::kMusic) {
            SetState(DeviceState::kListening);
        }
    }
}

// Natural end of a track (decoded to EOF): tell the server so it can decide
// whether to play the next track or continue the conversation. The state change
// itself is handled by the OnMediaState observer (kMusic -> kListening). Runs
// on the media decode thread.
void App::OnTrackEnded() {
    XZ_LOGI("[music] track ended naturally: %s", media_player_->CurrentUrl().c_str());
    if (protocol_ == nullptr || !protocol_->IsConnected()) {
        return;
    }
    cJSON* params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "url", media_player_->CurrentUrl().c_str());
    cJSON* payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "jsonrpc", "2.0");
    cJSON_AddStringToObject(payload, "method", "music.finished");
    cJSON_AddItemToObject(payload, "params", params);
    char* str = cJSON_PrintUnformatted(payload);
    if (str != nullptr) {
        protocol_->SendMcpMessage(str);
        cJSON_free(str);
    }
    cJSON_Delete(payload);
}

// Periodic MCP heartbeat sent from the poll thread while a track is playing:
// tells the server music is still playing so its no-voice session timeout does
// not drop the connection mid-track. The server must count this as activity.
void App::SendMusicPlayingHeartbeat() {
    if (protocol_ == nullptr || !protocol_->IsConnected()) {
        return;
    }
    if (!media_player_ ||
        media_player_->State() != IMediaPlayer::PlayerState::kPlaying) {
        return;
    }
    cJSON* params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "state", "playing");
    cJSON_AddStringToObject(params, "url", media_player_->CurrentUrl().c_str());
    cJSON* payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "jsonrpc", "2.0");
    cJSON_AddStringToObject(payload, "method", "music.playing");
    cJSON_AddItemToObject(payload, "params", params);
    char* str = cJSON_PrintUnformatted(payload);
    if (str != nullptr) {
        XZ_LOGI("[music] heartbeat: playing");
        protocol_->SendMcpMessage(str);
        cJSON_free(str);
    }
    cJSON_Delete(payload);
}

// End the current conversation session (server session.end tool / 120s timeout
// / manual space). send_listen_stop is true for the manual path.
// Music rules:
//   - a track playing as the session's activity (kMusic) is paused and the
//     device returns to idle;
//   - music the wake suspended resumes ONLY if the session produced no TTS
//     (false wake / silent session); otherwise it stays paused.
void App::EndSession(bool send_listen_stop, bool force_resume_music) {
    if (State() == DeviceState::kPrompting) {
        // A wake prompt is playing and the session never actually started:
        // abandon it and return to idle. The music it suspended stays paused
        // (the user can say "继续播放" to bring it back).
        wake_prompt_pending_ = false;
        if (prompt_) {
            prompt_->Cancel();
        }
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        session_active_ = false;
        session_had_tts_ = false;
        SetState(IdleOrMusic());
        return;
    }
    if (send_listen_stop && State() == DeviceState::kListening && protocol_ &&
        protocol_->IsConnected()) {
        protocol_->SendStopListening();
    }
    if (audio_) {
        audio_->FlushPlayback();
    }
    vad_.Reset();
    {
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        pcm_queue_.clear();
    }

    if (State() == DeviceState::kMusic) {
        // Ending the session while a track plays: that track was the session's
        // activity, so stop it (leave it paused so "继续播放" can restore it).
        SetState(DeviceState::kIdle);
        if (media_player_ && media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
            media_player_->Pause();
        }
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        session_active_ = false;
        session_had_tts_ = false;
        return;
    }

    // force_resume_music is the wake-over-music 5 s no-speech timeout: the user
    // said the wake word but gave no command, so the interrupted track resumes
    // even if the session produced TTS. Otherwise the old rule applies: the
    // interrupted music resumes only when the session produced no TTS.
    const bool resume = force_resume_music || (music_suspended_ && !session_had_tts_);
    if (resume && media_player_) {
        // Resume() -> observer kPlaying, which re-sets session_active_ and the
        // music flags; we clear them again below since the session is over.
        media_player_->Resume();
    }
    music_suspended_ = false;
    music_paused_by_tts_ = false;
    session_active_ = false;
    session_had_tts_ = false;
    SetState(resume ? DeviceState::kMusic : IdleOrMusic());
}

void App::EndConversation() {
    // Runs on the event-loop thread when called from the server's session.end
    // MCP tool; queue it from any other thread (uniform ownership).
    if (IsEventThread()) {
        EndSession(false);
    } else {
        PostEvent({AppEvent::kEndConversation});
    }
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
    calib_ = std::make_unique<AecCalibrator>(audio_.get());

    if (config_.use_aec || config_.use_ns) {
        aec_ = std::make_unique<Aec>();
        if (!aec_->Init(config_.sample_rate, config_.frame_duration_ms,
                        config_.use_aec)) {
            fprintf(stderr, "[app] AEC/NS init failed; continuing without it\n");
            aec_.reset();
        } else if (config_.use_aec) {
            fprintf(stderr, "[app] AEC3 enabled (%d Hz, %d ms, mic_gain %+ddB)\n",
                    config_.sample_rate, config_.frame_duration_ms,
                    config_.mic_gain_db);
        } else {
            fprintf(stderr, "[app] noise suppression (NS) enabled, no AEC3 "
                    "(%d Hz, %d ms)\n",
                    config_.sample_rate, config_.frame_duration_ms);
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
        TouchServerActivity();
        if (calib_ && calib_->calibrating()) {
            return;  // AEC calibration owns the speaker; drop TTS during it.
        }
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
        // Drive the LED level while the assistant speaks (kSpeaking).
        if (led_) {
            led_->SetLevel(PcmRmsLevel01(decode_pcm_.data(), decode_pcm_.size()));
        }
        // Queue the far-end (TTS) PCM as the AEC render reference. It is fed to
        // the AEC from the capture thread after the echo-path delay (see
        // FeedAecRender), so the reference is time-aligned with the actual
        // speaker echo in the mic capture.
        if (aec_) {
            std::lock_guard<std::mutex> lock(render_mutex_);
            render_queue_.insert(render_queue_.end(), decode_pcm_.begin(),
                                 decode_pcm_.end());
        }
    });
    protocol_->OnIncomingJson([this](const cJSON* root) { HandleServerJson(root); });
    protocol_->OnTraffic([this](bool incoming, const std::string& text) {
        if (log_store_) {
            log_store_->Add(incoming ? "server" : "send", text);
        }
    });
    protocol_->OnDisconnected([this]() { HandleDisconnected(); });
}

// Runs on the event-loop thread when the protocol poll detects the connection
// dropped (Poll() returned false). Clears the session and returns to
// idle/music; music that is playing is local playback and keeps running through
// a reconnect (a server-side session timeout/exit must not cut the song short).
void App::HandleDisconnected() {
    fprintf(stderr, "\n[app] disconnected from server\n");
    // Abnormal drop: clear the session state without auto-resuming the
    // interrupted music (the user can say "继续播放" to bring it back). A
    // pending wake prompt is abandoned too (its done callback finds no pending
    // start below).
    wake_prompt_pending_ = false;
    if (prompt_) {
        prompt_->Cancel();
    }
    music_suspended_ = false;
    music_paused_by_tts_ = false;
    session_active_ = false;
    session_had_tts_ = false;
    // Stop in-flight TTS, but NEVER flush a track that is playing.
    if (audio_ && !(media_player_ &&
                    media_player_->State() == IMediaPlayer::PlayerState::kPlaying)) {
        audio_->FlushPlayback();
    }
    {
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        pcm_queue_.clear();
    }
    // Back to the "not connected" state (idle means CONNECTED and not woken).
    // Music that is playing is local playback and keeps running through the
    // reconnect below.
    SetState(DeviceState::kNotConnected);
    {
        std::lock_guard<std::mutex> lock(render_mutex_);
        render_queue_.clear();
    }
}

// Turns on the open-hotspot provisioning mode. Called from the event-loop
// thread (auto trigger in UpdateProvisioning) and the HTTP thread (manual AP
// on/off buttons on the config page), so it takes provision_mutex_.
void App::EnterProvisioning() {
    if (wifi_ == nullptr || !wifi_->Available()) {
        return;
    }
    // Read the SSID under config_mutex_ BEFORE taking provision_mutex_ so the
    // two locks are never nested (avoids a lock-order inversion with the HTTP
    // thread's WiFi-connect handler).
    std::string ap_ssid;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        ap_ssid = config_.ap_ssid;
    }
    std::lock_guard<std::mutex> lock(provision_mutex_);
    if (ap_provision_active_) {
        return;
    }
    if (!wifi_->EnableAp(ap_ssid)) {
        XZ_LOGW("[wifi] provisioning: enable AP failed");
        return;
    }
    ap_provision_active_ = true;
    ap_provision_started_ms_ = NowMs();
    fprintf(stderr, "[wifi] provisioning hotspot \"%s\" up (open, http://%s:8080)\n",
            ap_ssid.c_str(), wifi_->ApIp().c_str());
}

// Called from the event-loop thread while not connected to drive the auto
// provisioning window: enter it ~20 s after a fresh kNotConnected if there is
// no saved network to connect to, and back off after ap_provision_timeout.
void App::UpdateProvisioning() {
    if (wifi_ == nullptr || !wifi_->Available()) {
        return;
    }
    bool ap_provision = false;
    int ap_provision_timeout = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        ap_provision = config_.ap_provision;
        ap_provision_timeout = config_.ap_provision_timeout;
    }
    if (!ap_provision) {
        return;
    }
    const int64_t now = NowMs();
    std::unique_lock<std::mutex> lock(provision_mutex_);
    if (!ap_provision_active_) {
        if (ap_provision_auto_blocked_) {
            return;
        }
        // First consider auto-enter only after we've been in kNotConnected for
        // a while (a reconnect to a saved network has a chance to come up).
        if (ap_provision_consider_ms_ == 0) {
            ap_provision_consider_ms_ = now;
        }
        if (now - ap_provision_consider_ms_ < 20000) {
            return;
        }
        if (wifi_->HasConfiguredNetworks()) {
            // A network is configured; the reconnect path will keep trying it.
            return;
        }
        ap_provision_consider_ms_ = 0;
        lock.unlock();
        EnterProvisioning();
        return;
    }
    // Active: back off after the configured window if nothing connected.
    const int timeout_ms = ap_provision_timeout * 1000;
    if (timeout_ms > 0 && now - ap_provision_started_ms_ >= timeout_ms) {
        fprintf(stderr, "[wifi] provisioning window (%d s) expired; hotspot off\n",
                ap_provision_timeout);
        ap_provision_auto_blocked_ = true;
        lock.unlock();
        ExitProvisioning();
    }
}

// Turns off the provisioning hotspot. Called when the device connects to the
// server (a network came up) or when the user disables it via the web UI.
void App::ExitProvisioning() {
    if (wifi_ == nullptr || !wifi_->Available()) {
        return;
    }
    std::lock_guard<std::mutex> lock(provision_mutex_);
    if (!ap_provision_active_) {
        return;
    }
    if (wifi_->DisableAp()) {
        fprintf(stderr, "[wifi] provisioning hotspot off\n");
    } else {
        XZ_LOGW("[wifi] provisioning: disable AP failed");
    }
    ap_provision_active_ = false;
    ap_provision_started_ms_ = 0;
}

// Initializes the MCP server + media player (dependency injection).
// Media player is constructed first, then injected into the MCP tools.
void App::InitMcp() {
    mcp_server_ = std::make_unique<McpServer>();

    // The media player needs an audio output device; if none (headless) we
    // still create it but it will silently drop PCM (OutputLoop guarded).
    media_player_ = std::make_unique<MediaPlayer>(audio_.get());

    // Keep the device state machine in sync with music playback and enforce
    // TTS/music mutual exclusion: music.play ends the listening turn (kMusic),
    // tts:start pauses a playing track, and the track's natural end returns to
    // kListening (see OnMediaState / OnTrackEnded). The observer fires on the
    // thread that changed the player (the MCP/poll thread for tools, or the
    // decode thread for a natural track end); dispatch inline when we are on
    // the event-loop thread (preserves the synchronous ordering the music/TTS
    // logic relies on) and queue otherwise.
    media_player_->SetStateObserver([this](IMediaPlayer::PlayerState ps) {
        if (IsEventThread()) {
            OnMediaState(ps);
        } else {
            PostEvent({AppEvent::kMediaState, kListeningModeRealtime, ps});
        }
    });
    media_player_->SetTrackEndedCallback([this]() {
        PostEvent({AppEvent::kTrackEnded});
    });
    // Drive the LED level with the decoded music level while playing (kMusic).
    media_player_->SetLevelObserver([this](float level01) {
        if (led_) {
            led_->SetLevel(level01);
        }
    });
    // Feed the music playback PCM into the AEC render reference (the TTS
    // reference is fed in OnIncomingAudio), so the AEC cancels the music echo
    // from the mic capture. Without this the speaker's music drowns the wake
    // word in the capture, and the VAD gate below cannot tell speech from
    // music. Runs on the media output thread; the queue is mutex-guarded.
    // Gated on AEC3 being active: FeedAecRender drains the queue only when the
    // echo canceller is enabled, so pushing otherwise would grow it unboundedly.
    media_player_->SetRenderReferenceCallback([this](const int16_t* data, size_t samples) {
        if (!aec_ || !aec_->echo_cancellation_enabled()) {
            return;
        }
        if (data == nullptr || samples == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(render_mutex_);
        render_queue_.insert(render_queue_.end(), data, data + samples);
    });

    // Register music tools.
    MusicTools music_tools(media_player_.get());
    music_tools.Register(*mcp_server_);

    // Session control tool: the server calls this when the conversation should
    // end (e.g. the user said goodbye), instead of the device guessing from tts.
    auto* session_end = new McpTool("session.end", "结束当前对话会话（用户明确说再见/拜拜时调用，设备回到待机）。");
    session_end->SetCallback([this](const std::map<std::string, McpArg>&) -> McpResult {
        fprintf(stderr, "\n[session.end] server ended the conversation\n");
        EndConversation();
        return {false, "ok"};
    });
    mcp_server_->RegisterTool(session_end);

    // System volume controller: the Android APK maps the user-facing volume
    // (status-page slider / volume.* MCP tools / physical volume keys) onto the
    // Android system MUSIC stream volume via AudioManager; host/CLI builds
    // report "not available" and fall back to the software playback volume.
    volume_ = CreateVolumeController();
    if (volume_ && volume_->Available()) {
        XZ_LOGI("[volume] system volume controller ready");
        // The system volume is now the single volume knob: disable the OpenSL
        // software scaling so it does not double-attenuate the output.
        if (audio_) {
            audio_->SetVolume(100);
        }
    } else {
        XZ_LOGI("[volume] system volume controller not available (software volume)");
    }

    // Register volume tools (speaker/sys volume).
    VolumeTools volume_tools(volume_.get(), audio_.get());
    volume_tools.Register(*mcp_server_);

    // Register LED tools (master switch + status). The LED itself is created in
    // Run() before the HTTP server so the web UI can control it too.
    if (led_) {
        LedTools led_tools(led_.get(), [this]() { return LedSceneOf(State()); });
        led_tools.Register(*mcp_server_);
    }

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

    // WiFi controller: real WifiManager on the Android APK (AP provisioning
    // mode + the config page's WiFi form); stub on the CLI.
    wifi_ = CreateWifiController();
    if (wifi_ && wifi_->Available()) {
        XZ_LOGI("[wifi] controller ready: %s", wifi_->StatusJson().c_str());
    } else {
        XZ_LOGI("[wifi] controller not available (stub)");
    }

    // AEC calibration tool: lets the assistant (or web UI) re-calibrate the
    // echo-path delay on demand (different devices have different latencies).
    AecTools aec_tools([this](std::string* error) {
        return RunAecCalibration(error);
    });
    aec_tools.Register(*mcp_server_);

    // Send MCP replies back over the WebSocket transport.
    mcp_server_->OnReply([this](const std::string& reply) {
        if (protocol_) {
            protocol_->SendMcpMessage(reply);
        }
    });
}

void App::HandleServerJson(const cJSON* root) {
    TouchServerActivity();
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
                session_had_tts_ = true;
                // Pause music the assistant is about to talk over (the R1 has a
                // single speaker, so TTS and music must never overlap). It is
                // resumed on tts:stop.
                if (media_player_ &&
                    media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
                    media_player_->Pause();
                    music_paused_by_tts_ = true;
                }
                SetState(DeviceState::kSpeaking);
            } else if (std::strcmp(st->valuestring, "stop") == 0) {
                // Continuous session: after the assistant finishes, go back to
                // listening (the conversation stays open until the server's
                // session.end / 120s timeout / manual stop). Only react if we
                // were actually speaking - a music.play during TTS already moved
                // us to kMusic, so a late tts:stop must not disturb the music.
                if (State() == DeviceState::kSpeaking) {
                    // The speaker is no longer playing TTS, so the AEC render
                    // reference must be dropped too. If it lingered (up to the
                    // aec_render_delay_ms reserve), FeedAecRender would keep
                    // feeding "ghost" far-end samples that the echo canceller
                    // thinks are still playing, and it would suppress the
                    // near-end speech that follows (measured on the R1: the ~1.5
                    // s after TTS ended showed the mic output collapsed to
                    // -75 dB). Flush the playback queue to match.
                    {
                        std::lock_guard<std::mutex> lock(render_mutex_);
                        render_queue_.clear();
                    }
                    // Reset the AEC on the capture thread (not here): the
                    // WebRTC APM is not thread-safe. Cleared render reference
                    // plus the reset stop the "ghost far-end" suppression.
                    aec_reset_pending_.store(true);
                    if (audio_) {
                        audio_->FlushPlayback();
                    }
                    if (music_paused_by_tts_) {
                        // The track the TTS interrupted resumes.
                        music_paused_by_tts_ = false;
                        SetState(DeviceState::kMusic);
                        if (media_player_) {
                            media_player_->Resume();
                        }
                    } else {
                        SetState(DeviceState::kListening);
                    }
                }
            } else if (std::strcmp(st->valuestring, "sentence_start") == 0) {
                // The assistant's reply text arrives in TTS sentence_start
                // messages. (The "llm" message only carries the emotion; its
                // "text" field is the emotion emoji, not the reply.)
                const cJSON* text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text)) {
                    fprintf(stderr, "\n[llm] %s\n", text->valuestring);
                    XZ_LOGI("[tts] %s", text->valuestring);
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
            XZ_LOGI("[asr] %s", text->valuestring);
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
        // Runs on the audio capture thread: queue the wake so the state
        // transition happens on the event-loop thread (single state owner).
        PostEvent({AppEvent::kWakeWord});
    });
    wake_word_enabled_ = true;
    kws_ready_.store(true);
}

void App::StopWakeWord() {
    wake_word_enabled_ = false;
    kws_ready_.store(false);
}

// Event-loop thread: rebuild the wake-word engine with the current config
// (wake_word / wake_word_model may have changed via the web UI). The capture
// thread's Feed is serialized by wake_mutex_.
void App::RestartWakeWord() {
    // Snapshot the config and release config_mutex_ before taking wake_mutex_,
    // so this path never nests the two (the capture thread holds wake_mutex_
    // while AppendKwsPreroll briefly takes config_mutex_).
    std::string model, word;
    int sample_rate = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        model = config_.wake_word_model;
        word = config_.wake_word;
        sample_rate = config_.sample_rate;
    }
    std::lock_guard<std::mutex> lock(wake_mutex_);
    // OnConfigSaved now posts this event unconditionally (the comparison used
    // to race on wake_engine_word_ from the HTTP thread); skip the expensive
    // model reload when nothing actually changed.
    if (model == wake_engine_model_ && word == wake_engine_word_) {
        return;
    }
    StopWakeWord();
    wake_word_.reset();
    if (model.empty()) {
        wake_engine_word_.clear();
        wake_engine_model_.clear();
        return;
    }
    wake_word_ = WakeWordEngine::Create();
    if (!wake_word_) {
        return;
    }
    std::vector<std::string> keywords;
    if (!word.empty()) {
        keywords.push_back(word);
    }
    if (!wake_word_->Init(model, sample_rate, keywords)) {
        fprintf(stderr, "[app] wake word reload failed\n");
        wake_word_.reset();
        return;
    }
    wake_engine_word_ = word;
    wake_engine_model_ = model;
    fprintf(stderr, "[app] wake word engine reloaded: %s\n", word.c_str());
    StartWakeWord();
}

void App::OpenWavDump() {
    auto open_one = [this](const std::string& path, FILE*& f, size_t& samples) {
        if (path.empty()) {
            return;
        }
        f = std::fopen(path.c_str(), "wb");
        if (f == nullptr) {
            fprintf(stderr, "[wavdump] cannot open %s\n", path.c_str());
            return;
        }
        // 44-byte RIFF/WAVE header; the data-chunk size field is patched on close.
        const uint8_t header[44] = {
            'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
            'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
            static_cast<uint8_t>(config_.sample_rate & 0xFF),
            static_cast<uint8_t>((config_.sample_rate >> 8) & 0xFF),
            static_cast<uint8_t>((config_.sample_rate >> 16) & 0xFF),
            static_cast<uint8_t>((config_.sample_rate >> 24) & 0xFF),
            0, 0, 0, 0,  // byte rate, patched on close
            2, 0, 16, 0,
            'd', 'a', 't', 'a', 0, 0, 0, 0,  // data size, patched on close
        };
        std::fwrite(header, 1, sizeof(header), f);
        samples = 0;
        fprintf(stderr, "[wavdump] writing mic PCM to %s (%d Hz mono)\n", path.c_str(),
                config_.sample_rate);
    };
    open_one(config_.dump_wav_path, dump_wav_, dump_wav_samples_);
    open_one(config_.dump_raw_wav_path, dump_raw_wav_, dump_raw_wav_samples_);
}

void App::CloseWavDump() {
    auto close_one = [this](FILE*& f, size_t& samples) {
        if (f == nullptr) {
            return;
        }
        std::fflush(f);
        // Patch byte rate (offset 28) and data size (offset 40) with real values.
        const uint32_t byte_rate = static_cast<uint32_t>(config_.sample_rate * 2u);
        const uint32_t data_size = static_cast<uint32_t>(samples * 2u);
        std::fseek(f, 28, SEEK_SET);
        std::fwrite(&byte_rate, 4, 1, f);
        std::fseek(f, 40, SEEK_SET);
        std::fwrite(&data_size, 4, 1, f);
        std::fclose(f);
        f = nullptr;
        fprintf(stderr, "[wavdump] closed (%zu samples, %u bytes)\n", samples, data_size);
    };
    close_one(dump_wav_, dump_wav_samples_);
    close_one(dump_raw_wav_, dump_raw_wav_samples_);
}

void App::FeedAecRender() {
    // NS-only mode has no echo canceller, so there is no render reference to
    // feed (and the render_queue would otherwise just grow and get dropped).
    if (!aec_ || !aec_->echo_cancellation_enabled()) {
        return;
    }
    const size_t fs = aec_->frame_samples();
    if (fs == 0) {
        return;
    }
    // Read the (HTTP-writable) delay/rate before taking render_mutex_ so the
    // two locks are not nested.
    int delay_ms = 0;
    int sample_rate = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        delay_ms = config_.aec_render_delay_ms;
        sample_rate = config_.sample_rate;
    }
    if (delay_ms < 0) delay_ms = 0;
    if (sample_rate <= 0) {
        return;
    }
    const size_t delay = static_cast<size_t>(delay_ms) * sample_rate / 1000;
    aec_render_buf_.resize(fs);
    size_t got = 0;
    {
        std::lock_guard<std::mutex> lock(render_mutex_);
        // Feed the OLDEST render samples past the `delay` reserve: those are the
        // frames decoded `delay` ms ago, i.e. the ones the speaker is playing now
        // (their echo is arriving in this capture frame).
        if (render_queue_.size() > delay) {
            const size_t take = std::min(fs, render_queue_.size() - delay);
            std::copy(render_queue_.begin(), render_queue_.begin() + take,
                      aec_render_buf_.data());
            render_queue_.erase(render_queue_.begin(), render_queue_.begin() + take);
            got = take;
        }
        // Cap the reserve so a render stall can't grow the queue unboundedly.
        const size_t cap = delay + fs * 8;
        if (render_queue_.size() > cap) {
            render_queue_.erase(render_queue_.begin(),
                                render_queue_.begin() + (render_queue_.size() - cap));
        }
    }
    if (got != fs) {
        return;
    }
    // Scale the reference by the current playback volume so it matches the level
    // actually played on the speaker (the AEC echo-path gain then stays close to
    // 0 dB instead of -14 dB at 20% volume, which models better and suppresses
    // the near-end speech less). With the system-volume controller active this
    // tracks the AudioManager MUSIC volume; otherwise the software playback
    // volume.
    const int vol = CurrentVolume();
    if (vol != 100) {
        for (auto& s : aec_render_buf_) {
            s = static_cast<int16_t>((static_cast<int32_t>(s) * vol) / 100);
        }
    }
    aec_->ProcessRender(aec_render_buf_.data(), fs);
}

void App::AudioCaptureHandler(const int16_t* data, size_t samples) {
    // AEC calibration owns the mic + speaker: route the raw capture to the
    // calibrator and skip all normal processing (AEC / VAD / encode / send).
    if (calib_ && calib_->calibrating()) {
        calib_->OnCapture(data, samples);
        return;
    }

    // Deferred AEC reset requested by the event loop (tts:stop / wake
    // interrupt). Must run here, on the capture thread, because the WebRTC APM
    // is not thread-safe (the render/capture calls also run on this thread).
    if (aec_reset_pending_.exchange(false) && aec_) {
        aec_->Reset();
    }

    // Snapshot the HTTP-writable tuning fields once per capture frame (the
    // audio callback must not race a concurrent POST /config write).
    int mic_gain_db = 0;
    int sample_rate = 0;
    int frame_duration_ms = 0;
    bool vad_trigger = false;
    bool kws_always_feed = false;
    bool use_aec = false;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        mic_gain_db = config_.mic_gain_db;
        sample_rate = config_.sample_rate;
        frame_duration_ms = config_.frame_duration_ms;
        vad_trigger = config_.vad_trigger;
        kws_always_feed = config_.kws_always_feed;
        use_aec = config_.use_aec;
    }

    // Debug: append the (echo-cancelled) mic PCM to the WAV dump, and the raw
    // pre-AEC capture to the raw dump for comparison.
    if (dump_raw_wav_ != nullptr) {
        std::fwrite(data, sizeof(int16_t), samples, dump_raw_wav_);
        dump_raw_wav_samples_ += samples;
    }
    std::vector<int16_t> buf(data, data + samples);

    // Fixed digital mic gain (dB). The R1's 4-mic array capture is ~20 dB below
    // normal speech level, so boost the RAW capture BEFORE AEC/VAD/encode
    // (saturating): the AEC then models the echo on the amplified signal and the
    // upload stays at full level even when AEC is disabled.
    if (mic_gain_db > 0) {
        const double g = std::pow(10.0, mic_gain_db / 20.0);
        for (auto& s : buf) {
            int32_t v = static_cast<int32_t>(static_cast<double>(s) * g);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            s = static_cast<int16_t>(v);
        }
    }

    if (aec_) {
        // WebRTC APM (AEC3/NS) processes 10 ms blocks. The capture callback
        // delivers one 60 ms frame = 6 internal blocks; feed the delayed render
        // reference once per internal block (1:1 with ProcessCapture) so the
        // echo canceller sees a render frame for every capture frame. Feeding
        // render once per 60 ms callback (1 render : 6 capture) misaligns the
        // AEC3 adaptive filter and it suppresses the near-end speech (the user
        // becomes inaudible / choppy). Both run on this capture thread,
        // serializing the non-thread-safe APM.
        const size_t fs = aec_->frame_samples();
        for (size_t off = 0; off + fs <= buf.size(); off += fs) {
            FeedAecRender();
            aec_->ProcessCapture(buf.data() + off, fs);
        }
    }

    // Debug: append the (echo-cancelled) mic PCM to the WAV dump.
    if (dump_wav_ != nullptr) {
        std::fwrite(buf.data(), sizeof(int16_t), buf.size(), dump_wav_);
        dump_wav_samples_ += buf.size();
    }

    // kPrompting: the device-side wake prompt is playing on the speaker. The
    // mic is not streamed yet (the session starts when the prompt finishes) and
    // there is no point running the VAD/KWS; keep the AEC render drain above
    // alive so the prompt echo is cancelled and the render queue stays bounded.
    if (State() == DeviceState::kPrompting) {
        return;
    }

    // Continuous session (kListening): the mic goes straight to the server
    // (which does its own VAD/ASR), so skip the local VAD decision entirely and
    // only keep the level meter live. Real-time audio never blocks the capture
    // path - if the network stalls, drop the OLDEST samples (whole frames only,
    // to keep Opus frame alignment intact).
    if (State() == DeviceState::kListening) {
        if (music_suspended_) {
            // Wake-over-music session: the music is paused, so the mic is clean
            // (AEC or not). Keep the local VAD running so the event loop can
            // enforce the "no speech for 5 s -> resume music" rule.
            vad_.Process(buf.data(), buf.size());
            if (vad_.speaking()) {
                last_speech_ms_.store(NowMs());
            }
        } else {
            vad_.UpdateLevel(buf.data(), buf.size());
        }
        // Drive the LED level with the mic level while listening (kListening).
        if (led_) {
            led_->SetLevel(vad_.level() / 100.0f);
        }
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        if (pcm_queue_.size() + buf.size() > kMaxPcmQueueSamples) {
            const size_t frame_sz =
                static_cast<size_t>(sample_rate) * frame_duration_ms / 1000;
            const size_t excess = pcm_queue_.size() + buf.size() - kMaxPcmQueueSamples;
            const size_t drop = (excess / frame_sz) * frame_sz;
            pcm_queue_.erase(pcm_queue_.begin(), pcm_queue_.begin() + drop);
        }
        pcm_queue_.insert(pcm_queue_.end(), buf.begin(), buf.end());
        return;
    }

    // Local VAD + mic level meter, driven from the (echo-cancelled) PCM. Only
    // runs in idle/music where it gates the wake-word KWS.
    vad_.Process(buf.data(), buf.size());
    if (vad_.speaking()) {
        // Feed the wake-over-music silence clock: while the assistant speaks
        // (TTS echo in the mic) or the user talks over music, the clock keeps
        // resetting so the 5 s rule only fires on genuine silence.
        last_speech_ms_.store(NowMs());
    }

    // VAD-trigger wake (no KWS compiled in): a speech onset in idle/music/
    // not-connected starts a listening session, hands-free. Debounced so a
    // single utterance wakes once, and gated on state so the assistant's own
    // (echo-cancelled) TTS cannot retrigger it.
    if (vad_trigger && !wake_word_enabled_ &&
        (State() == DeviceState::kIdle || State() == DeviceState::kMusic ||
         State() == DeviceState::kNotConnected)) {
        static constexpr int64_t kVadTriggerCooldownMs = 2000;
        const bool speaking = vad_.speaking();
        if (speaking && !vad_was_speaking_) {
            const int64_t now = NowMs();
            if (now - last_vad_wake_ms_ > kVadTriggerCooldownMs) {
                last_vad_wake_ms_ = now;
                XZ_LOGW("[wake] VAD trigger -> wake (level=%d, state=%d)",
                        vad_.level(), static_cast<int>(State()));
                PostEvent({AppEvent::kWakeWord});
            }
        }
        vad_was_speaking_ = speaking;
    } else {
        vad_was_speaking_ = vad_.speaking();
    }

    // Idle / not_connected / music / speaking: wake-word detection, VAD-gated
    // with a pre-roll so the neural KWS only runs while there is actual speech
    // (idle CPU drops back to ~10%) without losing the start of the wake word.
    // Every frame is kept in a small rolling window (cheap copy, no inference);
    // at VAD speech onset the buffered frames that preceded the onset are
    // replayed into the KWS first, then live frames are fed until the utterance
    // ends. kSpeaking stays unconditional (wake priority: the user may interrupt
    // the assistant mid-speech at any moment) and so does music without AEC (its
    // echo fools the VAD into "no speech", so a gate would starve the detector);
    // with AEC the music echo is cancelled and the gate is reliable. We never
    // manually Reset() the KWS: the MNN keyword spotter re-arms itself
    // automatically after ~1.5s of silence following a detection (it tracks
    // trailing blanks).
    const bool kws_unconditional =
        kws_always_feed ||
        State() == DeviceState::kSpeaking ||
        (State() == DeviceState::kMusic && !use_aec);
    if (wake_word_enabled_ &&
        (State() == DeviceState::kIdle || State() == DeviceState::kNotConnected ||
         State() == DeviceState::kMusic || State() == DeviceState::kSpeaking)) {
        // Hold wake_mutex_ so a live reload (config save) can't swap the engine
        // out from under the capture thread.
        std::lock_guard<std::mutex> wake_lock(wake_mutex_);
        if (wake_word_ == nullptr) {
            return;
        }
        // Keep the pre-roll window fresh on every frame (no inference), so a
        // later onset replays the most recent audio even right after a session
        // or an unconditional speaking segment.
        AppendKwsPreroll(buf.data(), buf.size());
        if (kws_unconditional) {
            wake_word_->Feed(buf.data(), buf.size());
        } else if (vad_.speaking()) {
            if (!kws_feed_live_) {
                // Speech onset: replay the frames that preceded this utterance
                // (the keyword start the VAD latency hid), then switch to live.
                if (!kws_preroll_.empty()) {
                    wake_word_->Feed(kws_preroll_.data(), kws_preroll_.size());
                }
                kws_feed_live_ = true;
            } else {
                wake_word_->Feed(buf.data(), buf.size());
            }
        } else {
            kws_feed_live_ = false;
        }
    }
}

// Append one capture frame to the KWS pre-roll window, dropping the oldest whole
// frames once the window is full. Frame-aligned so the replayed pre-roll stays a
// clean sequence of the same frames the live path feeds. Called on the
// audio-capture thread; no allocation churn beyond the bounded vector.
void App::AppendKwsPreroll(const int16_t* data, size_t samples) {
    kws_preroll_.insert(kws_preroll_.end(), data, data + samples);
    int sample_rate = 0;
    int frame_duration_ms = 0;
    int preroll_frames = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        sample_rate = config_.sample_rate;
        frame_duration_ms = config_.frame_duration_ms;
        preroll_frames = config_.kws_preroll_frames;
    }
    const size_t frame_samples =
        static_cast<size_t>(sample_rate) * frame_duration_ms / 1000;
    if (frame_samples == 0) {
        return;
    }
    const int frames = preroll_frames > 0 ? preroll_frames : 1;
    const size_t max_samples = static_cast<size_t>(frames) * frame_samples;
    while (kws_preroll_.size() > max_samples) {
        kws_preroll_.erase(kws_preroll_.begin(), kws_preroll_.begin() + frame_samples);
    }
}

void App::RunEncoderLoop() {
    int sample_rate = 0;
    int frame_duration_ms = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        sample_rate = config_.sample_rate;
        frame_duration_ms = config_.frame_duration_ms;
    }
    const size_t frame_samples =
        static_cast<size_t>(sample_rate) * frame_duration_ms / 1000;
    if (frame_samples == 0) {
        return;
    }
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
            // O(1) pop: pcm_queue_ is a std::deque (the old vector erase(begin())
            // was O(n) per sample and stalled the capture thread under backlog).
            sample = pcm_queue_.front();
            pcm_queue_.pop_front();
        }
        frame.push_back(sample);
        if (frame.size() == frame_samples) {
            if (encoder_) {
                std::vector<uint8_t> opus;
                if (encoder_->Encode(frame.data(), frame.size(), opus) && !opus.empty()) {
                    auto packet = std::make_unique<AudioStreamPacket>();
                    packet->sample_rate = sample_rate;
                    packet->frame_duration = frame_duration_ms;
                    packet->timestamp = 0;
                    packet->payload = std::move(opus);
                    protocol_->SendAudio(std::move(packet));
                }
            }
            frame.clear();
        }
    }
}

void App::StartListening(ListeningMode mode) {
    // Public, thread-safe entry point: run inline on the event-loop thread
    // (preserves ordering for in-loop callers), queue otherwise.
    if (IsEventThread()) {
        HandleStartListening(mode);
    } else {
        PostEvent({AppEvent::kStartListening, mode});
    }
}

// Event-loop thread: enter the continuous session. Valid from kIdle/kSpeaking/
// kMusic (a wake over idle or playing music, or interrupting the assistant) and
// from kPrompting (the wake prompt finished; the session setup is deferred here).
void App::HandleStartListening(ListeningMode mode) {
    if (State() != DeviceState::kIdle && State() != DeviceState::kSpeaking &&
        State() != DeviceState::kMusic && State() != DeviceState::kPrompting) {
        return;
    }
    if (protocol_ == nullptr || !protocol_->IsConnected()) {
        fprintf(stderr, "[app] not connected to server\n");
        return;
    }
    // Entering from a wake prompt (kPrompting): stop any prompt still feeding so
    // its tail does not bleed into the session (FlushPlayback below clears the
    // already-queued audio). No-op in the normal prompt-done flow.
    if (State() == DeviceState::kPrompting && prompt_) {
        prompt_->Cancel();
    }
    // The session clock starts now: if no server data arrives within 120s the
    // session ends.
    TouchServerActivity();
    if (State() == DeviceState::kSpeaking) {
        // Interrupting the assistant mid-TTS (wake word / space): abort the
        // speech, drop the buffered AEC render reference and request an AEC
        // reset (mirrors the tts:stop path). Without this the ~670 ms of
        // already-queued far-end samples keep the echo canceller suppressing
        // the user's voice for the first 1-2 s of the new utterance.
        protocol_->SendAbortSpeaking();
        {
            std::lock_guard<std::mutex> lock(render_mutex_);
            render_queue_.clear();
        }
        aec_reset_pending_.store(true);
    }
    // Wake/space over playing music: suspend it for the session. The Pause()
    // observer may move kMusic -> kListening; we record the suspension after so
    // the flag is not clobbered.
    if (media_player_ &&
        media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
        media_player_->Pause();
        music_suspended_ = true;
        // Start the wake-over-music silence clock now: the user gets a full
        // kMusicInterruptSilenceMs to speak before the track resumes.
        last_speech_ms_.store(NowMs());
    }
    // A wake from idle starts a fresh session; a wake over music continues the
    // existing one (the music play was part of the same session).
    if (!session_active_) {
        session_active_ = true;
        session_had_tts_ = false;
    }
    SetState(DeviceState::kListening);
    protocol_->SendStartListening(mode);
    if (audio_) {
        audio_->FlushPlayback();
    }
}

void App::StopListening() {
    if (IsEventThread()) {
        HandleStopListening();
    } else {
        PostEvent({AppEvent::kStopListening});
    }
}

// Event-loop thread: manual end (space bar). Same session-end handling as the
// server's session.end / the 120 s timeout, but also tells the server to stop.
void App::HandleStopListening() {
    if (State() != DeviceState::kListening) {
        return;
    }
    EndSession(true);
}

void App::HandleWakeWord() {
    // The wake word interrupts the current task everywhere except an active
    // listening session (there the mic bypasses the local VAD). Idle/music wakes
    // play a device-side prompt ("在的") first while in kPrompting, a speaking
    // wake cancels the rest of the TTS and re-opens listening directly
    // (continuous conversation, no local prompt). A wake in kNotConnected only
    // plays a feedback prompt ("网络未连接") and consumes the wake: there is no
    // server link to start a session with, and once connected the user must
    // wake again.
    const DeviceState st = State();
    std::string prompt_dir;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        prompt_dir = config_.prompt_dir;
    }
    const bool prompt_on = prompt_ != nullptr && !prompt_dir.empty();
    switch (st) {
        case DeviceState::kIdle:
            if (!prompt_on) {
                HandleStartListening(DefaultListeningMode());
            } else {
                SetState(DeviceState::kPrompting);
                if (prompt_->Play(prompt_dir + "/wake.wav", "wake")) {
                    wake_prompt_pending_ = true;
                } else {
                    // No usable prompt audio: start the session directly.
                    HandleStartListening(DefaultListeningMode());
                }
            }
            break;
        case DeviceState::kMusic:
            // Enter kPrompting BEFORE pausing the player: its kPaused observer
            // (which moves kMusic -> kListening and clears music_suspended_)
            // would otherwise clobber our pending wake.
            SetState(DeviceState::kPrompting);
            if (media_player_ &&
                media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
                media_player_->Pause();
            }
            music_suspended_ = true;
            last_speech_ms_.store(NowMs());
            if (!prompt_on) {
                HandleStartListening(DefaultListeningMode());
            } else if (prompt_->Play(prompt_dir + "/wake.wav", "wake")) {
                wake_prompt_pending_ = true;
            } else {
                HandleStartListening(DefaultListeningMode());
            }
            break;
        case DeviceState::kSpeaking:
            // Continuous conversation: cancel the rest of the TTS and re-open
            // listening without a local prompt (the wake word is its own ack).
            HandleStartListening(DefaultListeningMode());
            break;
        case DeviceState::kNotConnected:
            // No session can start without a server link. If AP provisioning is
            // available, a wake/OK-key here opens the provisioning hotspot so
            // the phone can configure WiFi; otherwise play the "网络未连接"
            // feedback prompt so the user knows the device heard them. The
            // wake is consumed (wake_prompt_pending_ stays false, so the
            // kPromptDone callback is a no-op).
            if (wifi_ && wifi_->Available()) {
                EnterProvisioning();
            } else if (prompt_on) {
                prompt_->Play(prompt_dir + "/network.wav", "network");
            }
            break;
        case DeviceState::kListening:
        default:
            // Listening: mic already bypasses the local VAD to the server.
            break;
    }
}

void App::HandlePromptDone() {
    if (wake_prompt_pending_) {
        // Idle/music wake: the "在的" prompt finished, so the session can now
        // start. If the connection dropped meanwhile, fall back to not connected
        // (the music the wake had suspended stays paused).
        wake_prompt_pending_ = false;
        if (protocol_ == nullptr || !protocol_->IsConnected()) {
            music_suspended_ = false;
            SetState(DeviceState::kNotConnected);
        } else {
            HandleStartListening(DefaultListeningMode());
        }
    }
}

void App::HandleToggleChat() {
    // Space bar: toggle the continuous session.
    if (State() == DeviceState::kListening) {
        HandleStopListening();
    } else {
        HandleStartListening(DefaultListeningMode());
    }
}

void App::HandleEvent(const AppEvent& ev) {
    switch (ev.type) {
        case AppEvent::kWakeWord:
        case AppEvent::kOkKey:
            // Count every wake (KWS detection or key) for the status page.
            vad_wake_count_.fetch_add(1);
            last_wake_ms_.store(NowMs());
            HandleWakeWord();
            break;
        case AppEvent::kRestartWake:
            RestartWakeWord();
            break;
        case AppEvent::kToggleChat:
            HandleToggleChat();
            break;
        case AppEvent::kStartListening:
            HandleStartListening(ev.mode);
            break;
        case AppEvent::kStopListening:
            HandleStopListening();
            break;
        case AppEvent::kEndConversation:
            EndSession(false);
            break;
        case AppEvent::kMediaState:
            OnMediaState(ev.media_state);
            break;
        case AppEvent::kTrackEnded:
            OnTrackEnded();
            break;
        case AppEvent::kPromptDone:
            HandlePromptDone();
            break;
    }
}

// Effective playback volume (0-100): the Android system volume when the
// system-volume controller is available (APK), else the AudioIO software
// playback volume (CLI/host). All volume entry points - status page, volume.*
// MCP tools, physical volume keys - share this, so they stay consistent.
int App::CurrentVolume() const {
    if (volume_ && volume_->Available()) {
        int v = volume_->Volume();
        if (v >= 0) {
            return v;
        }
    }
    return audio_ ? audio_->Volume() : 50;
}

void App::SetCurrentVolume(int vol) {
    if (volume_ && volume_->Available()) {
        volume_->SetVolume(vol);
        return;
    }
    if (audio_) {
        audio_->SetVolume(vol);
    }
}

int App::RunAecCalibration(std::string* error) {
    if (error) error->clear();
    if (!calib_) {
        if (error) *error = "no audio device";
        return -1;
    }
    if (calib_->calibrating()) {
        if (error) *error = "already running";
        return -1;
    }
    if (State() == DeviceState::kSpeaking) {
        if (error) *error = "busy (assistant speaking)";
        return -1;
    }

    const int old_vol = audio_ ? audio_->Volume() : 100;
    // The echo must be strong enough to measure; use at least 80%.
    const int cal_vol = old_vol < 80 ? 80 : old_vol;
    XZ_LOGI("[aec-calib] starting (volume %d%%)", cal_vol);
    fprintf(stderr, "[aec-calib] starting at volume %d%%\n", cal_vol);

    // With the system-volume controller active the audible level is the Android
    // system volume (the internal software volume is fixed at 100): raise the
    // system volume so the calibration burst produces a measurable echo, and
    // restore it afterwards.
    const bool sys_vol_avail = volume_ && volume_->Available();
    const int old_sys_vol = sys_vol_avail ? volume_->Volume() : -1;
    if (sys_vol_avail && old_sys_vol < 80) {
        volume_->SetVolume(80);
    }

    if (!calib_->Start(cal_vol)) {
        if (error) *error = "start failed";
        return -1;
    }
    // Block until the ~6 s run finishes (up to 12 s safety margin).
    const int delay = calib_->WaitResult(12000);
    if (audio_ != nullptr) {
        audio_->SetVolume(old_vol);
    }
    if (sys_vol_avail && old_sys_vol >= 0) {
        volume_->SetVolume(old_sys_vol);
    }

    if (delay < 0) {
        if (error) *error = "no valid echo detected (check speaker/mic/volume)";
        XZ_LOGI("[aec-calib] failed");
        return -1;
    }

    std::string config_path;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        config_.aec_render_delay_ms = delay;
        config_path = config_.config_path;
    }
    if (!config_path.empty()) {
        SaveConfigFile(config_path, SnapshotConfig());
    }
    XZ_LOGI("[aec-calib] measured echo-path delay %d ms (saved)", delay);
    fprintf(stderr, "[aec-calib] measured echo-path delay %d ms\n", delay);
    return delay;
}

void App::RequestAecCalibration(std::string* error) {
    if (error) error->clear();
    bool expected = false;
    if (!aec_calib_pending_.compare_exchange_strong(expected, true)) {
        if (error) *error = "already running";
        return;
    }
    aec_calib_result_.store(-1);
    {
        std::lock_guard<std::mutex> lock(aec_calib_mutex_);
        aec_calib_error_.clear();
    }
    // Reap any finished previous worker before reassigning the joinable.
    if (aec_calib_thread_.joinable()) {
        aec_calib_thread_.join();
    }
    aec_calib_thread_ = std::thread([this]() {
        std::string err;
        const int r = RunAecCalibration(&err);
        {
            std::lock_guard<std::mutex> lock(aec_calib_mutex_);
            aec_calib_error_ = err;
        }
        aec_calib_result_.store(r);
        aec_calib_pending_.store(false);
    });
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

void App::EventLoop() {
    // The event-loop thread is the single owner of the state machine: every
    // transition happens here (inline in the protocol callbacks) or in
    // HandleEvent() below for events queued by foreign threads.
    event_thread_id_ = std::this_thread::get_id();
    while (running_) {
        // Drain events queued by foreign threads (wake word, keyboard, media
        // decode thread). Blocks up to 10 ms for the next event, so a pending
        // wake/toggle is handled promptly while the 50 ms protocol poll below
        // still drives the connection.
        {
            std::deque<AppEvent> batch;
            {
                std::unique_lock<std::mutex> lock(event_mutex_);
                event_cv_.wait_for(lock, std::chrono::milliseconds(10),
                                   [this] { return !event_queue_.empty(); });
                batch.swap(event_queue_);
            }
            for (const auto& ev : batch) {
                HandleEvent(ev);
            }
        }

        if (protocol_ == nullptr) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        if (protocol_->IsConnected()) {
            if (!protocol_->Poll(50)) {
                fprintf(stderr, "\n[app] connection lost\n");
                // HandleDisconnected() (via the protocol OnDisconnected
                // callback, inside Poll) already cleared the session and went
                // to not_connected; the defensive call keeps a sane state for
                // the reconnect path below if that callback did not fire.
                SetState(DeviceState::kNotConnected);
                // Fall through to reconnect below.
            } else {
                // 120 s no server data while in a session (ESP32 aligned):
                // the server decided the conversation is over (e.g. goodbye),
                // or it is unreachable. End the session.
                if (running_ &&
                    (State() == DeviceState::kListening ||
                     State() == DeviceState::kSpeaking) &&
                    NowMs() - last_server_activity_ms_.load() > kSessionTimeoutMs) {
                    fprintf(stderr, "\n[app] session idle for %lld s; ending conversation\n",
                            (long long)(kSessionTimeoutMs / 1000));
                    EndSession(true);
                }
                // Wake-over-music rule: the device was woken over a playing
                // track; if the user then said nothing for 5 s, end the session
                // and resume the interrupted music.
                if (running_ && music_suspended_ &&
                    State() == DeviceState::kListening &&
                    NowMs() - last_speech_ms_.load() > kMusicInterruptSilenceMs) {
                    fprintf(stderr, "\n[app] no speech for %d s; resuming music\n",
                            (int)(kMusicInterruptSilenceMs / 1000));
                    EndSession(true, /*force_resume_music=*/true);
                }
                // Speaking stall: the server sent tts:start but then went quiet
                // (a hang mid-reply). End the session instead of waiting for the
                // 120 s timeout; music the wake suspended resumes too (the
                // interrupt served no purpose if the assistant never answered).
                if (running_ && State() == DeviceState::kSpeaking &&
                    NowMs() - last_server_activity_ms_.load() > kSpeakingStallMs) {
                    fprintf(stderr,
                            "\n[app] speaking stalled (%lld s no server data); ending session\n",
                            (long long)(kSpeakingStallMs / 1000));
                    EndSession(true, music_suspended_);
                }
                // OpenSL watchdog: the R1's player can silently stop pulling queued buffers
                // (it does not always resume after an underrun), which would freeze
                // the event loop through Play()'s (now bounded) wait while TTS or
                // music output is stuck. Re-assert PLAYING / reset the queue every
                // ~2 s in any state that outputs audio; a no-op when nothing is
                // queued and while no player is active.
                if (audio_ && (NowMs() - last_keepalive_ms_ >= 2000)) {
                    last_keepalive_ms_ = NowMs();
                    audio_->KeepPlaybackAlive();
                }
                // Music heartbeat: keep the server's no-voice session timeout
                // from dropping the connection while a track is playing.
                if (State() == DeviceState::kMusic &&
                    NowMs() - last_music_beat_ms_ >= kMusicHeartbeatMs) {
                    last_music_beat_ms_ = NowMs();
                    SendMusicPlayingHeartbeat();
                }
                continue;
            }
        }
        // Not connected (initial connect failed, or was dropped): retry.
        if (running_) {
            // Snapshot the connection parameters (the HTTP thread may rewrite
            // them via POST /config at any moment). Connect() then runs without
            // holding config_mutex_ (it blocks for seconds).
            std::string server_url, token, device_id, client_id;
            int protocol_version = 1;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                server_url = config_.server_url;
                token = config_.token;
                device_id = config_.device_id;
                client_id = config_.client_id;
                protocol_version = config_.protocol_version;
            }
            fprintf(stderr, "[app] reconnecting to %s...\n", server_url.c_str());
            SetState(DeviceState::kNotConnected);
            // AP provisioning auto-trigger (open hotspot when there is no
            // server link and no saved network to connect to).
            UpdateProvisioning();
            std::this_thread::sleep_for(std::chrono::seconds(3));
            if (running_ && protocol_->Connect(server_url, token, device_id, client_id,
                                               protocol_version)) {
                fprintf(stderr, "[app] reconnected\n");
                TouchServerActivity();
                // A network is up: leave provisioning mode (turn the hotspot
                // off) and return to normal operation. The auto-trigger block
                // clears here too, so a future disconnect can re-provision.
                ExitProvisioning();
                ap_provision_consider_ms_ = 0;
                ap_provision_auto_blocked_ = false;
                // Connected: kIdle (or kMusic if a track is still playing).
                SetState(IdleOrMusic());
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
            // Toggle the conversation (space bar). Runs on the keyboard thread:
            // queue the event so the state transition happens in the loop.
            PostEvent({AppEvent::kToggleChat});
        } else if (c == 'q') {
            running_ = false;
            break;
        }
    }
    tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
}

int App::Run() {
    // Expose this instance so the JNI bridge can forward key events to the
    // running engine (the app's foreground activity reports them).
    SetCurrent(this);
    // Apply the configured verbosity before any engine log lines. Clamp so a
    // bad config value can't index out of range in the logger.
    int level = config_.log_level;    if (level < static_cast<int>(LogLevel::kError)) {
        level = static_cast<int>(LogLevel::kError);
    }
    if (level > static_cast<int>(LogLevel::kDebug)) {
        level = static_cast<int>(LogLevel::kDebug);
    }
    SetLogLevel(static_cast<LogLevel>(level));

    fprintf(stderr, "xiaozhi-cli: server=%s\n", config_.server_url.c_str());

    // LED controller (R1 multi_leds breathing light). Created before the HTTP
    // server so the web UI and MCP can both control it; it starts breathing the
    // idle scene immediately on the R1, and reports "not available" on hosts
    // without the sysfs node.
    led_ = CreateLedController();
    if (led_ && led_->Available()) {
        led_->ApplyScene(LedScene::kNotConnected);
        XZ_LOGI("[led] controller ready (breathing light)");
    } else {
        XZ_LOGI("[led] controller not available (no sysfs LED)");
    }

    // Start the HTTP config server first so the device can be configured even
    // before connecting to the xiaozhi server.
    if (config_.http_port > 0) {
        if (config_.config_path.empty()) {
            config_.config_path = "xiaozhi_config.json";
        }
        http_server_ = std::make_unique<HttpServer>(config_.http_port);
        log_store_ = std::make_unique<LogStore>();
        config_server_ = std::make_unique<ConfigServer>(config_.config_path, config_);
        config_server_->SetConfigMutex(&config_mutex_);
        config_server_->SetLogStore(log_store_.get());
        config_server_->Attach(*http_server_);
        config_server_->OnConfigSaved([this](const Config& cfg) {
            fprintf(stderr, "\n[config] saved by web UI; server_url=%s\n",
                    cfg.server_url.c_str());
            // Always let the event loop re-evaluate the wake word/model and
            // reload the engine only if it actually changed. Comparing against
            // the event-loop-owned wake_engine_word_/model_ here (HTTP thread)
            // would be a data race.
            PostEvent({AppEvent::kRestartWake});
        });
        config_server_->SetStatusProvider([this](std::string& conn, std::string& sid,
                                                 std::string& detail) {
            if (protocol_ != nullptr && protocol_->IsConnected()) {
                conn = "已连接";
                sid = protocol_->session_id();
            } else {
                conn = "未连接";
            }
            switch (State()) {
                case DeviceState::kIdle: detail = "空闲"; break;
                case DeviceState::kNotConnected: detail = "未连接"; break;
                case DeviceState::kListening: detail = "聆听中"; break;
                case DeviceState::kSpeaking: detail = "播报中"; break;
                case DeviceState::kMusic: detail = "音乐播放中"; break;
                case DeviceState::kPrompting: detail = "唤醒提示中"; break;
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
        config_server_->SetInputStatusProvider([this](bool& vad, int& level,
                                                     int& wake_count,
                                                     int& wake_ago_s,
                                                     bool& kws_ready) {
            // While the device is playing TTS or streaming a listening session,
            // don't report "someone is speaking": the local VAD decision is
            // meaningless there (in listening the mic bypasses the VAD and goes
            // straight to the server, which does its own ASR). The VAD only
            // runs for the wake-word gate in idle/music/not-connected. Exception:
            // a listening session started over music keeps the VAD running (the
            // 5 s no-speech -> resume rule), so it is meaningful there.
            DeviceState st = State();
            const bool show_vad = (st == DeviceState::kIdle ||
                                   st == DeviceState::kMusic ||
                                   st == DeviceState::kNotConnected ||
                                   (st == DeviceState::kListening && music_suspended_));
            vad = show_vad ? vad_.speaking() : false;
            level = vad_.level();
            wake_count = vad_wake_count_.load();
            const int64_t lw = last_wake_ms_.load();
            wake_ago_s = lw > 0 ? static_cast<int>((NowMs() - lw) / 1000) : -1;
            kws_ready = kws_ready_.load();
        });
        // Key monitor: recent physical key events reported from the foreground
        // activity (framework KeyEvent path, no root).
        config_server_->SetKeyMonitorProvider([this]() {
            return key_monitor_.StatusJson();
        });
        // Volume control: the status-page slider drives the effective playback
        // volume - the Android system volume (APK) or the software playback
        // volume (CLI/host).
        config_server_->SetVolumeGetter([this]() {
            return CurrentVolume();
        });
        config_server_->SetVolumeSetter([this](int vol) {
            SetCurrentVolume(vol);
        });
        config_server_->SetAecCalibStartCallback([this](std::string* error) {
            RequestAecCalibration(error);
        });
        config_server_->SetAecCalibStatusProvider(
            [this](bool& running, int& result, std::string& err) {
                running = aec_calib_pending_.load();
                result = aec_calib_result_.load();
                std::lock_guard<std::mutex> lock(aec_calib_mutex_);
                err = aec_calib_error_;
            });
        // LED: the web UI reads status and drives the master switch / manual
        // color (a test means); auto mode mirrors the device state.
        config_server_->SetLedStatusProvider([this]() {
            if (!led_) {
                return std::string("{\"available\":false}");
            }
            return led_->StatusJson(LedSceneOf(State()));
        });
        config_server_->SetLedControlCallback([this](const LedControl& ctrl) {
            if (!led_) {
                return;
            }
            if (ctrl.has_enabled) {
                led_->SetEnabled(ctrl.enabled);
            }
            if (ctrl.has_mode) {
                if (ctrl.mode_auto) {
                    led_->SetAuto();
                } else {
                    led_->SetManual(ctrl.has_color ? ctrl.color : 0xFFFFFF,
                                    ctrl.has_brightness ? ctrl.brightness : 50);
                }
            }
        });
        // WiFi (AP provisioning): the config page shows the hotspot/connection
        // status, lets the phone enter the target SSID/password (async connect
        // -> the page polls /api/wifi/status) and toggle the hotspot manually.
        config_server_->SetWifiStatusProvider([this]() {
            if (!wifi_) {
                return std::string("{\"available\":false}");
            }
            return wifi_->StatusJson();
        });
        config_server_->SetWifiScanProvider([this](int timeout_ms) {
            if (!wifi_) {
                return std::string("{\"available\":false,\"networks\":[]}");
            }
            return wifi_->ScanJson(timeout_ms);
        });
        config_server_->SetWifiConnectCallback([this](const std::string& ssid,
                                                      const std::string& password,
                                                      bool hidden) {
            if (wifi_ == nullptr || !wifi_->Available()) {
                return std::string("wifi unavailable");
            }
            // Connecting to a real network: leave provisioning mode so the radio
            // can join the target AP (the hotspot and STA mode are mutually
            // exclusive on Android 5.1).
            ExitProvisioning();
            return wifi_->StartConnect(ssid, password, hidden);
        });
        config_server_->SetWifiApCallback([this](bool enable) {
            if (wifi_ == nullptr || !wifi_->Available()) {
                return false;
            }
            if (enable) {
                EnterProvisioning();
            } else {
                ExitProvisioning();
            }
            return true;
        });
        if (http_server_->Start()) {
            fprintf(stderr, "[config] web UI: http://0.0.0.0:%d/\n", config_.http_port);
        } else {
            fprintf(stderr, "[config] failed to bind HTTP port %d\n", config_.http_port);
            http_server_.reset();
        }
    }

    InitAudio();
    OpenWavDump();
    // Device-side wake prompt ("在的"). Plays on the app audio path like TTS;
    // the PCM is also fed to the AEC render reference so the prompt echo is
    // cancelled from the mic.
    prompt_ = std::make_unique<PromptPlayer>(audio_.get());
    prompt_->SetDoneCallback([this](const std::string& slot) {
        // Runs on the prompt thread: queue the event so the state transition
        // happens on the event-loop thread (single state owner).
        PostEvent({AppEvent::kPromptDone, kListeningModeAutoStop,
                   IMediaPlayer::PlayerState::kIdle, slot});
    });
    prompt_->SetAecRenderCallback([this](const int16_t* data, size_t samples) {
        if (aec_ && aec_->echo_cancellation_enabled()) {
            std::lock_guard<std::mutex> lock(render_mutex_);
            render_queue_.insert(render_queue_.end(), data, data + samples);
        }
    });
    InitProtocol();
    InitMcp();
    last_server_activity_ms_.store(NowMs());
    last_speech_ms_.store(NowMs());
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
            wake_engine_word_ = config_.wake_word;
            wake_engine_model_ = config_.wake_word_model;
            StartWakeWord();
        }
    }
    // Neural VAD (energy pre-gate + MNN Silero). Falls back to energy-only if
    // the model is missing or MNN VAD was not compiled in.
    if (!config_.vad_model.empty()) {
        vad_.Init(config_.vad_model, config_.sample_rate, config_.frame_duration_ms,
                  config_.vad_pre_gate_db, config_.vad_threshold);
    }

    // Start the event loop thread first; it performs the initial connect and
    // all reconnects automatically (also handles server-not-ready right after
    // boot) and owns every state transition.
    event_thread_ = std::thread(&App::EventLoop, this);
    encoder_thread_ = std::thread(&App::RunEncoderLoop, this);
    if (SnapshotConfig().use_keyboard) {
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
    SetCurrent(nullptr);
    return 0;
}

}  // namespace xzcli
