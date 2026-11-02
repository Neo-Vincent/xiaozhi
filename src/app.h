#ifndef XIAOZHI_CLI_APP_H
#define XIAOZHI_CLI_APP_H

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "aec.h"
#include "aec_calib.h"
#include "config.h"
#include "vad.h"
#include "config_server.h"
#include "http_server.h"
#include "key_monitor.h"
#include "log_store.h"
#include "opus_codec.h"
#include "prompt.h"
#include "protocol.h"
#include "state_machine.h"
#include "system_info.h"
#include "timer.h"
#include "uplink_gate.h"
#include "wake_word.h"
#include "mcp/mcp_server.h"
#include "mcp/media_player.h"
#include "mcp/bluetooth.h"
#include "mcp/led.h"
#include "wifi.h"
#include "volume.h"

namespace xzcli {

// OK button on the R1's rk29-keypad (Generic.kl layout). Acts as a wake key:
// a press is treated like the wake word (see App::ReportKeyEvent).
constexpr int kOkKeyScanCode = 195;

// Volume buttons on the R1's rk29-keypad: scan codes follow the standard Linux
// key layout (KEY_VOLUMEDOWN=114 / KEY_VOLUMEUP=115); the framework key codes
// (KEYCODE_VOLUME_DOWN=25 / KEYCODE_VOLUME_UP=24) are matched as a fallback.
constexpr int kVolDownScanCode = 114;
constexpr int kVolUpScanCode = 115;
constexpr int kVolDownKeyCode = 25;
constexpr int kVolUpKeyCode = 24;

// Playback-volume step per physical volume-key press (0-100).
constexpr int kVolumeKeyStep = 5;

// Events posted by foreign threads (audio capture, media decode, keyboard) and
// handled serially on the event-loop thread, where ALL state transitions
// happen. This is the xiaozhi-esp32 event-bits model: callbacks only post
// events, never touch state directly.
struct AppEvent {
    enum Type {
        kWakeWord,       // wake word detected (audio capture thread)
        kOkKey,          // OK button pressed as a wake key (JNI/UI thread)
        kBargeIn,        // local VAD speech while kSpeaking, AEC on (capture thread)
        kToggleChat,     // space bar (keyboard thread)
        kStartListening, // wake/keyboard start
        kStopListening,  // keyboard stop
        kEndConversation,// server session.end MCP tool
        kMediaState,     // media player observer (decode thread on natural end)
        kTrackEnded,     // natural track end (decode thread)
        kPromptDone,     // a device-side wake prompt finished playing (prompt thread)
        kRestartWake,    // config saved: reload the wake-word engine (HTTP thread)
        kLinkUp,         // network thread: server connection established
        kLinkDown,       // network thread / protocol: connection dropped
        kServerJson,     // network thread: server JSON message(s) queued
    };

    Type type;
    ListeningMode mode = kListeningModeAutoStop;         // for kStartListening
    IMediaPlayer::PlayerState media_state = IMediaPlayer::PlayerState::kIdle;  // kMediaState
    std::string prompt_slot;                            // for kPromptDone
};

// Top-level application: wires protocol, audio, AEC, wake word together.
class App {
public:
    explicit App(const Config& config);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // Runs the CLI loop (blocking). Returns 0 on clean exit.
    int Run();

    // Stop the main loop (thread-safe); Run() will return shortly after.
    void RequestStop() { running_ = false; }
    bool running() const { return running_; }

    // Start/stop a listening session (thread-safe). After the wake word / space
    // the device enters a continuous realtime session (kListening <-> kSpeaking)
    // that only ends via the server's session.end MCP tool, the 120s no-activity
    // timeout, an explicit space key, or a disconnect. When called from the
    // event-loop thread the work runs inline (preserving ordering); from any
    // other thread the request is queued and handled in the loop.
    void StartListening(ListeningMode mode = kListeningModeRealtime);
    void StopListening();

    // End the current conversation session (called by the server's session.end
    // MCP tool). Decides whether the music interrupted by the wake resumes.
    void EndConversation();

    // Interrupt the assistant's current reply (self.session.stop_speaking):
    // abort the TTS and return to listening within the same session.
    void StopSpeaking();

    // Send a text message to the server (chat). Returns false if not connected.
    bool SendChatText(const std::string& text);

