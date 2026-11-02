#include "app.h"

#include <termios.h>
#include <unistd.h>

#include <algorithm>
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
#include "mcp/tools/device_tool.h"
#include "mcp/tools/led_tool.h"
#include "mcp/tools/music_tool.h"
#include "mcp/tools/session_tool.h"
#include "mcp/tools/timer_tool.h"
#include "mcp/tools/volume_tool.h"
#include "mcp/tools/wifi_tool.h"
#include "version.h"
#include "wake_word_keywords.h"
#include "wifi.h"

namespace xzcli {

namespace {
// Max mic PCM buffered for upload (whole frames only). Real-time audio is
// dropped oldest-first instead of blocking the capture path (ESP32 behaviour).
constexpr size_t kMaxPcmQueueSamples = 16000 * 10;  // ~10 s of backlog

// Max TTS Opus packets buffered for the playback thread. Bounded so a stalled
// output device can't grow the queue without limit; oldest packets are dropped.
constexpr size_t kMaxPlaybackQueuePackets = 200;

// Max downlink timestamps held for server-side AEC alignment (see
// App::uplink_ts_queue_). Bounded in case uplinking is paused (half-duplex)
// while TTS plays; oldest are dropped and the queue is cleared on every flush.
constexpr size_t kMaxUplinkTsQueue = 128;

// Reconnect backoff for the network thread (exponential, capped), replacing the
// old fixed 3 s sleep that ran on the event loop.
constexpr int kReconnectMinMs = 1000;
constexpr int kReconnectMaxMs = 30000;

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
// kSpeaking until the 120 s session timeout.
constexpr int64_t kSpeakingStallMs = 20 * 1000;

// Speaking silence stall: a broken/slow TTS backend can keep the link busy with
// padded or empty Opus frames forever, so "more audio arrived" alone never
// proves the reply is progressing (observed on the R1: ~5 minutes of silent TTS
// frames for two short sentences with mic level 0, and later a 60 s trickle of
// 60 ms frames that kept the HAL in a standby/reopen loop). If no *audible* TTS
// PCM has been decoded for this long while kSpeaking, the reply is dead: end the
// session instead of leaving the device in "播报中" with nothing playing. Real
// speech never leaves a gap this long inside one reply (slow tool calls happen
// before tts:start / between sentences and are covered by kSpeakingStallMs).
constexpr int64_t kSpeakingSilenceMs = 30 * 1000;

// Hard cap for one spoken reply. Safety net for a server that keeps producing
// audible-but-endless TTS (a loop): no normal answer talks for 3 minutes.
constexpr int64_t kSpeakingMaxMs = 180 * 1000;

// Decoded TTS frames below this RMS (-54 dBFS) count as silence for the
// silent-stream watchdog above.
constexpr float kTtsSilenceRms = 0.002f;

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
    // state machine, so a single listener records stderr (+ /log entries when
    // the log viewer is compiled in).
    state_machine_.AddStateChangeListener([this](DeviceState old_state, DeviceState new_state) {
        fprintf(stderr, "\r[state] %s -> %s\n", StateName(old_state), StateName(new_state));
#if XZ_ENABLE_LOG_PAGE
        if (log_store_) {
            char buf[128];
            snprintf(buf, sizeof(buf), "%s -> %s", StateName(old_state), StateName(new_state));
            log_store_->Add("state", buf);
        }
#endif
    });
    // Restore persisted timers/alarms (self.timer.*). Past one-shot entries are
    // dropped, past daily entries roll forward.
    timer_ = std::make_unique<TimerScheduler>();
    timer_->Load(config_.timers, NowEpochMs());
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
    net_cv_.notify_all();
    if (net_thread_.joinable()) net_thread_.join();
    if (event_thread_.joinable()) event_thread_.join();
    if (keyboard_thread_.joinable()) keyboard_thread_.join();
    if (encoder_thread_.joinable()) encoder_thread_.join();
    playback_cv_.notify_all();
    if (playback_thread_.joinable()) playback_thread_.join();
    if (watchdog_thread_.joinable()) watchdog_thread_.join();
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
    // States observed on a foreign thread are queued as events and can be
    // processed after the player already moved on (e.g. PlayList's internal
    // Stop posts kIdle, then the same call defers as kPaused). Only the
    // current player state is authoritative.
    if (media_player_ && media_player_->State() != ps) {
        return;
    }
    if (ps == IMediaPlayer::PlayerState::kPlaying) {
        // A new track is playing (music.play / music.resume). The playing track
        // is now the session's activity; any old music the wake suspended or
        // the TTS paused is superseded by this track.
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        session_active_ = true;
        // Music is the session's activity now; the mic is not the uplink.
        followup_deadline_ms_.store(0);
        ResetUplinkGate();
        if (State() == DeviceState::kSpeaking) {
            // The start gate should have deferred the track (see PlayList), so
            // this is a narrow race after the gate check. Keep the reply: stop
            // the track instead of cutting the assistant off.
            XZ_LOGW("[music] playback started during TTS; pausing it");
            media_player_->Pause();
            return;
        }
        SetState(DeviceState::kMusic);
    } else if (ps == IMediaPlayer::PlayerState::kPaused) {
        // A pause that was not ours (the server's music.pause tool): the track
        // is no longer the active activity. (App-initiated pauses - tts:start,
        // session start, session end - re-set the state explicitly afterwards,
        // so on the same thread this transition is simply overridden.)
        if (State() == DeviceState::kMusic) {
            music_suspended_ = false;
            SetState(DeviceState::kListening);
            ResetUplinkGate();
            BeginFollowupWindow(followup_window_ms_, "music paused");
        }
    } else if (ps == IMediaPlayer::PlayerState::kIdle) {
        // Track stopped (music.stop tool) or ended. The session continues: if
        // we were in kMusic, go back to kListening so
        // the server can decide the next action (music.play / TTS) and the
        // 120 s timeout applies.
        music_suspended_ = false;
        music_paused_by_tts_ = false;
        if (State() == DeviceState::kMusic) {
            SetState(DeviceState::kListening);
            ResetUplinkGate();
            BeginFollowupWindow(followup_window_ms_, "music ended");
        }
    }
}

// Cancel a music.play that was being held for the assistant's TTS. Stop() is
// safe here: while the request is deferred no decode/output threads exist, so
// it only shuts the already-open HTTP stream and clears the playlist.
void App::CancelDeferredMusic() {
    if (media_player_ && media_player_->HasDeferredPlay()) {
        XZ_LOGI("[music] deferred playback cancelled");
        media_player_->Stop();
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
    // A track held for the assistant's TTS must not start after the session.
    CancelDeferredMusic();
    if (send_listen_stop && State() == DeviceState::kListening && protocol_ &&
        protocol_->IsConnected()) {
        protocol_->SendStopListening();
    }
    FlushAudioPlayback();
    followup_deadline_ms_.store(0);
    ResetUplinkGate();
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
    helper_aec_ = config_.helper_aec;
    if (!config_.use_audio) {
        fprintf(stderr, "[app] audio disabled; running headless\n");
        return;
    }
    std::string uni4mic_helper;
    {
        // Derive the helper path from the prompt dir (both live next to the
        // app's config/models in filesDir on Android).
        const std::string& pd = config_.prompt_dir;
        const size_t slash = pd.find_last_of('/');
        if (slash != std::string::npos) {
            uni4mic_helper = pd.substr(0, slash) + "/uni4mic_helper";
        }
    }
    audio_ = CreateAudioIO(config_.capture_backend, uni4mic_helper);
    audio_->SetHelperAec(helper_aec_);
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

    if (!config_.helper_aec && (config_.use_aec || config_.use_ns)) {
        aec_ = std::make_unique<Aec>();
        if (!aec_->Init(config_.sample_rate, config_.frame_duration_ms,
                        config_.use_aec)) {
            XZ_LOGE("[app] AEC/NS init failed; continuing without it");
            fprintf(stderr, "[app] AEC/NS init failed; continuing without it\n");
            aec_.reset();
        } else if (config_.use_aec) {
            XZ_LOGI("[app] AEC3 enabled (%d Hz, %d ms, mic_gain %+ddB)",
                    config_.sample_rate, config_.frame_duration_ms,
                    config_.mic_gain_db);
            fprintf(stderr, "[app] AEC3 enabled (%d Hz, %d ms, mic_gain %+ddB)\n",
                    config_.sample_rate, config_.frame_duration_ms,
                    config_.mic_gain_db);
        } else {
            XZ_LOGI("[app] noise suppression (NS) enabled, no AEC3 (%d Hz, %d ms)",
                    config_.sample_rate, config_.frame_duration_ms);
            fprintf(stderr, "[app] noise suppression (NS) enabled, no AEC3 "
                    "(%d Hz, %d ms)\n",
                    config_.sample_rate, config_.frame_duration_ms);
        }
    }
    if (helper_aec_) {
        XZ_LOGI("[app] AEC delegated to the 4mic helper (software ref, before beamformer)");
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
        // Hand the packet to the playback thread. Decoding + audio_->Play can
        // block for seconds on a stalled output device; keeping it off the event
        // loop is what stops TTS from freezing the state machine, timeouts and
        // reconnects. Bound the queue so a wedged device cannot grow it without
        // limit (drop oldest packets; a short audio gap is preferable to an OOM).
        {
            std::lock_guard<std::mutex> lock(playback_mutex_);
            if (playback_queue_.size() >= kMaxPlaybackQueuePackets) {
                playback_queue_.pop_front();
            }
            playback_queue_.push_back(
                {playback_generation_.load(), std::move(packet)});
        }
        playback_cv_.notify_one();
    });
    // JSON arrives on the network thread, but HandleServerJson mutates the
    // state machine + App flags, which only the event loop may touch. Serialize
    // here and let the event loop parse + handle it (the cJSON tree is freed by
    // protocol.cc as soon as this callback returns).
    protocol_->OnIncomingJson([this](const cJSON* root) {
        char* str = cJSON_PrintUnformatted(root);
        if (str != nullptr) {
            {
                std::lock_guard<std::mutex> lock(server_json_mutex_);
                server_json_queue_.emplace_back(str);
            }
            cJSON_free(str);
            PostEvent({AppEvent::kServerJson});
        }
    });
    protocol_->OnTraffic([this](bool incoming, const std::string& text) {
#if XZ_ENABLE_LOG_PAGE
        if (log_store_) {
            log_store_->Add(incoming ? "server" : "send", text);
        }
#endif
    });
    // Fired on the network thread (inside Poll/Connect) or, during Connect, as
    // its initial Close(). Never touch state here: queue the transition.
    protocol_->OnDisconnected([this]() { PostEvent({AppEvent::kLinkDown}); });
}

// Runs on the event-loop thread when the protocol poll detects the connection
// dropped (Poll() returned false). Clears the session and returns to
// idle/music; music that is playing is local playback and keeps running through
// a reconnect (a server-side session timeout/exit must not cut the song short).
void App::HandleDisconnected() {
    // Suppress the log for the socket close that every Connect attempt performs
    // up front when we were not actually connected.
    if (link_was_up_) {
        fprintf(stderr, "\n[app] disconnected from server\n");
        link_was_up_ = false;
    }
    // Abnormal drop: clear the session state without auto-resuming the
    // interrupted music (the user can say "继续播放" to bring it back). A
    // pending wake prompt is abandoned too (its done callback finds no pending
    // start below). Stop any local feedback/chime that is still playing.
    wake_prompt_pending_ = false;
    if (prompt_) {
        prompt_->Cancel();
    }
    CancelDeferredMusic();
    music_suspended_ = false;
    music_paused_by_tts_ = false;
    session_active_ = false;
    session_had_tts_ = false;
    followup_deadline_ms_.store(0);
    ResetUplinkGate();
    // Stop in-flight TTS, but NEVER flush a track that is playing.
    if (audio_ && !(media_player_ &&
                    media_player_->State() == IMediaPlayer::PlayerState::kPlaying)) {
        FlushAudioPlayback();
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
    mcp_server_->SetServerInfo(kFirmwareName, kFirmwareVersion);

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
        QueueRenderReference(data, samples);
    });
    // TTS/music never overlap on the R1's single speaker: a music.play that
    // arrives during assistant speech is opened but held (deferred) until
    // tts:stop, which then calls StartDeferred() and enters kMusic.
    media_player_->SetStartGate([this]() {
        return State() != DeviceState::kSpeaking;
    });

