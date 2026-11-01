#ifndef XIAOZHI_CLI_CONFIG_H
#define XIAOZHI_CLI_CONFIG_H

#include <string>
#include <vector>

namespace xzcli {

// A persisted timer/alarm. Absolute fire time (epoch ms, wall clock) so it
// survives a reboot; `daily` repeats at the same time of day.
struct PersistedTimer {
    bool daily = false;
    long long fire_at_ms = 0;  // epoch milliseconds
    std::string label;
};

struct Config {
    std::string server_url = "wss://api.xiaozhi.me/";
    std::string token;
    std::string device_id;       // MAC-style unique device id
    std::string client_id;       // persistent client UUID
    std::string wake_word_model; // KWS model dir (CLI -m only; APK uses its
                                 // packaged copy, not configurable)
    std::string wake_word;       // one or more, comma-separated, e.g.
                                 // "天猫精灵,小爱同学"; the default comes from
                                 // the config file, not from code
    std::string vad_model;       // silero_vad.mnn (CLI --vad-model only;
                                 // APK uses its packaged path, not configurable)
    std::string prompt_dir;      // directory with device-side prompt WAVs
                                 // (16k mono; "wake.wav" = "在的",
                                 // "wake_beep.wav" = short wake cue,
                                 // "network.wav" = "网络未连接",
                                 // "alarm.wav" = timer chime). Empty = all local
                                 // prompts disabled.
    // How a wake from idle/music acknowledges:
    //   "beep"           start listening immediately + short wake_beep.wav
    //   "deferred_voice" start listening; play wake.wav only if the user stays
    //                    silent for wake_prompt_defer_ms
    //   "voice"          legacy: play wake.wav first, then start the session
    //   "off"            start listening immediately, no sound
    std::string wake_prompt_mode = "beep";
    int wake_prompt_guard_ms = 250;  // keep the uplink closed this long after the
                                     // cue ends (hides the cue echo)
    int wake_prompt_defer_ms = 600;  // deferred_voice: silence before the cue
    int protocol_version = 1;    // 1, 2, or 3
    int sample_rate = 16000;
    int playback_rate = 0;       // playback sample rate; 0 = use sample_rate.
                                 // R1 (OpenSL ES) uses 44100 for native MP3.
    int max_volume = 70;        // Hard ceiling for the effective playback volume
                                 // (0-100). Every entry point (web slider, MCP
                                 // volume tools, physical keys, AEC calibration)
                                 // is clamped to this, and the ceiling is
                                 // re-applied at startup so a previously loud
                                 // system volume cannot survive a restart. The
                                 // R1 gets hard to wake over loud music and the
                                 // speaker can clip the mic, so 70 by default.
    int frame_duration_ms = 60;
    bool use_aec = false;      // off by default: local AEC3 can over-suppress the
                               // near-end speech on some devices; enable explicitly.
                               // REQUIRED for efficient music-wake: with AEC on, the
                               // music echo is cancelled from the mic (music PCM is
                               // fed as the AEC render reference) and the wake-word
                               // KWS stays VAD-gated (low CPU). With AEC off the KWS
                               // is fed continuously during music so the wake word
                               // still works, at higher CPU cost.
    bool use_ns = false;       // WebRTC noise suppression ONLY (no AEC3): cleans a
                               // low-SNR far-field mic before upload. Same APM as
                               // use_aec but echo canceller disabled, so no render
                               // reference is fed. Helps quiet/short consonants
                               // survive the server ASR.
    bool helper_aec = false;   // R1 4-mic only: run AEC inside the root helper,
                               // BEFORE the Unisound beamformer, using the app's
                               // playback PCM as the software echo reference
                               // (helper env UNI4MIC_SW_AEC=1). The app must not
                               // run its own AEC3 in that case (do not combine
                               // with use_aec/use_ns).
    bool vad_trigger = false;  // No wake word: treat the local VAD speech onset as
                               // the wake trigger (hands-free). Used by the
                               // ReSpeaker port, which has no KWS model. Onset is
                               // debounced and only fires in idle/music/not-connected
                               // states, so TTS playback does not retrigger it.
    bool kws_always_feed = false;  // Feed the wake-word KWS continuously in the
                               // wake states instead of VAD-gating it. Needed when
                               // the local VAD is unreliable (e.g. the ReSpeaker
                               // port, where energy-VAD jitter would fragment the
                               // keyword audio). Higher idle CPU.
    bool full_duplex = true;   // When the capture is echo-cancelled (use_aec, or a
                               // backend front-end such as the ReSpeaker VEP),
                               // keep streaming the mic while the assistant speaks
                               // (realtime mode) and let the server hear a barge-in.
                               // false forces half-duplex even with AEC available.
    bool barge_in = false;     // Local VAD barge-in: abort the assistant's reply on
                               // a sustained local VAD speech onset while speaking
                               // (interrupt by just talking, no wake word). Off by
                               // default: on the R1 the speaker echo is not fully
                               // cancelled, so the VAD fires on the assistant's own
                               // voice and every reply is interrupted
                               // ("[wake] local VAD barge-in while speaking"). With
                               // this off, only the wake word (KWS) interrupts the
                               // assistant. Requires an echo-cancelled capture
                               // (effective full_duplex) to be meaningful.
    int session_idle_timeout_s = 8;  // While a session is open and both the user
                               // and the server have been silent this long, end
                               // the conversation locally (like the server's
                               // session.end) instead of waiting for the 120 s
                               // protocol timeout. 0 = disabled. The follow-up
                               // window below normally ends the session first;
                               // this is the fallback for exceptional cases.
    // Continuous-conversation policy. "followup" (default) keeps the session
    // open only inside a bounded window after a wake or the assistant's reply;
    // if nobody speaks, the device ends the session locally and goes back to
    // wake-word-only monitoring. "always" is the old behavior (the mic streams
    // to the server until the server ends the session or the 120 s timeout).
    std::string continuous_mode = "followup";
    int first_turn_window_ms = 10000;  // after wake/key: how long the user has
                               // to start the first utterance
    int followup_window_ms = 8000;     // after tts:stop: how long the user has
                               // to start a follow-up utterance without waking
                               // the device again
    bool uplink_vad_gate = true;  // while listening, only upload after a local
                               // VAD-confirmed speech onset (sustained for
                               // uplink_open_ms); upload digital silence while
                               // waiting. Prevents background speech/noise from
                               // reaching the server ASR. Requires a local VAD
                               // (otherwise the energy fallback is used).
    int uplink_open_ms = 300;  // sustained local speech needed to open the
                               // uplink; filters coughs, clicks and short noise
    int uplink_preroll_ms = 500;  // audio kept before the onset and sent when
                               // the gate opens, so the first syllable is not
                               // clipped by the VAD's detection latency
    int uplink_max_turn_ms = 15000;  // safety: close a gate that stayed open
                               // this long without a server reply (prevents an
                               // endless upload if the server never answers)
    bool use_audio = true;     // set false for headless protocol testing
    int mic_gain_db = 6;       // extra fixed digital gain (dB) for a quiet mic,
                               // applied on the RAW capture BEFORE AEC/VAD/encode
                               // (0 = none). Default 6: a compromise for the
                               // uni4mic path, whose beamformer output is already
                               // hot (loud music peaks near 0 dBFS). +12..+18 dB
                               // clips 2-7% of samples *before* AEC and breaks the
                               // echo path; 6 keeps far-field speech usable while
                               // limiting the clipping. The OpenSL path has a much
                               // quieter raw mic (~-28 dBFS) and usually needs
                               // +12..+18. Verify on /status that idle speech reads
                               // mic_level ~70-80% and does not sit at 90+ during
                               // loud playback.
    int aec_render_delay_ms = 670;  // echo-path delay: how far ahead of the mic
                               // capture the AEC render reference is fed. The
                               // OpenSL playback pipeline buffers audio (pending
                               // + OpenSL queue + HAL), so the reference must be
                               // delayed by roughly that latency to align with
                               // the echo in the capture. Tuned for the R1.
    int tx_resume_guard_ms = 400;  // After the speaker is cut (tts:stop / wake
                               // interrupt) the capture callback keeps receiving
                               // samples that were recorded while the speaker was
                               // still sounding (OpenSL playback buffers + HAL +
                               // AudioFlinger input latency). Uplinking resumes
                               // only after this many ms so the server does not
                               // receive that TTS/music tail as user speech.
                               // Skipped when a device-side AEC is active (the
                               // tail is cancelled anyway). 0 = disable. Raise
                               // if the tail still leaks; lower if the first
                               // word after a reply is lost. Latency differs per
                               // capture backend (the uni4mic helper has a
                               // shorter path than AudioFlinger).
    std::string dump_wav_path; // debug: write the (echo-cancelled) mic PCM to a
                               // 16k mono 16-bit WAV for sampling-quality checks
    std::string dump_raw_wav_path; // debug: write the RAW (pre-AEC) mic PCM to a
                                   // 16k mono 16-bit WAV (compare vs post-AEC)
    std::string input_device;  // capture device name (ignored by OpenSL ES)
    std::string output_device; // playback device name (ignored by OpenSL ES)
    // Capture backend on Android: "opensl" (default; system audio HAL) or
    // "uni4mic" (R1 only: open card1 (RK_MA4) directly and run the on-device
    // Unisound 4-mic front-end -> beamformed 16k mono; bypasses AudioFlinger).
    // Playback / AEC render stay on OpenSL in both modes.
    std::string capture_backend = "opensl";