    // Record a physical key event reported from the app's foreground activity
    // (framework KeyEvent path). Thread-safe; feeds the /status key monitor.
    // The OK button (R1 rk29-keypad scan 195) doubles as a wake key: a press is
    // treated exactly like the wake word (HandleWakeWord dispatches by state:
    // 未连接 → "网络未连接" feedback, 已连接 idle/music → "在的" prompt then
    // listen, 播报 → abort and re-listen). Only ACTION_DOWN (1) triggers; repeat
    // (2)/up (0) are ignored so one press = one wake. Runs on the JNI/UI thread,
    // so the wake is posted to the event-loop thread (single state owner).
    //
    // The volume buttons drive the effective playback volume (0-100, same value
    // as the web slider / volume.* MCP tools): the Android system volume (APK)
    // or the software playback volume (CLI/host). Both ACTION_DOWN (1) and
    // ACTION_REPEAT (2) step it, so holding a key ramps the volume continuously.
    // SetVolume is already called from several threads (HTTP, MCP, AEC calib),
    // so calling it here from the UI thread is consistent.
    void ReportKeyEvent(int key_code, int scan_code, int action, int64_t time_ms) {
        key_monitor_.Report(key_code, scan_code, action, time_ms);
        if (action == 1 && scan_code == kOkKeyScanCode) {
            PostEvent({AppEvent::kOkKey});
        }
        if (action == 1 || action == 2) {
            const bool vol_up = scan_code == kVolUpScanCode || key_code == kVolUpKeyCode;
            const bool vol_down = scan_code == kVolDownScanCode || key_code == kVolDownKeyCode;
            if (vol_up || vol_down) {
                int vol = CurrentVolume();
                vol += vol_up ? kVolumeKeyStep : -kVolumeKeyStep;
                if (vol < 0) vol = 0;
                if (vol > 100) vol = 100;
                SetCurrentVolume(vol);
            }
        }
    }

    // The currently running App instance (owned by the JNI engine thread), used
    // by the JNI bridge to forward key events. Null when not running.
    static App* Current();
    static void SetCurrent(App* app);

    // Run an AEC echo-path calibration (plays a test burst, measures the mic
    // echo delay, updates aec_render_delay_ms and persists it). Blocks up to
    // ~12 s. Returns the measured delay in ms (>= 0), or -1 with *error set.
    int RunAecCalibration(std::string* error);
    bool AecCalibrating() const { return calib_ && calib_->calibrating(); }

    // Start an AEC calibration in the background and return immediately (used
    // by the web UI, which cannot block ~12 s on its HTTP thread). Progress and
    // the final result/error are read via the /api/status provider.
    void RequestAecCalibration(std::string* error);