    // Register music tools.
    MusicTools music_tools(media_player_.get());
    music_tools.Register(*mcp_server_);

    // Session control tools (self.session.end / self.session.stop_speaking).
    SessionTools session_tools(
        [this]() {
            fprintf(stderr, "\n[session.end] server ended the conversation\n");
            EndConversation();
        },
        [this]() { StopSpeaking(); });
    session_tools.Register(*mcp_server_);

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

    // Apply the configured ceiling immediately. The Android system volume
    // persists across reboots, so a previously loud level must not survive a
    // restart (the R1 gets hard to wake over loud music). All later writes go
    // through SetCurrentVolume(), which clamps to the same value.
    int max_vol = config_.max_volume;
    if (max_vol < 0) max_vol = 0;
    if (max_vol > 100) max_vol = 100;
    max_volume_.store(max_vol);
    SetCurrentVolume(CurrentVolume());

    // Register volume tools (self.audio_speaker.*). The app owns the effective
    // volume + mute bookkeeping; the tools just call back into it.
    VolumeTools volume_tools(
        [this]() { return CurrentVolume(); }, [this](int v) { SetCurrentVolume(v); },
        [this]() { return Muted(); }, [this](bool m) { SetMuted(m); });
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

    // WiFi read-only status tool.
    WifiTools wifi_tools([this]() {
        if (!wifi_) {
            return std::string("{\"available\":false}");
        }
        return wifi_->StatusJson();
    });
    wifi_tools.Register(*mcp_server_);

    // Aggregate device status + system info tools.
    DeviceTools device_tools([this]() { return DeviceStatusJson(); },
                             [this]() { return SystemInfoJson(); });
    device_tools.Register(*mcp_server_);