    // VAD gate tuning (idle wake-word KWS gating, see README "唤醒词 KWS CPU
    // 优化"). These replace the old hardcoded constants in src/vad.cc.
    //
    // vad_pre_gate_db: RMS (dBFS) below which a frame is treated as pure
    //   silence and the neural (Silero) VAD is skipped entirely. Far below
    //   normal speech and the old -42 dBFS speech gate, so it only gates
    //   digital/near-silence and keeps idle CPU low; the Silero VAD then does
    //   the real speech-vs-noise decision on anything with energy. Raise to
    //   save more CPU (risk: miss very quiet/far speech -> gate starving the
    //   wake KWS); lower to be more sensitive.
    // vad_threshold: Silero VAD speech-detection threshold (0..1). Lower =
    //   more sensitive (fires on quieter/farther speech, opens the wake-KWS
    //   gate earlier). Keep at ~0.15-0.35 for the 4-mic far-field signal;
    //   too low may treat steady noise as speech and waste CPU in idle.
    double vad_pre_gate_db = -50.0;
    float vad_threshold = 0.25f;

    // Wake-KWS pre-roll window length (frames of frame_duration_ms). While the
    // wake-word KWS is VAD-gated, every mic frame is kept in this rolling
    // window; at speech onset the buffered frames are replayed into the KWS so
    // the VAD's own ~100-200 ms onset latency does not cut off the start of the
    // wake word. 10 * 60 ms = 600 ms. Bigger = more tolerance to a slow VAD
    // onset; no CPU cost (a copy only). Too big wastes memory (~120 KB/frame).
    int kws_preroll_frames = 10;
    int http_port = 0;         // 0 = HTTP config server disabled
    std::string config_path;   // JSON config file for HTTP server persistence
    bool use_keyboard = true;  // false when embedded (Android app, no console)
    int log_level = 2;         // 0=error 1=warn 2=info 3=debug (default info;
                               // debug emits per-frame logs, keep off on the R1)