    // Play a known signal through the normal playback path and inject the same
    // PCM into the AEC render queue, so the regular capture/AEC pipeline sees a
    // controlled far-end signal. Blocks for `seconds`. use_prompt=true loops the
    // device wake prompt (speech) instead of broadband noise; speech survives
    // the R1's asynchronous playback/capture resampling, whereas white noise
    // does not correlate after that chain. Used by POST /api/aec/test.
    void RunAecSelfTest(int seconds, bool use_prompt);

private:
    void InitAudio();
    void InitProtocol();
    void InitMcp();
    void StartWakeWord();
    void StopWakeWord();
    // Re-create the wake-word engine with the current config (event loop only,
    // e.g. after the web UI changed wake_word/wake_word_model).
    void RestartWakeWord();
    void AudioCaptureHandler(const int16_t* data, size_t samples);
    void AppendKwsPreroll(const int16_t* data, size_t samples);
    // Continuous-conversation uplink state. QueuePcmForUplink appends one
    // capture frame (or digital silence when data is null) to the encoder
    // queue, dropping the oldest whole frames if the network stalls.
    void QueuePcmForUplink(const int16_t* data, size_t samples, size_t frame_samples);
    // Capture thread only: keep the last uplink_preroll_ms of audio so the
    // first syllable is not lost when the VAD opens the gate.
    void AppendUplinkPreroll(const int16_t* data, size_t samples, size_t max_samples,
                             size_t frame_samples);
    // Event-loop thread: ask the capture thread to drop the pre-roll, close
    // the gate and reset the local VAD at the next frame.
    void ResetUplinkGate();
    // Event-loop thread: arm the follow-up window (0 disables it). Reads the
    // session's snapshotted follow-up settings.
    void BeginFollowupWindow(int window_ms, const char* reason);
    void FeedAecRender();
    // Queue or forward the playback PCM as the AEC echo reference. With
    // helper_aec it is sent to the 4-mic helper (its AEC runs before the
    // beamformer); otherwise it is appended to render_queue_ for the app's AEC3.
    void QueueRenderReference(const int16_t* data, size_t samples);
    // Arm the post-playback uplink guard (see tx_resume_at_ms_). Event-loop
    // thread only.
    void ArmTxResumeGuard();
    // Pop the downlink timestamp of the audio the speaker is currently playing,
    // for the server-side AEC alignment field of an uplink packet. 0 when
    // nothing is playing. Encoder thread only.
    uint32_t PopUplinkTimestamp();
    void OpenWavDump();
    void CloseWavDump();
    // Event loop. Runs on the poll/event thread: drives the protocol poll,
    // reconnect, session timeout / music heartbeat, and handles every state
    // transition + queued foreign-thread events (single owner of the state).
    void EventLoop();
    void HandleEvent(const AppEvent& ev);
    void HandleWakeWord();
    // Plan B wake acknowledgement: the session starts immediately and the cue
    // (short beep / deferred "在的") plays as an overlay. PlayWakeCue() is called
    // from HandleWakeWord; PlayDeferredVoicePrompt() from the event loop when the
    // deferred window expires without speech.
    void PlayWakeCue();
    void PlayDeferredVoicePrompt();
    void HandleToggleChat();
    void HandleStartListening(ListeningMode mode);
    void HandleStopListening();
    void HandleDisconnected();
    void HandleServerJson(const cJSON* root);
    void SetState(DeviceState s);
    // AP provisioning mode: auto-enter an open hotspot when the engine can't
    // reach the server and the system has no saved WiFi network (first boot /
    // no config). Runs on the event-loop thread. EnterProvisioning turns on
    // the hotspot; UpdateProvisioning is called each loop iteration while not
    // connected and drives enter/timeout/exit; ExitProvisioning turns it off
    // (on connect or timeout).
    void EnterProvisioning();
    void UpdateProvisioning();
    void ExitProvisioning();
    void RunEncoderLoop();
    // Decodes queued server Opus audio and drives audio_->Play on a dedicated
    // thread (see PendingAudio). Also feeds the AEC render reference.
    void PlaybackLoop();
    // Drops queued/playing TTS audio and bumps the generation so the playback
    // thread discards anything captured before the flush.
    void FlushAudioPlayback();
    // Owns the server link: runs Protocol::Connect (with backoff) and
    // Protocol::Poll, so a slow/blocked network never freezes the event loop.
    // Delivers parsed JSON and connect/disconnect transitions to the event loop
    // as events; audio goes straight to the playback queue.
    void NetLoop();
    // Monitors the event-loop and playback-thread heartbeats and nudges a
    // wedged audio output device (the R1 OpenSL stall) if either freezes.
    void WatchdogLoop();
    void KeyboardLoop();
    void OnMediaState(IMediaPlayer::PlayerState ps);
    // A server music.play arrived while the assistant was speaking and its
    // playback is held by the media player's start gate. Drop it if the reply
    // is interrupted or the session ends first, so it never starts outside a
    // music turn.
    void CancelDeferredMusic();
    // A device-side prompt finished playing (or was skipped). Starts the
    // deferred session start (idle/music wake); for the "alarm" slot it resumes
    // the music an alarm paused.
    void HandlePromptDone(const std::string& slot);
    // Fired on natural track end (decode thread): notify the server
    // (music.finished) so it can decide the next track / continue talking.
    void OnTrackEnded();
    // Periodic MCP heartbeat while a track plays: tells the server music is
    // playing so its no-voice session timeout does not drop the connection
    // (which would otherwise interrupt the track).
    void SendMusicPlayingHeartbeat();
    // End the session: resume the old music only when the session produced no
    // TTS (unless force_resume_music, the wake-over-music 5 s no-speech rule,
    // in which case the interrupted track always resumes).
    void EndSession(bool send_listen_stop, bool force_resume_music = false);
    void TouchServerActivity();

    // Effective playback volume (0-100): the Android system volume when the
    // system-volume controller is available (APK), else the AudioIO software
    // playback volume (CLI/host, where there is no AudioManager context).
    int CurrentVolume() const;
    void SetCurrentVolume(int vol);