    // Timers / alarms (self.timer.*). Persisted to the config file on change.
    TimerTools timer_tools(timer_.get(), [this]() { PersistTimers(); });
    timer_tools.Register(*mcp_server_);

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
                // Start the speaking-progress watchdog for this reply: from here
                // on, only actual (audible) TTS progress keeps kSpeaking alive.
                speaking_start_ms_.store(NowMs());
                last_loud_tts_ms_.store(NowMs());
                // The reply is the rest of this turn: close the uplink gate and
                // cancel any follow-up window. The next window opens at
                // tts:stop.
                ResetUplinkGate();
                followup_deadline_ms_.store(0);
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
                // were actually speaking; a late/duplicate tts:stop after the
                // deferred music started must not disturb it.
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
                        FlushAudioPlayback();
                    }
                    // Hold the mic uplink until the speaker tail has left the
                    // capture path (the server must not hear the last TTS).
                    ArmTxResumeGuard();
                    ResetUplinkGate();
                    // A music.play that arrived during this reply was opened
                    // but held by the start gate; it starts now (the TTS queue
                    // was just flushed, so the two never overlap).
                    const bool deferred_music =
                        media_player_ && media_player_->HasDeferredPlay();
                    // A deferred new track supersedes the one tts:start paused
                    // (PlayList stopped it); check it first so a stale
                    // music_paused_by_tts_ cannot swallow the start.
                    if (deferred_music) {
                        followup_deadline_ms_.store(0);
                        music_paused_by_tts_ = false;
                        SetState(DeviceState::kMusic);
                        if (!media_player_->StartDeferred()) {
                            // The request disappeared (stop/race): fall back to
                            // listening instead of staying in kMusic silently.
                            SetState(DeviceState::kListening);
                            BeginFollowupWindow(followup_window_ms_, "reply finished");
                        }
                    } else if (music_paused_by_tts_) {
                        // The track the TTS interrupted resumes.
                        followup_deadline_ms_.store(0);
                        music_paused_by_tts_ = false;
                        SetState(DeviceState::kMusic);
                        if (media_player_) {
                            media_player_->Resume();
                        }
                    } else {
                        SetState(DeviceState::kListening);
                        // Continuous conversation: the user can answer without
                        // waking the device again, but only inside this window.
                        BeginFollowupWindow(followup_window_ms_, "reply finished");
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
        if (cJSON_IsString(text) && text->valuestring[0] != '\0') {
            fprintf(stderr, "\n[asr] %s\n", text->valuestring);
            XZ_LOGI("[asr] %s", text->valuestring);
            // The server sends the recognized utterance as an "stt" message.
            // Record it as a user chat entry so the /chat web page shows what
            // the ASR heard. Text typed into the web page is already recorded
            // by SendChatText(), so skip an exact echo of the last user entry.
            std::lock_guard<std::mutex> lock(chat_mutex_);
            const bool duplicate =
                !chat_history_.empty() && chat_history_.back().role == "user" &&
                chat_history_.back().text == text->valuestring;
            if (!duplicate) {
                chat_history_.push_back({"user", text->valuestring});
                chat_done_ = chat_history_.size();
            }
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
    std::vector<std::string> keywords = ParseWakeWords(word);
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

// Queue or forward the playback PCM as the AEC echo reference. The in-helper
// path sends the raw playback samples to the 4-mic helper over its reference
// socket (the helper delays/aligns them and runs AEC before the beamformer);
// the app-side path appends them to the render delay line for WebRTC AEC3.
void App::QueueRenderReference(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) {
        return;
    }
    if (helper_aec_) {
        if (audio_ != nullptr) {
            audio_->SendHelperAecRef(data, samples);
        }
        return;
    }
    if (aec_ == nullptr || !aec_->echo_cancellation_enabled()) {
        return;
    }
    std::lock_guard<std::mutex> lock(render_mutex_);
    render_queue_.insert(render_queue_.end(), data, data + samples);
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
    //
    // IMPORTANT: read the cached value, not CurrentVolume(). This runs on the
    // capture thread once per 10 ms AEC block (100x/s); CurrentVolume() on the
    // Android APK does GetStaticMethodID + two AudioManager binder calls. On the
    // R1 that blocked the capture thread (thread dump: FeedAecRender ->
    // JniVolume::Volume -> JNI::GetStaticMethodID), so the mic level/VAD/KWS
    // froze at 0 as soon as local AEC was enabled. The cache is refreshed on the
    // event loop and whenever the volume is read/changed elsewhere.
    int vol = render_volume_.load();
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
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
    bool aec_active = false;
    bool full_duplex = false;
    bool barge_in = false;
    int session_idle_timeout_s = 0;
    bool followup_enabled = false;
    bool uplink_vad_gate = false;
    int uplink_open_ms = 0;
    int uplink_preroll_ms = 0;
    int uplink_max_turn_ms = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        mic_gain_db = config_.mic_gain_db;
        sample_rate = config_.sample_rate;
        frame_duration_ms = config_.frame_duration_ms;
        vad_trigger = config_.vad_trigger;
        kws_always_feed = config_.kws_always_feed;
        // "Echo cancelled" is true either from the client WebRTC AEC3 (use_aec)
        // or from a backend front-end (e.g. the ReSpeaker VEP), which does not
        // set use_aec. Full-duplex additionally requires the config switch.
        aec_active = config_.use_aec || (audio_ != nullptr && audio_->echo_cancelled());
        full_duplex = aec_active && config_.full_duplex;
        barge_in = config_.barge_in;
        session_idle_timeout_s = config_.session_idle_timeout_s;
        followup_enabled = config_.continuous_mode != "always";
        uplink_vad_gate = config_.uplink_vad_gate;
        uplink_open_ms = config_.uplink_open_ms;
        uplink_preroll_ms = config_.uplink_preroll_ms;
        uplink_max_turn_ms = config_.uplink_max_turn_ms;
    }
    if (uplink_open_ms < 0) uplink_open_ms = 0;
    if (uplink_preroll_ms < 0) uplink_preroll_ms = 0;
    if (uplink_max_turn_ms < 0) uplink_max_turn_ms = 0;
    const size_t uplink_frame_samples =
        static_cast<size_t>(sample_rate) * frame_duration_ms / 1000;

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

    // Continuous session (kListening). In the default "followup" mode the mic
    // is NOT streamed blindly: the local VAD must confirm a sustained speech
    // onset before the uplink opens (and the event loop closes the session
    // when nobody speaks inside the follow-up window). While the gate is
    // closed we upload digital silence, so the server's VAD/ASR timeline stays
    // continuous but background talk/noise never reaches ASR. Once open, the
    // whole turn is passed through and the server owns endpointing.
    if (State() == DeviceState::kListening) {
        const int64_t now = NowMs();

        // Consume an event-loop reset (session start / tts:stop / explicit
        // close). The pre-roll and gate are capture-thread state, so the
        // event loop only sets the flag.
        if (uplink_gate_reset_.exchange(false)) {
            uplink_gate_.Reset();
            uplink_preroll_.clear();
            uplink_gate_open_.store(false);
            vad_.Reset();
        }

        // Run the neural VAD only while the gate is closed. It is needed for
        // the uplink gate, the wake-over-music silence clock and the
        // session-idle clock; once the gate is open the server does the
        // endpointing and only the level meter is kept live (saves CPU).
        const bool need_vad = followup_enabled || music_suspended_ ||
                              session_idle_timeout_s > 0;
        if (need_vad && !uplink_gate_.open()) {
            vad_.Process(buf.data(), buf.size());
            if (vad_.speaking()) {
                last_speech_ms_.store(now);
                // The user spoke inside the deferred wake-cue window: cancel the
                // "在的" cue, they are already talking.
                if (wake_prompt_due_ms_.load() != 0) {
                    wake_prompt_due_ms_.store(0);
                    wake_speech_heard_.store(true);
                }
            }
        } else {
            vad_.UpdateLevel(buf.data(), buf.size());
        }
        local_speech_active_.store(uplink_gate_.open() || vad_.speaking());
        // Drive the LED level with the mic level while listening (kListening).
        if (led_) {
            led_->SetLevel(vad_.level() / 100.0f);
        }
        // Speaker-drain guard: right after a tts:stop / wake interrupt the mic
        // still delivers samples captured while the speaker was sounding (the
        // OpenSL playback buffers + HAL + AudioFlinger input latency), so hold
        // the uplink until the tail has passed instead of sending the device's
        // own voice to the server as if it were the user (see ArmTxResumeGuard).
        // The VAD/level above still run so the meter and silence clocks stay
        // live during the guard. Force the gate closed and start it from a
        // clean VAD state once the tail is gone.
        if (now < tx_resume_at_ms_.load()) {
            local_speech_active_.store(false);
            if (uplink_gate_.open()) {
                uplink_gate_.Reset();
                uplink_preroll_.clear();
                vad_.Reset();
                uplink_gate_open_.store(false);
            }
            return;
        }

        // Plan B wake-cue guard: the session is already listening while the
        // beep/"在的" cue plays. Keep the uplink closed (digital silence) so the
        // cue echo never reaches ASR. For the beep, keep filling the pre-roll so
        // a command spoken during the cue is flushed when the gate opens; for the
        // spoken cue, drop the pre-roll (it contains the cue itself).
        if (now < prompt_guard_until_ms_.load()) {
            local_speech_active_.store(false);
            if (prompt_guard_mute_preroll_.load()) {
                uplink_preroll_.clear();
            } else if (uplink_vad_gate) {
                AppendUplinkPreroll(
                    buf.data(), buf.size(),
                    static_cast<size_t>(sample_rate) * uplink_preroll_ms / 1000,
                    uplink_frame_samples);
            }
            if (uplink_gate_.open()) {
                uplink_gate_.Reset();
                uplink_preroll_.clear();
                vad_.Reset();
                uplink_gate_open_.store(false);
            }
            QueuePcmForUplink(nullptr, buf.size(), uplink_frame_samples);
            return;
        }

        if (followup_enabled) {
            const bool was_open = uplink_gate_.open();
            const bool is_open = uplink_gate_.Update(
                vad_.detected(), now, uplink_open_ms, frame_duration_ms,
                uplink_max_turn_ms);
            uplink_gate_open_.store(is_open);

            if (is_open && !was_open) {
                // Onset: send the pre-roll (the VAD's detection latency hid
                // the first syllable) followed by this frame.
                XZ_LOGW("[gate] uplink open (level=%d, preroll=%zu samples)",
                        vad_.level(), uplink_preroll_.size());
                last_speech_ms_.store(now);
                if (uplink_vad_gate && !uplink_preroll_.empty()) {
                    QueuePcmForUplink(uplink_preroll_.data(),
                                      uplink_preroll_.size(),
                                      uplink_frame_samples);
                    uplink_preroll_.clear();
                }
                QueuePcmForUplink(buf.data(), buf.size(), uplink_frame_samples);
                return;
            }
            if (is_open) {
                QueuePcmForUplink(buf.data(), buf.size(), uplink_frame_samples);
                return;
            }

            // Still closed: keep the pre-roll rolling. When VAD gating is
            // enabled, upload silence; otherwise (compat tuning) still send
            // the real audio, but the gate state is kept for the follow-up
            // timeout.
            if (uplink_vad_gate) {
                // Keep the audio hidden from the server in the pre-roll, then
                // send it (once) when the gate opens.
                AppendUplinkPreroll(
                    buf.data(), buf.size(),
                    static_cast<size_t>(sample_rate) * uplink_preroll_ms / 1000,
                    uplink_frame_samples);
                QueuePcmForUplink(nullptr, buf.size(), uplink_frame_samples);
            } else {
                // Gate used only for the follow-up timeout; the real audio has
                // already been uploaded, so do not keep (or replay) a pre-roll.
                uplink_preroll_.clear();
                QueuePcmForUplink(buf.data(), buf.size(), uplink_frame_samples);
            }
            return;
        }

        // continuous_mode=always: legacy continuous uplink.
        QueuePcmForUplink(buf.data(), buf.size(), uplink_frame_samples);
        return;
    }

    // Realtime full-duplex (echo-cancelled capture): keep uplinking the mic
    // while the assistant speaks, matching the `realtime` listen mode we
    // advertise. The server can then hear a barge-in and run its own VAD/AEC.
    // Without echo cancellation this would feed the server its own TTS, so it
    // is off (the device then uses auto mode and stops the uplink while
    // speaking). Works for both the WebRTC AEC (use_aec) and the ReSpeaker VEP.
    if (State() == DeviceState::kSpeaking && full_duplex) {
        QueuePcmForUplink(buf.data(), buf.size(), uplink_frame_samples);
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

    // Local barge-in: with an echo-cancelled capture (WebRTC AEC or a backend
    // front-end like the ReSpeaker VEP), the assistant's own voice is cancelled,
    // so a sustained VAD speech onset while kSpeaking means the user is talking
    // over the reply. Abort the speech and re-listen (same effect as a wake
    // word, but it does not require one). Off without echo cancellation, where
    // the TTS echo would make the VAD fire immediately and self-interrupt.
    //
    // Additionally gated on config_.barge_in (off by default on the R1): there
    // the AEC3 does not fully cancel the speaker echo, so the VAD fires on the
    // assistant's own voice (log: "[wake] local VAD barge-in while speaking")
    // and every reply is cut off. With barge_in off, only the wake word (KWS)
    // interrupts the assistant.
    if (barge_in && full_duplex && State() == DeviceState::kSpeaking) {
        static constexpr int64_t kBargeInSustainMs = 250;
        static constexpr int64_t kBargeInCooldownMs = 1500;
        const int64_t now = NowMs();
        if (vad_.speaking()) {
            if (barge_speech_start_ms_ == 0) {
                barge_speech_start_ms_ = now;
            } else if (now - barge_speech_start_ms_ >= kBargeInSustainMs &&
                       now - last_barge_in_ms_ > kBargeInCooldownMs) {
                last_barge_in_ms_ = now;
                barge_speech_start_ms_ = 0;
                XZ_LOGW("[wake] local VAD barge-in while speaking (level=%d)",
                        vad_.level());
                PostEvent({AppEvent::kBargeIn});
            }
        } else {
            barge_speech_start_ms_ = 0;
        }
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
        (State() == DeviceState::kMusic && !aec_active);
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

// Append one capture frame (or digital silence when data == nullptr) to the
// encoder queue. Real-time audio never blocks the capture path: if the network
// stalls, drop the OLDEST whole frames to keep Opus frame alignment.
void App::QueuePcmForUplink(const int16_t* data, size_t samples,
                            size_t frame_samples) {
    if (samples == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(pcm_mutex_);
    if (pcm_queue_.size() + samples > kMaxPcmQueueSamples) {
        const size_t excess = pcm_queue_.size() + samples - kMaxPcmQueueSamples;
        size_t drop = 0;
        if (frame_samples > 0) {
            drop = (excess / frame_samples) * frame_samples;
        } else {
            drop = excess;
        }
        if (drop > pcm_queue_.size()) {
            drop = pcm_queue_.size();
        }
        pcm_queue_.erase(pcm_queue_.begin(), pcm_queue_.begin() + drop);
    }
    if (data != nullptr) {
        pcm_queue_.insert(pcm_queue_.end(), data, data + samples);
    } else {
        pcm_queue_.insert(pcm_queue_.end(), samples, 0);
    }
}

// Capture thread only: keep the last max_samples of audio so the first
// syllable is not lost when the VAD opens the gate. Frame-aligned trimming
// keeps the replay a clean sequence of the same frames the live path feeds.
void App::AppendUplinkPreroll(const int16_t* data, size_t samples,
                              size_t max_samples, size_t frame_samples) {
    if (data == nullptr || samples == 0) {
        return;
    }
    if (max_samples == 0) {
        uplink_preroll_.clear();
        return;
    }
    uplink_preroll_.insert(uplink_preroll_.end(), data, data + samples);
    if (uplink_preroll_.size() <= max_samples) {
        return;
    }
    size_t drop = uplink_preroll_.size() - max_samples;
    if (frame_samples > 0) {
        drop = ((drop + frame_samples - 1) / frame_samples) * frame_samples;
    }
    if (drop > uplink_preroll_.size()) {
        drop = uplink_preroll_.size();
    }
    uplink_preroll_.erase(uplink_preroll_.begin(), uplink_preroll_.begin() + drop);
}

void App::ResetUplinkGate() {
    uplink_gate_reset_.store(true);
    uplink_gate_open_.store(false);
    local_speech_active_.store(false);
}

void App::BeginFollowupWindow(int window_ms, const char* reason) {
    if (!session_active_ || !followup_enabled_ || window_ms <= 0) {
        followup_deadline_ms_.store(0);
        return;
    }
    followup_deadline_ms_.store(NowMs() + window_ms);
    XZ_LOGI("[followup] %s: %d ms", reason != nullptr ? reason : "", window_ms);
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

// Arm the post-playback uplink guard. Called on the event-loop thread when the
// speaker is cut (tts:stop / wake interrupt). The capture callback compares
// against tx_resume_at_ms_ and skips the uplink until it elapses, so the samples
// that were recorded while the speaker was still sounding are not sent to the
// server as user speech.
void App::ArmTxResumeGuard() {
    bool device_aec = false;
    int guard_ms = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        device_aec = config_.use_aec || (audio_ && audio_->echo_cancelled());
        guard_ms = config_.tx_resume_guard_ms;
    }
    // With a device-side echo canceller (WebRTC AEC3 or a backend front-end)
    // the TTS tail is cancelled in the capture path, so the guard would only
    // delay the user's next utterance. It exists for the no-AEC default, where
    // the tail would otherwise reach the server ASR, so skip it when AEC runs.
    if (device_aec || guard_ms <= 0) {
        tx_resume_at_ms_.store(0);
        return;
    }
    // Extend (never shorten) an existing guard so overlapping stops keep the
    // full drain window.
    const int64_t until = NowMs() + guard_ms;
    if (until > tx_resume_at_ms_.load()) {
        tx_resume_at_ms_.store(until);
    }
}

uint32_t App::PopUplinkTimestamp() {
    // Server-side AEC: the uplink carries the server timestamp of the downlink
    // frame the speaker is playing right now, so the server can align its echo
    // reference. FIFO of the frames handed to the speaker; 0 if none.
    std::lock_guard<std::mutex> lock(uplink_ts_mutex_);
    if (uplink_ts_queue_.empty()) {
        return 0;
    }
    const uint32_t ts = uplink_ts_queue_.front();
    uplink_ts_queue_.pop_front();
    return ts;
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
    // Drain the whole queue in one lock (swap is O(1)) and process it outside
    // the lock. The old code locked/unlocked per sample and slept 5 ms while
    // still holding pcm_mutex_, which competed with the capture thread.
    std::deque<int16_t> batch;
    while (running_) {
        batch.clear();
        {
            std::lock_guard<std::mutex> lock(pcm_mutex_);
            batch.swap(pcm_queue_);
        }
        if (batch.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        for (int16_t sample : batch) {
            frame.push_back(sample);
            if (frame.size() == frame_samples) {
                if (encoder_) {
                    std::vector<uint8_t> opus;
                    if (encoder_->Encode(frame.data(), frame.size(), opus) &&
                        !opus.empty()) {
                        auto packet = std::make_unique<AudioStreamPacket>();
                        packet->sample_rate = sample_rate;
                        packet->frame_duration = frame_duration_ms;
                        packet->timestamp = PopUplinkTimestamp();
                        packet->payload = std::move(opus);
                        protocol_->SendAudio(std::move(packet));
                    }
                }
                frame.clear();
            }
        }
    }
}

// Decodes server Opus audio and drives the output device. Runs on its own
// thread so audio_->Play() blocking (up to a few seconds when the R1's OpenSL
// consumer stalls) never freezes the event loop. Packets are tagged with the
// playback generation at enqueue time; a flush bumps the generation so anything
// captured before it is discarded.
void App::PlaybackLoop() {
    while (running_) {
        playback_heartbeat_ms_.store(NowMs());
        PendingAudio item;
        {
            std::unique_lock<std::mutex> lock(playback_mutex_);
            playback_cv_.wait_for(lock, std::chrono::milliseconds(200), [this] {
                return !running_ || !playback_queue_.empty();
            });
            if (!running_) {
                break;
            }
            if (playback_queue_.empty()) {
                continue;
            }
            item = std::move(playback_queue_.front());
            playback_queue_.pop_front();
        }
        // Dropped by a flush that happened after this packet was enqueued.
        if (item.generation != playback_generation_.load() || item.packet == nullptr) {
            continue;
        }
        if (calib_ && calib_->calibrating()) {
            continue;  // AEC calibration owns the speaker.
        }
        // Music owns the speaker (TTS and music never overlap on the R1). A TTS
        // packet that shows up while a track plays is stale - typically the tail
        // of a stream the server kept sending after tts:stop. Pushing it would
        // only block Play() for 2 s before dropping it (and can starve the
        // track), so discard it here. kIdle is the same case after a speaking
        // stall / session end: the reply is over, only the server's leftover
        // stream remains, and a new reply re-enters through kSpeaking with its
        // own tts:start (a real reply is never played from kIdle -> the common
        // turn path is kListening -> kSpeaking).
        if (State() == DeviceState::kIdle || State() == DeviceState::kMusic) {
            continue;
        }
        // Re-init the decoder if the server changed the downlink sample rate.
        if (item.packet->sample_rate > 0 &&
            item.packet->sample_rate != decode_codec_->decoder_sample_rate()) {
            if (!decode_codec_->InitDecoder(item.packet->sample_rate)) {
                XZ_LOGE("[app] re-init decoder failed @ %d Hz", item.packet->sample_rate);
                continue;
            }
        }
        if (!decode_codec_->Decode(item.packet->payload.data(),
                                   item.packet->payload.size(), decode_pcm_)) {
            XZ_LOGE("[app] opus decode failed (len=%zu)", item.packet->payload.size());
            continue;
        }
        if (decode_pcm_.empty()) {
            continue;
        }
        // Feeding the speaking-progress watchdog: remember when the reply last
        // produced *audible* TTS. A broken backend can stream empty frames (or
        // trickle a 60 ms frame every few seconds) for minutes; the event loop
        // ends the session when this goes stale by kSpeakingSilenceMs. Only
        // measured while kSpeaking so music/prompts don't count.
        if (State() == DeviceState::kSpeaking &&
            PcmRmsLevel01(decode_pcm_.data(), decode_pcm_.size()) >= kTtsSilenceRms) {
            last_loud_tts_ms_.store(NowMs());
        }
        XZ_LOGD("[app] decoded %zu samples -> audio_->Play", decode_pcm_.size());
        audio_->Play(decode_pcm_.data(), decode_pcm_.size());
        // Server-side AEC alignment: remember the server timestamp of the
        // downlink frame now handed to the speaker, so the uplink can tell the
        // server which of its own TTS frames the mic is echoing right now (see
        // PopUplinkTimestamp). Mirrors xiaozhi-esp32's output-task timestamp
        // queue. Only v2 carries a downlink timestamp; v1/v3 stay 0.
        if (item.packet->timestamp > 0) {
            std::lock_guard<std::mutex> lock(uplink_ts_mutex_);
            if (uplink_ts_queue_.size() >= kMaxUplinkTsQueue) {
                uplink_ts_queue_.pop_front();
            }
            uplink_ts_queue_.push_back(item.packet->timestamp);
        }
        // Drive the LED level while the assistant speaks (kSpeaking).
        if (led_) {
            led_->SetLevel(PcmRmsLevel01(decode_pcm_.data(), decode_pcm_.size()));
        }
        // Queue/forward the far-end (TTS) PCM as the AEC render reference. With
        // helper_aec it goes to the 4-mic helper; otherwise it is fed to AEC3
        // from the capture thread after the echo-path delay (see FeedAecRender).
        QueueRenderReference(decode_pcm_.data(), decode_pcm_.size());
    }
}

// Drops queued/playing TTS audio. Bumps the generation so the playback thread
// discards packets that were already in flight, then clears the device buffer.
void App::FlushAudioPlayback() {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        playback_queue_.clear();
        playback_generation_.fetch_add(1);
    }
    // Dropped audio can no longer be echoed, so its server timestamps are stale:
    // without this the server would align its reference to a frame that is not
    // playing (half-duplex never drains the queue while TTS plays).
    {
        std::lock_guard<std::mutex> lock(uplink_ts_mutex_);
        uplink_ts_queue_.clear();
    }
    if (audio_) {
        audio_->FlushPlayback();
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
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        session_idle_timeout_ms_ =
            static_cast<int64_t>(config_.session_idle_timeout_s) * 1000;
        followup_enabled_ = config_.continuous_mode != "always";
        first_turn_window_ms_ = std::max(0, config_.first_turn_window_ms);
        followup_window_ms_ = std::max(0, config_.followup_window_ms);
    }
    if (State() == DeviceState::kSpeaking) {
        // Interrupting the assistant mid-TTS (wake word / space): a music.play
        // held for this reply is cancelled (paused) so it cannot start once
        // the state leaves kSpeaking.
        CancelDeferredMusic();
        // Abort the speech, drop the buffered AEC render reference and request
        // an AEC reset (mirrors the tts:stop path). Without this the ~670 ms of
        // already-queued far-end samples keep the echo canceller suppressing
        // the user's voice for the first 1-2 s of the new utterance.
        protocol_->SendAbortSpeaking();
        {
            std::lock_guard<std::mutex> lock(render_mutex_);
            render_queue_.clear();
        }
        aec_reset_pending_.store(true);
        // Same speaker-drain guard as the tts:stop path: the mic keeps delivering
        // samples recorded while the reply was still sounding, so hold the
        // uplink briefly before the new utterance is streamed.
        ArmTxResumeGuard();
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
    // Start the first turn from a clean gate/pre-roll state and arm the
    // first-turn window. The capture thread consumes the reset flag on its
    // next frame, which is also when the local VAD starts deciding.
    ResetUplinkGate();
    SetState(DeviceState::kListening);
    BeginFollowupWindow(first_turn_window_ms_, "first turn");
    protocol_->SendStartListening(mode);
    FlushAudioPlayback();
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
    std::string wake_mode;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        prompt_dir = config_.prompt_dir;
        wake_mode = config_.wake_prompt_mode;
    }
    const bool prompt_on = prompt_ != nullptr && !prompt_dir.empty();
    // "voice" keeps the legacy behaviour (prompt first, then the session). All
    // other modes start listening immediately (plan B) and play the cue as an
    // overlay, so a command spoken right after the wake word is not lost.
    const bool legacy_voice = prompt_on && wake_mode == "voice";
    switch (st) {
        case DeviceState::kIdle:
            if (!legacy_voice) {
                HandleStartListening(DefaultListeningMode());
                PlayWakeCue();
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
            if (!legacy_voice) {
                // HandleStartListening pauses the track, sets music_suspended_
                // and enters kListening; the cue then plays on top.
                HandleStartListening(DefaultListeningMode());
                PlayWakeCue();
            } else {
                // Enter kPrompting BEFORE pausing the player: its kPaused
                // observer (which moves kMusic -> kListening and clears
                // music_suspended_) would otherwise clobber our pending wake.
                SetState(DeviceState::kPrompting);
                if (media_player_ &&
                    media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
                    media_player_->Pause();
                }
                music_suspended_ = true;
                last_speech_ms_.store(NowMs());
                if (prompt_->Play(prompt_dir + "/wake.wav", "wake")) {
                    wake_prompt_pending_ = true;
                } else {
                    HandleStartListening(DefaultListeningMode());
                }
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

// Plan B: the session is already listening when this runs. Play the wake cue
// as an overlay and keep the uplink closed while it sounds (+ a short guard),
// so the cue echo cannot reach ASR.
void App::PlayWakeCue() {
    std::string dir;
    std::string mode;
    int defer_ms = 600;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        dir = config_.prompt_dir;
        mode = config_.wake_prompt_mode;
        defer_ms = std::max(0, config_.wake_prompt_defer_ms);
    }
    if (dir.empty() || prompt_ == nullptr || mode == "off") {
        return;
    }
    if (mode == "deferred_voice") {
        // Listen first; only cue if the user has not started speaking.
        wake_speech_heard_.store(false);
        wake_prompt_due_ms_.store(NowMs() + defer_ms);
        return;
    }
    if (mode == "beep") {
        // Do NOT gate the uplink for the beep: it is a short non-speech tone
        // (150 ms < uplink_open_ms), so it cannot open the VAD gate on its own,
        // but gating would swallow the first ~700 ms of a command spoken right
        // after the wake word. The user's speech and the pre-roll do the work.
        prompt_guard_until_ms_.store(0);
        prompt_guard_mute_preroll_.store(false);
        prompt_->Play(dir + "/wake_beep.wav", "wake_beep");
    } else {
        prompt_guard_mute_preroll_.store(true);
        if (prompt_->Play(dir + "/wake.wav", "wake_voice")) {
            prompt_guard_until_ms_.store(NowMs() + 2500);
        }
    }
}

void App::PlayDeferredVoicePrompt() {
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        dir = config_.prompt_dir;
    }
    if (dir.empty() || prompt_ == nullptr) {
        return;
    }
    // The user stayed silent for the defer window: play the spoken cue. Drop the
    // pre-roll (the cue is speech and must not be uploaded).
    prompt_guard_mute_preroll_.store(true);
    if (prompt_->Play(dir + "/wake.wav", "wake_voice")) {
        prompt_guard_until_ms_.store(NowMs() + 2500);
    }
}

void App::HandlePromptDone(const std::string& slot) {
    if (slot == "alarm") {
        if (alarm_paused_music_) {
            alarm_paused_music_ = false;
            if (media_player_ &&
                media_player_->State() == IMediaPlayer::PlayerState::kPaused) {
                media_player_->Resume();  // observer drives kMusic
            }
        }
        return;
    }
    if (slot == "wake_beep") {
        // Non-speech cue: never gate the uplink for it (see PlayWakeCue).
        return;
    }
    if (slot == "wake_voice") {
        int guard_ms = 250;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            guard_ms = std::max(0, config_.wake_prompt_guard_ms);
        }
        // The spoken cue finished (the player already waited its tail): keep the
        // uplink closed a little longer, then the normal VAD/gate takes over.
        prompt_guard_until_ms_.store(NowMs() + guard_ms);
        return;
    }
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
        case AppEvent::kBargeIn:
            // User spoke over the reply (AEC on, local VAD): abort + re-listen.
            // Dispatch through HandleWakeWord so the state at handling time
            // decides the action; not counted as a wake.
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
            HandlePromptDone(ev.prompt_slot);
            break;
        case AppEvent::kLinkUp:
            // Network thread established the server link. Covers the initial
            // connect and every reconnect; the state/flags are event-loop owned.
            link_was_up_ = true;
            TouchServerActivity();
            ExitProvisioning();
            {
                std::lock_guard<std::mutex> lock(provision_mutex_);
                ap_provision_consider_ms_ = 0;
                ap_provision_auto_blocked_ = false;
            }
            SetState(IdleOrMusic());
            break;
        case AppEvent::kLinkDown:
            HandleDisconnected();
            break;
        case AppEvent::kServerJson: {
            // Parse + handle the JSON the network thread serialized for us.
            std::deque<std::string> batch;
            {
                std::lock_guard<std::mutex> lock(server_json_mutex_);
                batch.swap(server_json_queue_);
            }
            for (auto& s : batch) {
                cJSON* root = cJSON_Parse(s.c_str());
                if (root != nullptr) {
                    HandleServerJson(root);
                    cJSON_Delete(root);
                }
            }
            break;
        }
    }
}

// Effective playback volume (0-100): the Android system volume when the
// system-volume controller is available (APK), else the AudioIO software
// playback volume (CLI/host). All volume entry points - status page, volume.*
// MCP tools, physical volume keys - share this, so they stay consistent.
int App::CurrentVolume() const {
    int v = -1;
    if (volume_ && volume_->Available()) {
        v = volume_->Volume();
    }
    if (v < 0) {
        v = audio_ ? audio_->Volume() : 50;
    }
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    // Report the capped value even if the system volume was raised behind our
    // back; the event loop re-applies the ceiling to the actual stream.
    int cap = max_volume_.load();
    if (cap < 0) cap = 0;
    if (cap > 100) cap = 100;
    if (v > cap) v = cap;
    // Publish for the AEC render path (which must not call JNI from the
    // capture thread; see FeedAecRender).
    render_volume_.store(v);
    return v;
}

void App::SetCurrentVolume(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    // Hard ceiling (config `max_volume`). Single choke point for the web
    // slider, MCP volume tools, physical keys, mute-restore and AEC calib.
    int cap = max_volume_.load();
    if (cap < 0) cap = 0;
    if (cap > 100) cap = 100;
    if (vol > cap) vol = cap;
    // Keep the AEC render-reference scale in sync without a capture-thread JNI
    // call. Store before applying: if the system clamps differently, the next
    // CurrentVolume() refresh corrects it.
    render_volume_.store(vol);
    // Setting a non-zero volume implicitly unmutes (volume keys / web slider).
    if (vol > 0) {
        muted_.store(false);
    }
    if (volume_ && volume_->Available()) {
        volume_->SetVolume(vol);
        return;
    }
    if (audio_) {
        audio_->SetVolume(vol);
    }
}

void App::SetMuted(bool muted) {
    if (muted == muted_.load()) {
        return;
    }
    if (muted) {
        mute_saved_volume_.store(CurrentVolume());
        SetCurrentVolume(0);
        muted_.store(true);
    } else {
        muted_.store(false);
        SetCurrentVolume(mute_saved_volume_.load());
    }
}

std::string App::DeviceStatusJson() {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "state", StateName(State()));
    cJSON_AddNumberToObject(root, "volume", CurrentVolume());
    cJSON_AddBoolToObject(root, "muted", muted_.load());
    cJSON_AddBoolToObject(root, "session_active", session_active_);
    cJSON_AddStringToObject(root, "firmware", kFirmwareVersion);
    cJSON_AddNumberToObject(root, "aec_render_delay_ms", SnapshotConfig().aec_render_delay_ms);

    // music
    cJSON* music = cJSON_CreateObject();
    if (media_player_) {
        const char* ms = "idle";
        if (media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
            ms = "playing";
        } else if (media_player_->State() == IMediaPlayer::PlayerState::kPaused) {
            ms = "paused";
        }
        cJSON_AddStringToObject(music, "state", ms);
        cJSON_AddStringToObject(music, "url", media_player_->CurrentUrl().c_str());
        cJSON_AddStringToObject(music, "title", media_player_->CurrentTitle().c_str());
        cJSON_AddStringToObject(music, "artist", media_player_->CurrentArtist().c_str());
        cJSON_AddNumberToObject(music, "position_ms", media_player_->PositionMs());
    }
    cJSON_AddItemToObject(root, "music", music);

    // led / bluetooth / wifi status objects are already JSON; embed them.
    auto embed = [&](const char* key, const std::string& json) {
        cJSON* obj = cJSON_Parse(json.c_str());
        if (obj != nullptr) {
            cJSON_AddItemToObject(root, key, obj);
        } else {
            cJSON_AddNullToObject(root, key);
        }
    };
    embed("led", led_ ? led_->StatusJson(LedSceneOf(State())) : std::string("{\"available\":false}"));
    embed("bluetooth",
          (bluetooth_ && bluetooth_->Available()) ? bluetooth_->StatusJson()
                                                  : std::string("{\"available\":false}"));
    embed("wifi",
          (wifi_ && wifi_->Available()) ? wifi_->StatusJson()
                                        : std::string("{\"available\":false}"));

    SystemInfo si;
    {
        std::lock_guard<std::mutex> lock(sys_monitor_mutex_);
        si = sys_monitor_.Sample();
    }
    cJSON* sys = cJSON_CreateObject();
    cJSON_AddStringToObject(sys, "model", si.model.c_str());
    cJSON_AddNumberToObject(sys, "uptime_s", si.uptime_seconds);
    cJSON_AddNumberToObject(sys, "cpu_percent", si.cpu_percent);
    cJSON_AddNumberToObject(sys, "mem_used_mb", si.mem_used_mb);
    cJSON_AddNumberToObject(sys, "mem_total_mb", si.mem_total_mb);
    cJSON_AddItemToObject(root, "system", sys);

    char* str = cJSON_PrintUnformatted(root);
    std::string out = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
    return out;
}

std::string App::SystemInfoJson() {
    Config cfg = SnapshotConfig();
    SystemInfo si;
    {
        std::lock_guard<std::mutex> lock(sys_monitor_mutex_);
        si = sys_monitor_.Sample();
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", kFirmwareName);
    cJSON_AddStringToObject(root, "firmware", kFirmwareVersion);
    cJSON_AddStringToObject(root, "model", si.model.c_str());
    cJSON_AddStringToObject(root, "device_id", cfg.device_id.c_str());
    cJSON_AddNumberToObject(root, "uptime_s", si.uptime_seconds);
    cJSON_AddNumberToObject(root, "cpu_percent", si.cpu_percent);
    cJSON_AddNumberToObject(root, "mem_used_mb", si.mem_used_mb);
    cJSON_AddNumberToObject(root, "mem_total_mb", si.mem_total_mb);
    char* str = cJSON_PrintUnformatted(root);
    std::string out = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
    return out;
}

void App::PersistTimers() {
    if (timer_ == nullptr) {
        return;
    }
    std::string path;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        config_.timers = timer_->Snapshot();
        path = config_.config_path;
    }
    if (!path.empty()) {
        SaveConfigFile(path, SnapshotConfig());
    }
}

void App::StopSpeaking() {
    if (State() != DeviceState::kSpeaking) {
        return;
    }
    fprintf(stderr, "\n[session.stop_speaking] aborted assistant speech\n");
    CancelDeferredMusic();
    if (protocol_ && protocol_->IsConnected()) {
        protocol_->SendAbortSpeaking();
    }
    {
        std::lock_guard<std::mutex> lock(render_mutex_);
        render_queue_.clear();
    }
    aec_reset_pending_.store(true);
    FlushAudioPlayback();
    ArmTxResumeGuard();
    SetState(DeviceState::kListening);
}

void App::HandleTimerFired(const TimerInfo& t) {
    XZ_LOGI("[timer] fired id=%d type=%s label=%s", t.id, t.alarm ? "alarm" : "timer",
            t.label.c_str());
    fprintf(stderr, "\n[timer] %s #%d %s\n", t.alarm ? "alarm" : "timer", t.id,
            t.label.c_str());

    // Notify the server so it can have the assistant announce the timer.
    if (protocol_ && protocol_->IsConnected()) {
        cJSON* params = cJSON_CreateObject();
        cJSON_AddNumberToObject(params, "id", t.id);
        cJSON_AddStringToObject(params, "type", t.alarm ? "alarm" : "timer");
        cJSON_AddBoolToObject(params, "daily", t.daily);
        cJSON_AddStringToObject(params, "label", t.label.c_str());
        cJSON* payload = cJSON_CreateObject();
        cJSON_AddStringToObject(payload, "jsonrpc", "2.0");
        cJSON_AddStringToObject(payload, "method", "notifications/timer");
        cJSON_AddItemToObject(payload, "params", params);
        char* str = cJSON_PrintUnformatted(payload);
        if (str != nullptr) {
            protocol_->SendMcpMessage(str);
            cJSON_free(str);
        }
        cJSON_Delete(payload);
    }

    // Ring locally. If the assistant is mid-reply, cut it so the chime is heard.
    if (State() == DeviceState::kSpeaking) {
        CancelDeferredMusic();
        if (protocol_ && protocol_->IsConnected()) {
            protocol_->SendAbortSpeaking();
        }
        {
            std::lock_guard<std::mutex> lock(render_mutex_);
            render_queue_.clear();
        }
        aec_reset_pending_.store(true);
        FlushAudioPlayback();
        SetState(DeviceState::kListening);
    }

    std::string prompt_dir;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        prompt_dir = config_.prompt_dir;
    }
    if (prompt_ == nullptr || prompt_dir.empty() || prompt_->Playing()) {
        return;  // no audio path, or a prompt is already playing
    }
    // Pause music so the chime is audible; resumed when the prompt finishes.
    if (media_player_ && media_player_->State() == IMediaPlayer::PlayerState::kPlaying) {
        media_player_->Pause();
        alarm_paused_music_ = true;
    }
    std::string file = prompt_dir + "/alarm.wav";
    FILE* f = fopen(file.c_str(), "rb");
    if (f != nullptr) {
        fclose(f);
    } else {
        file = prompt_dir + "/wake.wav";
    }
    prompt_->Play(file, "alarm");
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

    // The echo must be strong enough to measure, but never above the user's
    // configured ceiling (calibrating is not a reason to blast the speaker).
    int cal_cap = max_volume_.load();
    if (cal_cap < 0) cal_cap = 0;
    if (cal_cap > 100) cal_cap = 100;
    const int cal_target = cal_cap < 80 ? cal_cap : 80;
    const int old_vol = audio_ ? audio_->Volume() : 100;
    const int cal_vol = old_vol < cal_target ? cal_target : old_vol;
    XZ_LOGI("[aec-calib] starting (volume %d%%, ceiling %d%%)", cal_vol, cal_cap);
    fprintf(stderr, "[aec-calib] starting at volume %d%% (ceiling %d%%)\n",
            cal_vol, cal_cap);

    // With the system-volume controller active the audible level is the Android
    // system volume (the internal software volume is fixed at 100): raise the
    // system volume so the calibration burst produces a measurable echo, and
    // restore it afterwards.
    const bool sys_vol_avail = volume_ && volume_->Available();
    const int old_sys_vol = sys_vol_avail ? volume_->Volume() : -1;
    if (sys_vol_avail && old_sys_vol < cal_target) {
        volume_->SetVolume(cal_target);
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

// Plays a known broadband signal through the normal playback path (audio_->Play)
// and injects the exact same PCM into the AEC render queue, so the regular
// capture/AEC pipeline sees a controlled far-end signal. The WAV dumps
// (dump_wav_path / dump_raw_wav_path) then give a repeatable ERLE measurement.
void App::RunAecSelfTest(int seconds, bool use_prompt) {
    if (audio_ == nullptr ||
        (!helper_aec_ && (aec_ == nullptr || !aec_->echo_cancellation_enabled()))) {
        XZ_LOGW("[aec-test] unavailable (audio or AEC missing)");
        return;
    }
    if (State() == DeviceState::kSpeaking || State() == DeviceState::kMusic) {
        XZ_LOGW("[aec-test] busy (state=%s)", StateName(State()));
        return;
    }
    if (seconds < 1) seconds = 1;
    if (seconds > 30) seconds = 30;

    if (use_prompt) {
        // Loop the device-side wake prompt ("在的"): speech, fed through the same
        // audio_->Play + AEC render path as TTS. Preferred for ERLE measurement
        // on the R1, where the asynchronous playback/capture resampling makes
        // broadband white noise decorrelate.
        std::string prompt_dir;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            prompt_dir = config_.prompt_dir;
        }
        if (prompt_ == nullptr || prompt_dir.empty()) {
            XZ_LOGW("[aec-test] prompt unavailable (prompt_dir empty)");
            return;
        }
        const int64_t until = NowMs() + static_cast<int64_t>(seconds) * 1000;
        XZ_LOGI("[aec-test] start %d s (prompt loop)", seconds);
        while (NowMs() < until) {
            // Play() joins the previous prompt thread before starting the next,
            // so this naturally paces to the prompt duration.
            if (!prompt_->Play(prompt_dir + "/wake.wav", "aectest")) {
                break;
            }
        }
        XZ_LOGI("[aec-test] done");
        return;
    }

    int rate = 0;
    int frame_ms = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        rate = config_.sample_rate;
        frame_ms = config_.frame_duration_ms;
    }
    if (rate <= 0 || frame_ms <= 0) {
        return;
    }
    const size_t frame_samples = static_cast<size_t>(rate) * frame_ms / 1000;
    std::vector<int16_t> frame(frame_samples);
    unsigned seed = 0x5eed1234u;
    const int64_t total = static_cast<int64_t>(seconds) * rate;
    XZ_LOGI("[aec-test] start %d s (%zu samples/frame)", seconds, frame_samples);
    for (int64_t off = 0; off < total; off += static_cast<int64_t>(frame_samples)) {
        for (size_t i = 0; i < frame_samples; i++) {
            seed = seed * 1103515245u + 12345u;
            frame[i] = static_cast<int16_t>((static_cast<int>((seed >> 16) & 0xffff) - 32768) / 4);
        }
        audio_->Play(frame.data(), frame.size());
        // Same timing as TTS: queue or forward the reference when the frame is
        // handed to the speaker.
        QueueRenderReference(frame.data(), frame.size());
    }
    XZ_LOGI("[aec-test] done");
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
    // transition happens here (from HandleEvent(), fed by the network / capture
    // / media / prompt / HTTP threads). It no longer touches the socket or the
    // audio device, so it can never be blocked by slow I/O.
    event_thread_id_ = std::this_thread::get_id();
    int64_t last_provision_check_ms = 0;
    int64_t last_volume_refresh_ms = 0;
    while (running_) {
        event_heartbeat_ms_.store(NowMs());
        // Drain events queued by foreign threads (wake word, keyboard, media
        // decode, network link transitions/server JSON). Blocks up to 10 ms for
        // the next event so a pending wake/toggle is handled promptly.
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

        // Deferred wake cue: if the user has not spoken since the wake, play
        // the "在的" cue now (the session is already listening).
        const int64_t cue_due = wake_prompt_due_ms_.load();
        if (cue_due > 0 && NowMs() >= cue_due) {
            wake_prompt_due_ms_.store(0);
            if (!wake_speech_heard_.load() && State() == DeviceState::kListening) {
                PlayDeferredVoicePrompt();
            }
        }

        // Device-side timers/alarms (self.timer.*): ring any that are due. Gate
        // on the prompt player being free so a chime is not skipped (Play()
        // would otherwise block joining the in-flight prompt thread).
        if (timer_ && (prompt_ == nullptr || !prompt_->Playing())) {
            std::vector<TimerInfo> due = timer_->PopDue(NowEpochMs());
            for (const auto& t : due) {
                HandleTimerFired(t);
            }
            if (!due.empty()) {
                PersistTimers();  // daily alarms may have been rescheduled
            }
        }

        // OpenSL watchdog: the R1's player can silently stop pulling queued
        // buffers (it does not always resume after an underrun), which would
        // freeze the playback thread through Play()'s wait. Re-assert PLAYING /
        // reset the queue every ~2 s; a no-op when nothing is queued.
        if (audio_ && (NowMs() - last_keepalive_ms_ >= 2000)) {
            last_keepalive_ms_ = NowMs();
            audio_->KeepPlaybackAlive();
        }

        // Refresh the cached playback volume used to scale the AEC render
        // reference. Keep this OFF the capture thread: there CurrentVolume()
        // maps to JNI + AudioManager binder calls, and doing that per 10 ms AEC
        // block starved capture on the R1 (see FeedAecRender). Twice a second
        // here is enough to follow external volume changes (volume keys/UI).
        if (volume_ && volume_->Available() &&
            NowMs() - last_volume_refresh_ms >= 500) {
            last_volume_refresh_ms = NowMs();
            const int cap = max_volume_.load();
            const int raw = volume_->Volume();
            if (raw > cap) {
                // Something outside the app (Android UI, Bluetooth AVRCP,
                // restored system state) raised the stream above the ceiling.
                // Pull it back; SetCurrentVolume() clamps and refreshes the
                // cached render level.
                XZ_LOGW("[volume] clamp system volume %d -> %d (max_volume)",
                        raw, cap);
                SetCurrentVolume(raw);
            } else {
                CurrentVolume();  // updates render_volume_
            }
        }

        // Continuous-conversation follow-up window. The capture thread
        // publishes the gate state atomically; only the event loop owns the
        // deadline and the session transition. If the gate opened, a turn is
        // in progress and the deadline is cancelled. If it closed without a
        // reply (max-turn guard), start a fresh follow-up window. When nobody
        // speaks before the deadline, close the session locally instead of
        // streaming the room to the server for another 120 s.
        if (running_ && session_active_ && State() == DeviceState::kListening) {
            if (uplink_gate_open_.load()) {
                followup_deadline_ms_.store(0);
            } else if (followup_enabled_ && followup_window_ms_ > 0 &&
                       followup_deadline_ms_.load() == 0) {
                BeginFollowupWindow(followup_window_ms_, "turn closed");
            } else {
                const int64_t deadline = followup_deadline_ms_.load();
                if (deadline > 0 && NowMs() > deadline &&
                    !local_speech_active_.load()) {
                    fprintf(stderr,
                            "\n[app] no speech in follow-up window; ending conversation\n");
                    EndSession(true);
                }
            }
        }

        if (protocol_ != nullptr && protocol_->IsConnected()) {
            // 120 s no server data while in a session (ESP32 aligned): the
            // server decided the conversation is over (e.g. goodbye), or it is
            // unreachable. End the session.
            if (running_ &&
                (State() == DeviceState::kListening ||
                 State() == DeviceState::kSpeaking) &&
                NowMs() - last_server_activity_ms_.load() > kSessionTimeoutMs) {
                fprintf(stderr, "\n[app] session idle for %lld s; ending conversation\n",
                        (long long)(kSessionTimeoutMs / 1000));
                EndSession(true);
            }
            // Wake-over-music rule: the device was woken over a playing track;
            // if the user then said nothing for 5 s, end the session and resume
            // the interrupted music.
            if (running_ && music_suspended_ &&
                State() == DeviceState::kListening &&
                !uplink_gate_open_.load() &&
                !local_speech_active_.load() &&
                NowMs() - last_speech_ms_.load() > kMusicInterruptSilenceMs) {
                fprintf(stderr, "\n[app] no speech for %d s; resuming music\n",
                        (int)(kMusicInterruptSilenceMs / 1000));
                EndSession(true, /*force_resume_music=*/true);
            }
            // Local session end: with session_idle_timeout_s set, end the
            // conversation once BOTH the user and the server have been silent
            // for that long, instead of waiting for the 120 s protocol timeout.
            // Gives a natural close (and stops the mic uplink).
            if (running_ && session_idle_timeout_ms_ > 0 &&
                State() == DeviceState::kListening &&
                !uplink_gate_open_.load() &&
                followup_deadline_ms_.load() == 0) {
                const int64_t now = NowMs();
                const int64_t last = std::max(last_speech_ms_.load(),
                                              last_server_activity_ms_.load());
                if (now - last > session_idle_timeout_ms_) {
                    fprintf(stderr,
                            "\n[app] session idle for %lld s; ending conversation\n",
                            (long long)(session_idle_timeout_ms_ / 1000));
                    EndSession(true);
                }
            }
            // Speaking stall: the server sent tts:start but the reply stopped
            // making progress. Three cases, all of which otherwise leave the
            // device in kSpeaking forever (the 120 s session timeout cannot
            // catch the silent-stream ones, because downlink audio keeps
            // arriving):
            //   - no server data at all for kSpeakingStallMs;
            //   - no audible TTS decoded for kSpeakingSilenceMs (a broken TTS
            //     backend streaming empty frames, or a slow trickle of them:
            //     "播报中" with no sound);
            //   - the reply exceeds the hard cap kSpeakingMaxMs.
            if (running_ && State() == DeviceState::kSpeaking) {
                const int64_t now = NowMs();
                const int64_t start = speaking_start_ms_.load();
                const char* stall = nullptr;
                const int64_t since = start > 0 ? now - start : -1;
                if (since > kSpeakingMaxMs) {
                    stall = "reply too long";
                } else if (now - last_server_activity_ms_.load() > kSpeakingStallMs) {
                    stall = "no server data";
                } else if (now - last_loud_tts_ms_.load() > kSpeakingSilenceMs) {
                    stall = "no audible TTS audio";
                }
                if (stall != nullptr) {
                    fprintf(stderr,
                            "\n[app] speaking stalled (%s, %lld s); ending session\n",
                            stall, (long long)(since / 1000));
                    EndSession(true, music_suspended_);
                }
            }
            // Music heartbeat: keep the server's no-voice session timeout from
            // dropping the connection while a track is playing.
            if (State() == DeviceState::kMusic &&
                NowMs() - last_music_beat_ms_ >= kMusicHeartbeatMs) {
                last_music_beat_ms_ = NowMs();
                SendMusicPlayingHeartbeat();
            }
        } else {
            // Not connected: drive AP provisioning auto-enter/back-off about
            // once a second (the network thread owns connect + polling).
            if (NowMs() - last_provision_check_ms >= 1000) {
                last_provision_check_ms = NowMs();
                UpdateProvisioning();
            }
        }
    }
}

// Network thread: owns Protocol::Connect() and Protocol::Poll(), so a slow DNS
// lookup, a black-hole TCP connect or a stalled socket can never freeze the
// event loop. Connects with exponential backoff; delivers JSON + link
// transitions to the event loop as events (audio goes straight to the playback
// queue from Protocol's callback).
void App::NetLoop() {
    int backoff_ms = kReconnectMinMs;
    bool first_attempt = true;
    while (running_) {
        if (protocol_ == nullptr) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        if (protocol_->IsConnected()) {
            backoff_ms = kReconnectMinMs;
            // Poll delivers frames; a drop fires OnDisconnected (kLinkDown).
            if (protocol_->Poll(50)) {
                continue;
            }
        }
        if (!first_attempt) {
            // Interruptible backoff wait (a stop request aborts it promptly).
            std::unique_lock<std::mutex> lock(net_mutex_);
            if (net_cv_.wait_for(lock, std::chrono::milliseconds(backoff_ms),
                                 [this] { return !running_; })) {
                break;
            }
        }
        first_attempt = false;
        if (!running_) {
            break;
        }
        // Snapshot the connection parameters (the HTTP thread may rewrite them
        // via POST /config at any moment).
        std::string server_url, token, device_id, client_id;
        int protocol_version = 1;
        bool server_aec = false;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            server_url = config_.server_url;
            token = config_.token;
            device_id = config_.device_id;
            client_id = config_.client_id;
            protocol_version = config_.protocol_version;
            // Server-side AEC is engaged exactly when the device is NOT running
            // its own echo canceller (WebRTC AEC3 via use_aec, or a backend
            // front-end such as the ReSpeaker VEP). Upstream xiaozhi-esp32
            // treats device AEC and server AEC as mutually exclusive; always
            // declaring `features.aec=true` made the server run a second,
            // mis-aligned AEC. This also tells the server to use the downlink
            // timestamp the uplink now carries (see PopUplinkTimestamp).
            server_aec = !(config_.use_aec || (audio_ && audio_->echo_cancelled()));
        }
        protocol_->SetServerAec(server_aec);
        fprintf(stderr, "[app] connecting to %s...\n", server_url.c_str());
        if (protocol_->Connect(server_url, token, device_id, client_id, protocol_version)) {
            fprintf(stderr, "[app] connected\n");
            backoff_ms = kReconnectMinMs;
            PostEvent({AppEvent::kLinkUp});
        } else {
            backoff_ms = std::min(backoff_ms * 2, kReconnectMaxMs);
            fprintf(stderr, "[app] connect failed; retry in %d ms\n", backoff_ms);
        }
    }
}

// Watches the event loop and playback thread. The R1's OpenSL output can wedge
// silently; Play() then blocks the playback thread and the device goes mute
// without any state change. A stale heartbeat logs it and pokes the output
// device (KeepPlaybackAlive resets a stuck queue; FlushPlayback unblocks a
// producer waiting for buffer space) so playback recovers on its own.
void App::WatchdogLoop() {
    constexpr int64_t kEventStallMs = 10 * 1000;
    constexpr int64_t kPlaybackStallMs = 10 * 1000;
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!running_) {
            break;
        }
        const int64_t now = NowMs();
        const int64_t ev = event_heartbeat_ms_.load();
        const int64_t pb = playback_heartbeat_ms_.load();
        if (ev > 0 && now - ev > kEventStallMs) {
            XZ_LOGE("[watchdog] event loop stalled for %lld ms", (long long)(now - ev));
            if (audio_) {
                audio_->KeepPlaybackAlive();
            }
        }
        if (pb > 0 && now - pb > kPlaybackStallMs) {
            XZ_LOGE("[watchdog] playback thread stalled for %lld ms", (long long)(now - pb));
            if (audio_) {
                audio_->FlushPlayback();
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
#if XZ_ENABLE_LOG_PAGE
        log_store_ = std::make_unique<LogStore>();
#endif
        config_server_ = std::make_unique<ConfigServer>(config_.config_path, config_);
        config_server_->SetConfigMutex(&config_mutex_);
#if XZ_ENABLE_LOG_PAGE
        config_server_->SetLogStore(log_store_.get());
#endif
        config_server_->Attach(*http_server_);
        config_server_->OnConfigSaved([this](const Config& cfg) {
            fprintf(stderr, "\n[config] saved by web UI; server_url=%s\n",
                    cfg.server_url.c_str());
            // Follow a live max_volume change and pull the current level down
            // immediately if it now exceeds the new ceiling.
            int max_vol = cfg.max_volume;
            if (max_vol < 0) max_vol = 0;
            if (max_vol > 100) max_vol = 100;
            max_volume_.store(max_vol);
            SetCurrentVolume(CurrentVolume());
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
            const bool paused =
                media_player_->State() == IMediaPlayer::PlayerState::kPaused;
            const std::string state = paused ? "已暂停" : "播放中";
            // Prefer the metadata supplied by the server through
            // self.music.play; never show the raw URL/filename (cache URLs are
            // percent-encoded and look like garbled text).
            const std::string title = media_player_->CurrentTitle();
            const std::string artist = media_player_->CurrentArtist();
            if (title.empty() && artist.empty()) {
                return state;
            }
            std::string out = state + " · ";
            if (!title.empty()) {
                out += title;
            }
            if (!artist.empty()) {
                if (!title.empty()) {
                    out += " - ";
                }
                out += artist;
            }
            return out;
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
        config_server_->SetConversationStatusProvider(
            [this](bool& uplink_gate_open, int& followup_remaining_ms) {
                uplink_gate_open = uplink_gate_open_.load();
                const int64_t deadline = followup_deadline_ms_.load();
                const int64_t now = NowMs();
                followup_remaining_ms =
                    deadline > now ? static_cast<int>(deadline - now) : 0;
            });
        // Capture path shown under the status page's mic level meter. On the R1
        // this makes it obvious whether the 4-mic front-end is actually in use
        // (and connected) instead of the OpenSL/system-HAL fallback.
        config_server_->SetCaptureStatusProvider(
            [this](std::string& info, bool& is_4mic) {
                std::string backend;
                bool use_aec = false;
                {
                    std::lock_guard<std::mutex> lock(config_mutex_);
                    backend = config_.capture_backend;
                    use_aec = config_.use_aec;
                }
                const bool local_aec =
                    use_aec || (audio_ != nullptr && audio_->echo_cancelled());
                is_4mic = audio_ != nullptr && audio_->capture_is_4mic();
                if (audio_ == nullptr) {
                    info = "音频未启用";
                    return;
                }
                if (is_4mic) {
                    info = "4mic（RK_MA4）· 波束成形 · helper ";
                    info += audio_->capture_connected() ? "已连接" : "重连中";
                    // tools/uni4mic_helper.c keeps the Unisound front-end's own
                    // AEC off; only the app-side AEC3 (use_aec) may run.
                    info += " · 内置AEC关 · 本机AEC";
                    info += local_aec ? "开" : "关";
                    return;
                }
                info = (backend == "uni4mic")
                           ? "OpenSL 回退（4mic helper 未连接）"
                           : "OpenSL（系统 HAL 直通）";
                info += local_aec ? " · 本机AEC开" : " · 本机AEC关";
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
        config_server_->SetAecSelfTestCallback([this](int seconds, bool use_prompt) {
            RunAecSelfTest(seconds, use_prompt);
        });
        config_server_->SetAecDelaySetter([this](int ms) {
            std::string path;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                if (ms < 0) ms = 0;
                if (ms > 2000) ms = 2000;
                config_.aec_render_delay_ms = ms;
                path = config_.config_path;
            }
            if (!path.empty()) {
                SaveConfigFile(path, SnapshotConfig());
            }
            return ms;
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
    // Device-side wake prompt ("在的") and feedback/notification prompts
    // ("网络未连接", timer chime). Plays on the app audio path like TTS;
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
        QueueRenderReference(data, samples);
    });
    InitProtocol();
    InitMcp();
    last_server_activity_ms_.store(NowMs());
    last_speech_ms_.store(NowMs());
    if (!config_.wake_word_model.empty()) {
        wake_word_ = WakeWordEngine::Create();
        std::vector<std::string> keywords = ParseWakeWords(config_.wake_word);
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
    net_thread_ = std::thread(&App::NetLoop, this);
    event_thread_ = std::thread(&App::EventLoop, this);
    encoder_thread_ = std::thread(&App::RunEncoderLoop, this);
    playback_thread_ = std::thread(&App::PlaybackLoop, this);
    watchdog_thread_ = std::thread(&App::WatchdogLoop, this);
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