    // AP provisioning mode (open hotspot). When the engine can't reach the
    // server and the system has no saved WiFi network, it turns the radio into
    // an open access point (ap_ssid) so the phone can open the local HTTP
    // config page, enter the target SSID/password and switch to STA mode.
    bool ap_provision = true;  // enable the open-hotspot provisioning mode
    int ap_provision_timeout = 600;  // s: keep the hotspot up before backing off
    std::string ap_ssid = "XiaozhiR1";  // open hotspot SSID (no password)
    // Target network entered from the config page (persisted so the engine can
    // re-apply it / show it on the page; the system store holds the real copy).
    std::string wifi_ssid;
    std::string wifi_password;

    // Persisted timers/alarms (self.timer.* MCP tools). Absolute fire times so
    // they survive a reboot; daily entries repeat.
    std::vector<PersistedTimer> timers;
};

// Loads config from a JSON config file into cfg. Returns true if a file was
// found and parsed.
bool LoadConfigFile(const std::string& path, Config& cfg);
// Saves cfg to a JSON config file. Returns true on success.
bool SaveConfigFile(const std::string& path, const Config& cfg);

// Loads config from CLI args (priority) and a JSON config file (fallback).
bool LoadConfig(int argc, char** argv, Config& cfg);
void PrintUsage(const char* prog);

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_H