    // Mute: remembers the pre-mute volume and restores it on unmute. Setting a
    // non-zero volume implicitly unmutes (volume keys / web slider).
    bool Muted() const { return muted_.load(); }
    void SetMuted(bool muted);

    // Aggregate JSON for the self.get_device_status / self.get_system_info tools.
    std::string DeviceStatusJson();
    std::string SystemInfoJson();

    // Event-loop: ring due timers (self.timer.*), notify the server and play a
    // device-side alarm prompt.
    void HandleTimerFired(const TimerInfo& t);
    // Persist the current timers into config and the config file (guarded).
    void PersistTimers();

    // True when running on the event-loop thread. Media / protocol callbacks
    // that fire on this thread are handled inline (preserving the synchronous
    // ordering the TTS/music mutual exclusion relies on); from any other thread
    // they are queued as AppEvents.
    bool IsEventThread() const {
        return std::this_thread::get_id() == event_thread_id_.load();
    }
    void PostEvent(const AppEvent& ev);

    DeviceState State() const { return state_machine_.GetState(); }

    // Default listen mode, aligned with xiaozhi-esp32's
    // Application::GetDefaultListeningMode(): realtime (full-duplex, mic keeps
    // streaming while the assistant speaks) is only valid when the capture is
    // echo-cancelled - either by the client WebRTC AEC3 (use_aec) or by a
    // backend front-end (e.g. the ReSpeaker VEP) - and full_duplex is on.
    // Without echo cancellation the device stops sending during kSpeaking, so it
    // must advertise auto.
    ListeningMode DefaultListeningMode() const {
        std::lock_guard<std::mutex> lock(config_mutex_);
        const bool echo_cancelled =
            config_.use_aec || (audio_ && audio_->echo_cancelled());
        return (config_.full_duplex && echo_cancelled) ? kListeningModeRealtime
                                                       : kListeningModeAutoStop;
    }

    // Copy of the config under config_mutex_. Used by threads other than the
    // HTTP writer (event loop, audio capture, encoder, MCP worker) so no reader
    // ever races the /config POST handler's writes.
    Config SnapshotConfig() const {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return config_;
    }

    // Map a device state onto the LED scene (mcp/led.h). The LED is a visual
    // mirror of the device state: not_connected, idle (dim), listening/speaking
    // (level-driven brightness), music, prompting (wake prompt).
    LedScene LedSceneOf(DeviceState s) const {
        switch (s) {
            case DeviceState::kIdle: return LedScene::kIdle;
            case DeviceState::kNotConnected: return LedScene::kNotConnected;
            case DeviceState::kListening: return LedScene::kListening;
            case DeviceState::kSpeaking: return LedScene::kSpeaking;
            case DeviceState::kMusic: return LedScene::kMusic;
            case DeviceState::kPrompting: return LedScene::kPrompting;
        }
        return LedScene::kIdle;
    }

    // The state the device should be in when nothing interactive is going on:
    // kMusic if a track is currently playing, kIdle otherwise. Used by the
    // reconnect/disconnect and listening-stop paths so music keeps running.
    DeviceState IdleOrMusic() const;

    // config_ is written by the HTTP thread (POST /config, WiFi credentials,
    // AEC calibration persistence) and read by the event loop, audio capture,
    // encoder and MCP threads. All cross-thread reads take config_mutex_ (via
    // SnapshotConfig() or a short locked read); the HTTP writer uses the same
    // mutex (ConfigServer::SetConfigMutex).
    mutable std::mutex config_mutex_;
    Config config_;
    std::unique_ptr<AudioIO> audio_;
    std::unique_ptr<Aec> aec_;
    std::unique_ptr<AecCalibrator> calib_;
    // Background AEC calibration worker + state (web UI async path). The worker
    // is joined in ~App before any member the calibration touches is destroyed.
    std::mutex aec_calib_mutex_;
    std::thread aec_calib_thread_;
    std::atomic<bool> aec_calib_pending_{false};
    std::atomic<int> aec_calib_result_{-1};
    std::string aec_calib_error_;
    VadDetector vad_;  // local VAD + mic level for the web status page
    std::unique_ptr<OpusCodec> encoder_;
    std::unique_ptr<OpusCodec> decoder_;
    std::unique_ptr<Protocol> protocol_;
    std::unique_ptr<WakeWordEngine> wake_word_;
    // Guards wake_word_ between the audio-capture thread (Feed) and the event
    // loop (live reload on config save).
    std::mutex wake_mutex_;
    // Wake word the currently running engine was created with (to detect a
    // change and reload it).
    std::string wake_engine_word_;
    std::string wake_engine_model_;
    std::unique_ptr<PromptPlayer> prompt_;
    std::unique_ptr<HttpServer> http_server_;
    std::unique_ptr<ConfigServer> config_server_;
    std::unique_ptr<McpServer> mcp_server_;
    std::unique_ptr<IMediaPlayer> media_player_;
    std::unique_ptr<IBluetooth> bluetooth_;
    std::unique_ptr<IWifi> wifi_;
    std::unique_ptr<ILedController> led_;
    // System-volume controller: Android APK -> AudioManager MUSIC stream (real
    // speaker volume); host/CLI -> stub (engine falls back to software volume).
    std::unique_ptr<IVolumeController> volume_;
    // Device-side timers/alarms (self.timer.*); created in the ctor from the
    // persisted config and polled by the event loop.
    std::unique_ptr<TimerScheduler> timer_;
    // System monitor for self.get_system_info / self.get_device_status (a
    // separate instance from the HTTP status page's so the CPU deltas are not
    // mixed between callers). Guarded: get_device_status runs on the async
    // worker while get_system_info can run on the event loop.
    SystemMonitor sys_monitor_;
    std::mutex sys_monitor_mutex_;
    // Playback mute state (event-loop / HTTP / MCP accessed -> atomic). The
    // pre-mute volume is remembered for unmute.
    std::atomic<bool> muted_{false};
    std::atomic<int> mute_saved_volume_{50};
    // Effective playback volume ceiling (config `max_volume`, 0-100). An atomic
    // mirror so SetCurrentVolume() can clamp from the HTTP/MCP/key threads
    // without taking config_mutex_; refreshed from config on startup and on
    // every web-UI save.
    std::atomic<int> max_volume_{70};
    // Volume used to scale the AEC render reference (0-100). Cached so the
    // capture thread never calls CurrentVolume() -> JNI/AudioManager: on the R1
    // that JNI + binder round trip is expensive and, when done once per 10 ms
    // AEC block, starves the capture thread (mic level freezes at 0, VAD/KWS
    // and the uplink stop). Written by CurrentVolume()/SetCurrentVolume() and
    // refreshed slowly on the event loop.
    mutable std::atomic<int> render_volume_{100};
    // Event-loop owned: whether music was paused for an alarm chime (resumed
    // when the prompt finishes).
    bool alarm_paused_music_ = false;
    // Rolling log fed by state transitions + protocol traffic, served by the
    // web UI at /log (see log_store.h). Compiled only when XZ_ENABLE_LOG_PAGE
    // is on (off by default).
#if XZ_ENABLE_LOG_PAGE
    std::unique_ptr<LogStore> log_store_;
#endif
    // Recent physical key events (reported from the foreground activity via the
    // framework KeyEvent path); rendered by the /status web page.
    KeyMonitor key_monitor_;

    // Validated device state machine. Only the event-loop thread transitions
    // it; foreign threads read it (atomic) for audio gating.
    DeviceStateMachine state_machine_;
    std::atomic<bool> running_{true};
    std::atomic<bool> wake_word_enabled_{false};

    // KWS pre-roll window (audio-capture thread only). Every mic frame in a
    // wake-word state is appended here (a cheap rolling copy, no inference).
    // When the VAD reports speech onset, the buffered frames that preceded the
    // onset are replayed into the KWS first - otherwise the VAD gate would cut
    // off the first ~100-200 ms of the wake word (the VAD's own detection
    // latency) and waking would be unreliable - then live frames are fed until
    // the utterance ends (kws_feed_live_ becomes false again on silence).
    // Bounded to config_.kws_preroll_frames frames.
    std::vector<int16_t> kws_preroll_;
    bool kws_feed_live_ = false;

    // Events from foreign threads, handled by EventLoop(). Event-loop owned.
    std::mutex event_mutex_;
    std::condition_variable event_cv_;
    std::deque<AppEvent> event_queue_;
    // Thread id of the loop thread; set as EventLoop()'s first action so inline
    // dispatch is correct from the first callback on. Atomic because foreign
    // threads (e.g. the media decode thread) read it concurrently.
    std::atomic<std::thread::id> event_thread_id_;

    // True while a continuous conversation session is open (wake/space until
    // session.end / 120s timeout / disconnect). Music playback (kMusic) is part
    // of the session, so entering kMusic does not clear it. Event-loop owned.
    bool session_active_ = false;
    // True once any tts:start arrived in the current session. Used at session
    // end to decide whether interrupted music resumes (only if no TTS).
    bool session_had_tts_ = false;
    // True between a kLinkUp and the next kLinkDown; used only to suppress the
    // "disconnected" log on failed reconnect attempts (the protocol closes the
    // socket at the start of every Connect). Event-loop owned.
    bool link_was_up_ = false;
    // Local session-idle timeout in ms (0 = disabled), snapshotted from config
    // when a session starts. Event-loop owned.
    int64_t session_idle_timeout_ms_ = 0;

    // Music that was playing when the session started and we paused it: only
    // resumed at session end when the session produced no TTS (or after the 5 s
    // no-speech rule). Atomic because the audio-capture thread reads it (to run
    // the local VAD during the wake-over-music listening session); written on
    // the event-loop thread.
    std::atomic<bool> music_suspended_{false};
    // Music that was playing when tts:start arrived and we paused it for the
    // assistant's speech; resumed on tts:stop (it is the session's own music,
    // e.g. the server speaks over a track that was playing).
    bool music_paused_by_tts_ = false;

    // Wake prompt sequencing (event-loop owned):
    //  - wake_prompt_pending_: the wake fired in kIdle/kMusic and the prompt
    //    ("在的") is playing in kPrompting; HandleStartListening runs when it
    //    finishes (kPromptDone). A wake in kNotConnected plays the "网络未连接"
    //    feedback prompt WITHOUT setting this flag (no session follows), so its
    //    kPromptDone callback is a no-op.
    bool wake_prompt_pending_ = false;

    // Plan B cue overlay (listen immediately; the cue plays on top):
    //  - prompt_guard_until_ms_: keep the uplink closed until this steady-clock
    //    time. Set while the beep/voice cue plays and for wake_prompt_guard_ms
    //    after it ends, so the cue echo never reaches ASR.
    //  - prompt_guard_mute_preroll_: true for the speech cue (drop the pre-roll
    //    so "在的" is not uploaded); false for the beep (keep the pre-roll so a
    //    command spoken during the beep is still flushed when the gate opens).
    //  - wake_prompt_due_ms_/wake_speech_heard_: deferred_voice mode; the capture
    //    thread cancels the due time when it hears speech, the event loop plays
    //    the voice cue if the window expires in silence.
    std::atomic<int64_t> prompt_guard_until_ms_{0};
    std::atomic<bool> prompt_guard_mute_preroll_{false};
    std::atomic<int64_t> wake_prompt_due_ms_{0};
    std::atomic<bool> wake_speech_heard_{false};

    // Steady-clock ms of the last local VAD "speaking" detection (written on
    // the audio-capture thread). The event loop uses it to end a wake-over-
    // music session and resume the track after kMusicInterruptSilenceMs of no
    // speech.
    std::atomic<int64_t> last_speech_ms_{0};
    // True while the local VAD (or the already-open uplink gate) says the user
    // is speaking in kListening. Lets the event loop avoid closing a follow-up
    // window in the few hundred ms between speech onset and the gate opening.
    std::atomic<bool> local_speech_active_{false};

    // Continuous-conversation uplink gate. uplink_gate_/uplink_preroll_ and
    // the speech score are touched only on the audio-capture thread. The event
    // loop publishes a reset through uplink_gate_reset_ and reads the mirror
    // uplink_gate_open_ for status and timeout decisions.
    UplinkGate uplink_gate_;
    std::vector<int16_t> uplink_preroll_;
    std::atomic<bool> uplink_gate_open_{false};
    std::atomic<bool> uplink_gate_reset_{false};
    // Event-loop owned follow-up deadline (monotonic ms, 0 = none). Atomic so
    // the HTTP status provider can render the remaining seconds.
    std::atomic<int64_t> followup_deadline_ms_{0};
    // Snapshotted when a session starts (event-loop owned).
    bool followup_enabled_ = true;
    int first_turn_window_ms_ = 10000;
    int followup_window_ms_ = 8000;

    // VAD-trigger wake (no KWS): detect the transition into speech on the
    // audio-capture thread and post a wake event, debounced so one utterance
    // wakes once. Only the capture thread touches these.
    bool vad_was_speaking_ = false;
    int64_t last_vad_wake_ms_ = 0;
    // Local barge-in (AEC on) while kSpeaking: the capture thread times the VAD
    // speech onset and posts kBargeIn once it is sustained. Capture-thread only.
    int64_t barge_speech_start_ms_ = 0;
    int64_t last_barge_in_ms_ = 0;
    // Total wake events since start (KWS detection or VAD trigger), exposed on
    // /api/status together with the time of the last one.
    std::atomic<int> vad_wake_count_{0};
    std::atomic<int64_t> last_wake_ms_{0};
    // True once the wake-word engine is initialized and armed (status page).
    std::atomic<bool> kws_ready_{false};

    // Steady-clock ms of the last incoming server message (audio or JSON). The
    // event loop ends a session after 120 s without server data (ESP32 aligned).
    std::atomic<int64_t> last_server_activity_ms_{0};
    // Speaking (TTS) progress watchdog. The server may keep the link busy with
    // audio that has no audible content at all (observed: a TTS backend produced
    // ~5 minutes of silent frames for two short sentences, so the R1 showed
    // "播报中" with no sound for minutes; another failure trickled 60 ms frames
    // every few seconds). "Audio packets keep arriving" must therefore not count
    // as reply progress on its own:
    //   speaking_start_ms_ - tts:start time of the current reply (hard cap);
    //   last_loud_tts_ms_  - wall clock of the last decoded TTS frame whose RMS
    //                        was above kTtsSilenceRms (playback thread).
    // The event loop ends the session when no audible TTS has been produced for
    // kSpeakingSilenceMs or the reply exceeds kSpeakingMaxMs.
    std::atomic<int64_t> speaking_start_ms_{0};
    std::atomic<int64_t> last_loud_tts_ms_{0};
    // Steady-clock ms of the last playback keep-alive nudge (see audio_io.h).
    int64_t last_keepalive_ms_ = 0;
    // Steady-clock ms of the last music.playing heartbeat sent to the server.
    int64_t last_music_beat_ms_ = 0;

    // Debug mic PCM dump (16k mono WAV). Written from the audio capture thread
    // only; header is patched with the real data size on close. The raw dump
    // holds the pre-AEC capture for comparison against the processed signal.
    FILE* dump_wav_ = nullptr;
    size_t dump_wav_samples_ = 0;
    FILE* dump_raw_wav_ = nullptr;
    size_t dump_raw_wav_samples_ = 0;

    // AP provisioning mode state. ap_provision_active_ is true while the open
    // hotspot is up; ap_provision_started_ms_ records when it was turned on
    // (for the ap_provision_timeout back-off). ap_provision_auto_blocked_ is
    // set when the auto window times out without a connect (so it doesn't
    // re-open immediately); cleared on any successful connect. Mutated from
    // both the event-loop thread (auto trigger) and the HTTP thread (manual AP
    // on/off via the config page), so guarded.
    std::mutex provision_mutex_;
    bool ap_provision_active_ = false;
    int64_t ap_provision_started_ms_ = 0;
    bool ap_provision_auto_blocked_ = false;
    // Steady-clock ms of the last server connect attempt while in
    // kNotConnected; used to wait ~20 s before auto-entering provisioning so a
    // normal reconnect to a saved network isn't pre-empted.
    int64_t ap_provision_consider_ms_ = 0;

    // AEC render reference (far-end/TTS PCM). The OpenSL playback pipeline
    // buffers audio (play_pending_ + OpenSL queue + HAL latency), so the echo
    // of a render frame reaches the mic well after it is decoded. The render
    // frames are queued here and fed to the AEC from the capture thread after
    // `aec_render_delay_ms` of delay, aligning the reference with the echo.
    // This also serializes ProcessRender/ProcessCapture on one thread (WebRTC
    // APM is not thread-safe; the previous cross-thread calls caused chopping).
    std::mutex render_mutex_;
    std::deque<int16_t> render_queue_;
    std::vector<int16_t> aec_render_buf_;
    // Deferred AEC reset. WebRTC APM is not thread-safe and the render/capture
    // calls live on the capture thread, so event-loop paths (tts:stop, wake
    // interrupt) only raise this flag; the capture callback performs the reset
    // before its next ProcessCapture.
    std::atomic<bool> aec_reset_pending_{false};
    // True when the 4-mic helper runs the AEC before its beamformer and the app
    // forwards playback PCM to it instead of using render_queue_/AEC3.
    bool helper_aec_ = false;

    // Audio thread -> encoder queue. std::deque so the encoder thread pops the
    // front in O(1) instead of memmoving the whole backlog on every sample
    // (the old std::vector erase(begin()) was O(n) per sample and could stall
    // the capture thread under a large backlog).
    std::mutex pcm_mutex_;
    std::deque<int16_t> pcm_queue_;
    std::thread encoder_thread_;

    // Server-side AEC uplink timestamps. The server cancels the echo of its own
    // TTS by aligning it with the downlink audio the device is currently
    // playing, which the uplink carries in the v2 frame's `timestamp` field
    // (upstream xiaozhi-esp32 audio_service.cc does the same with its
    // timestamp_queue_). The playback thread pushes the server timestamp of
    // each TTS frame it hands to the speaker; the encoder thread pops one per
    // uplinked frame. Bounded (drop oldest) and cleared whenever playback is
    // flushed. Empty/0 while nothing plays.
    std::mutex uplink_ts_mutex_;
    std::deque<uint32_t> uplink_ts_queue_;

    // Post-playback uplink guard (steady-clock ms). Armed by the event loop
    // (tts:stop / wake interrupt) as `now + tx_resume_guard_ms`: the capture
    // callback keeps delivering samples recorded while the speaker was still
    // sounding, so the kListening uplink is suppressed until then to keep the
    // TTS tail out of the server ASR. Read on the capture thread.
    std::atomic<int64_t> tx_resume_at_ms_{0};

    std::thread event_thread_;
    std::thread keyboard_thread_;

    // Network thread + its lifecycle signaling. The thread owns
    // Protocol::Connect/Poll; stopping it just clears running_ and notifies
    // net_cv_ so a backoff sleep aborts immediately.
    std::thread net_thread_;
    std::mutex net_mutex_;
    std::condition_variable net_cv_;
    // Server JSON messages serialized by the network thread and parsed on the
    // event loop (HandleServerJson mutates state, so it must stay single-owner).
    std::mutex server_json_mutex_;
    std::deque<std::string> server_json_queue_;

    // Heartbeats updated by the event loop and playback thread; the watchdog
    // thread logs a stall and nudges the output device (OpenSL stall recovery).
    std::atomic<int64_t> event_heartbeat_ms_{0};
    std::atomic<int64_t> playback_heartbeat_ms_{0};
    std::thread watchdog_thread_;

    // Playback side (server audio -> decoder -> audio out). The event loop only
    // enqueues the raw Opus packet (OnIncomingAudio); decoding and audio_->Play
    // run on playback_thread_ so a stalled output device (Play() can block a few
    // seconds) never freezes the state machine / timeouts / reconnect.
    struct PendingAudio {
        uint64_t generation;
        std::unique_ptr<AudioStreamPacket> packet;
    };
    std::thread playback_thread_;
    std::mutex playback_mutex_;
    std::condition_variable playback_cv_;
    std::deque<PendingAudio> playback_queue_;
    // Bumped on every flush/interrupt. Audio enqueued before the flush carries
    // the old generation and is dropped by the playback thread, so it can never
    // play after the speaker was already cut.
    std::atomic<uint64_t> playback_generation_{0};
    // Decoder + PCM scratch owned exclusively by playback_thread_.
    std::unique_ptr<OpusCodec> decode_codec_;
    std::vector<int16_t> decode_pcm_;

    // Chat history for the /chat web page. role = "user" / "assistant".
    struct ChatEntry {
        std::string role;
        std::string text;
        std::string emotion;  // emotion emoji attached to a user message
    };
    std::mutex chat_mutex_;
    std::vector<ChatEntry> chat_history_;
    // Ring cursor: the last chat_history_.size() - chat_done_ entries are the
    // assistant's streaming replies not yet fully received.
    size_t chat_done_ = 0;

    bool audio_started_ = false;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_APP_H
