# AGENTS.md — xiaozhi-cli / R1

Canonical project rules for the Phicomm R1 port. Read this before changing or deploying
anything. The workspace-root `AGENTS.md` is only a short pointer to this file.

> Paths below are relative to the workspace root `/home/neo/git/xiaozhi` unless stated
> otherwise. For ESP32 firmware work, also read `xiaozhi-esp32/AGENTS.md`.

## Project layout

- `xiaozhi-cli/` — C++ port of xiaozhi for the **Phicomm R1** (Android 5.1.1, ARMv7, root/Magisk).
  Host CLI + Android APK. This is the main working project.
- `xiaozhi-esp32/` — upstream ESP-IDF firmware; separate rules and build system.
- `xiaozhi-cli/respeaker/` — Seeed ReSpeaker Core v2 port (RK3229, Debian 9, armv7).
- `xiaozhi-cli/r1-deploy/` — R1 system patches (4-mic HAL log spam) and probes.
- `platform-tools/` — the `adb` used on this machine.

`xiaozhi-cli/` is its own git repository. The workspace root is not a git repo.
There may be uncommitted user changes: always inspect `git status` / `git diff` before editing and
preserve unrelated work.

## Authoritative documentation

Read the relevant doc before acting; do not rely on memory or assumptions:

- `xiaozhi-cli/README.md` — build, deploy, APK install, audio, AEC, VAD/KWS, MCP, config.
- `xiaozhi-cli/config.json.example` — complete config surface.
- `xiaozhi-cli/r1-deploy/README.md` — R1 system/4-mic HAL patch.
- `xiaozhi-cli/respeaker/README.md` — ReSpeaker build/deploy.
- `xiaozhi-cli/docs/*.md` — 状态机、线程安全、AEC/麦复用。
- `xiaozhi-cli/docs/r1-tts-hang-and-memory.md` — 「播报中但没声音」看门狗、HAL standby、
  整机死机排查与 APK 体积/内存优化（必读，改动播报超时或打包脚本前先看）。
- `readme.md` — top-level project summary.

## Hard rules

- **Deployment must follow the documented R1 procedure.** In particular, do not use plain
  `adb install` on the R1; use `su -c 'pm install -r ...'` (see below).
- **Do not assume the R1 IP.** It is assigned by DHCP and has changed between sessions
  (docs default `192.168.9.237`; observed `192.168.9.238`). Always run `adb devices -l` first.
- Preserve unrelated worktree changes. Keep patches focused.
- All device state transitions happen on the **event-loop thread**. Capture/network/media
  callbacks must post events; never mutate the state machine from another thread.
- The audio-capture thread must not block or make JNI/AudioManager calls. It runs every 10–60 ms.
  Keep neural-VAD/KWS/encoder work bounded; do not add unbounded queues or large allocations.
- Cross-thread config reads use `config_mutex_` / `SnapshotConfig()`. Do not race the web
  thread's `POST /config`.
- Do not manually edit generated output: `android/out/`, `android/app/src/main/assets/`,
  `build*/`, `android/build-cmake/`, or generated CMake deps. Build scripts regenerate them.
- Do not compile on the R1. Cross-compile on the host and deploy the binary/APK.
- Run host tests before deploying a change. A successful build is not hardware validation;
  report which hardware tests were or were not run.

## Tool paths (this machine)

| Tool | Path |
|---|---|
| adb | `/home/neo/git/xiaozhi/platform-tools/adb` |
| Android NDK r27c | `/home/neo/android-ndk-r27c` |
| build-tools (aapt2/d8/apksigner/zipalign) | `/home/neo/android-14` |
| android.jar (API 22) | `/home/neo/android-5.1.1/android.jar` |
| JDK | on `PATH` (`java`/`javac`); build script invokes them |

`adb` is **not** on `PATH`; always pass `ADB=...` or use the absolute path.

## Build commands

### Host tests (fast, run before deploying)

```sh
cd xiaozhi-cli
cmake -S tests -B build-tests
cmake --build build-tests -j"$(nproc)"
(cd build-tests && ctest --output-on-failure)
```

### Host CLI

```sh
cd xiaozhi-cli
cmake --build build -j"$(nproc)"
```

### ARMv7 CLI binary

```sh
cd xiaozhi-cli
ANDROID_NDK=/home/neo/android-ndk-r27c \
  ./scripts/build_android.sh -a /home/neo/android-ndk-r27c
# output: build-android/xiaozhi_cli
```

### Signed APK

```sh
cd xiaozhi-cli
ANDROID_NDK=/home/neo/android-ndk-r27c \
ANDROID_BUILD_TOOLS=/home/neo/android-14 \
ANDROID_PLATFORM_JAR=/home/neo/android-5.1.1/android.jar \
  ./scripts/build_apk.sh \
    -a /home/neo/android-ndk-r27c \
    -b /home/neo/android-14 \
    -j /home/neo/android-5.1.1/android.jar
# output: android/out/xiaozhi.apk (signed with android/debug.keystore)
```

To avoid a network FetchContent download, reuse the existing checkouts:

```sh
MNN_SRC="$PWD/build-android/_deps/mnn-src" \
KNF_SRC="$PWD/build-android/_deps/kaldi_native_fbank-src" \
KISSFFT_SRC="$PWD/build-android/_deps/kissfft-src" \
  ./scripts/build_apk.sh ...
```

`CAPTURE_BACKEND=uni4mic` selects the 4-mic helper in the bundled default config;
default is `opensl`. The APK packages models, prompts, the uni4mic helper and a default
`config.json` from `scripts/build_apk.sh`. If you change default config values, update
`config.json.example` **and** the heredoc in `scripts/build_apk.sh`.

`build_apk.sh` strips `libxiaozhi.so` before packaging (86MB unstripped → ~8MB; APK
~9MB instead of ~32MB). Keep it that way: Android extracts native libs to `/data/app`
on install, and writing 86MB is what made `pm install` hang the whole box on the
490MB R1. The unstripped copy stays at `android/build-cmake/libxiaozhi.so` for
`addr2line`/debuggerd symbolization.

`XZ_ENABLE_LOG_PAGE=ON` enables the web log page; default is `OFF`.

## R1 APK deployment (canonical)

R1 is rooted (Magisk). Check the device first:

```sh
ADB=/home/neo/git/xiaozhi/platform-tools/adb
$ADB devices -l
# pick the actual device, e.g. 192.168.9.238:5555
DEV=192.168.9.238:5555
$ADB -s "$DEV" shell "su -c id"     # expect uid=0(root)
```

Install/upgrade **without losing data**:

```sh
cd xiaozhi-cli
$ADB -s "$DEV" shell "mkdir -p /data/local/tmp/xz"
$ADB -s "$DEV" push android/out/xiaozhi.apk /data/local/tmp/xz/xiaozhi.apk
$ADB -s "$DEV" shell "su -c 'am force-stop com.xiaozhi.cli'"
$ADB -s "$DEV" shell "su -c 'pm install -r /data/local/tmp/xz/xiaozhi.apk'"
$ADB -s "$DEV" shell "am start -n com.xiaozhi.cli/.MainActivity"
```

Notes:

- **Never use `adb install -r` directly.** The R1 firmware intercepts shell `pm` with
  `create_subproc not support`; plain `adb install` commonly hangs forever at
  “waiting for device”. Use `su -c 'pm install -r ...'` as above.
- `adb push` is slow on this device (~0.2 MB/s; a 31 MB APK took ~150 s). Use a generous
  timeout (≥5 min) and do not interpret slowness as a hang.
- `pm list packages` may return `error: closed` on this firmware. Use
  `dumpsys package com.xiaozhi.cli` or `ps | grep xiaozhi` instead.
- Upgrade keeps app data (`config.json`, models). If a memory-related install failure occurs,
  back up `config.json` first, then uninstall/reinstall (this clears app data).

### Verify after install

```sh
$ADB -s "$DEV" shell "dumpsys package com.xiaozhi.cli | grep -E 'versionName|lastUpdateTime'"
$ADB -s "$DEV" shell "ps | grep xiaozhi"
$ADB -s "$DEV" forward tcp:8080 tcp:8080
curl -sS --max-time 8 http://127.0.0.1:8080/api/status
curl -sS --max-time 8 http://127.0.0.1:8080/config
$ADB -s "$DEV" logcat -d -s xzcli | tail -80
```

`/api/status` must show `"connection":"已连接"`, a session id, `kws_ready:true`, and the
expected capture path. For the new continuous-conversation code it also shows
`uplink_gate_open` and `followup_remaining_ms`.

### CLI deployment (not APK)

```sh
cd xiaozhi-cli
ADB=/home/neo/git/xiaozhi/platform-tools/adb \
ANDROID_NDK=/home/neo/android-ndk-r27c \
R1_IP=192.168.9.238:5555 \
  ./scripts/deploy_r1.sh run
```

This pushes to `/data/local/tmp/xz` and runs `xiaozhi_cli` with models/prompts. It is a
separate path from the APK; do not mix them when debugging.

### ReSpeaker deployment

Target is `192.168.9.101`; use `bash xiaozhi-cli/respeaker/deploy.sh` and read
`respeaker/README.md` first. Do not apply R1 APK procedures there.

### R1 system patches

`r1-deploy/patch_uni4mic.sh` disables the 4-mic HAL debug log spam. It writes to
`/system/lib/libuni4michal.so` and needs root. Read `r1-deploy/README.md` before running;
`restore-uni4mic.sh` is the rollback.

## Runtime configuration

- Test server convention: `ws://192.168.9.100:8001/xiaozhi/v1`.
- APK config path: `/data/data/com.xiaozhi.cli/files/config.json`.
- `AssetExtractor` copies bundled `assets/config.json` **only if the file is absent**.
  Upgrades therefore preserve user config. New code defaults apply when a key is missing;
  an existing explicit value (e.g. `session_idle_timeout_s: 0`) is not overwritten.
- Web UI: `http://<device-ip>:8080/`, status at `/status`, JSON at `/api/status`,
  config JSON at `/config`.
- Models are not in `config.json` for the APK: they are packaged under `<files>/models/`
  (`kws-zipformer-wenetspeech-3.3M-MNN`, `silero_vad.mnn`). CLI passes `-m` / `--vad-model`.
- APK starts automatically via `XzService`; `MainActivity` starts the service and shows the
  WebView. `BOOT_COMPLETED` and `MY_PACKAGE_REPLACED` are registered.

### Important config keys

| Key | Default / current behavior |
|---|---|
| `server_url` | `ws://192.168.9.100:8001/xiaozhi/v1/` in the APK template |
| `protocol_version` | `1` in the APK template |
| `playback_rate` | `44100` on R1 (music stays 44.1 kHz) |
| `max_volume` | `70`; hard ceiling for every volume entry point (loud music masks the wake word and clips the mic) |
| `mic_gain` | `6` in template; the `uni4mic` output is already hot (higher gain clips before AEC), while `opensl` needs `+12..+18` |
| `use_aec` | `false` by default; AEC3 can over-suppress near-end speech |
| `barge_in` | `false` by default; only enable with working echo cancellation |
| `full_duplex` | `true`; effective only when capture is echo-cancelled |
| `capture_backend` | `opensl` or `uni4mic` (R1 4-mic root helper) |
| `continuous_mode` | `followup` (recommended) or `always` (legacy) |
| `first_turn_window_ms` | `10000` |
| `followup_window_ms` | `8000` |
| `uplink_vad_gate` | `true` |
| `uplink_open_ms` | `300` |
| `uplink_preroll_ms` | `500` |
| `uplink_max_turn_ms` | `15000` |
| `session_idle_timeout_s` | `8` in code/template; existing device config may be `0` |

## Continuous conversation / VAD gate (current design)

Do not reintroduce “wake once, stream the room forever”. Current default:

- Wake/OK → **first-turn window** (`first_turn_window_ms`, default 10 s).
- `tts:stop` → **follow-up window** (`followup_window_ms`, default 8 s).
- Inside the window, a local VAD-confirmed utterance starts the next turn without a wake word.
- If nobody speaks, the device sends `listen:stop` and returns to idle.
- While listening, the uplink gate is closed until the local VAD confirms a sustained onset
  (`uplink_open_ms`, default 300 ms). Closed frames are sent as **digital silence** so the
  server VAD timeline stays continuous without hearing the room.
- On open, `uplink_preroll_ms` (default 500 ms) of pre-onset audio is sent so the first
  syllable is not clipped.
- The gate stays open for the whole turn (the server does endpointing) until `tts:start`,
  session end, or `uplink_max_turn_ms` safety timeout.
- `tts:stop` resets VAD/gate and reuses `tx_resume_guard_ms` to hide the speaker tail.
- Implementation: `src/uplink_gate.h`, `src/vad.*` (`detected()` vs `speaking()`),
  `src/app.cc` (`AudioCaptureHandler`, `HandleStartListening`, `tts:start/stop`,
  `EventLoop`, `EndSession`).

If the server turns out not to tolerate silence frames, the fallback is
`uplink_vad_gate=false` (keep follow-up timing, stream real audio) or
`continuous_mode=always` (legacy). Document the result.

## Audio / hardware facts

- R1 audio is **OpenSL ES through the normal Android audio HAL**; no ALSA, no SELinux
  permissive, no manual codec setup.
- Playback: 44.1 kHz for native music; HAL hardware clock is 48 kHz. Avoid running two
  OpenSL players at different rates simultaneously.
- Capture: 16 kHz mono. The R1 4-mic array arrives via `uni4mic` helper (root, local TCP)
  or falls back to OpenSL/system HAL.
- `mic_gain` default is 6. `uni4mic` beamformer output is already near full scale, so higher
  positive gain clips before AEC (measured +12 dB: ~2–7% clipped samples on loud music) and
  breaks the echo path. The `opensl` path has a quiet raw mic (~-28 dBFS) and needs
  `+12..+18`. Verify on `/api/status`: idle speech `mic_level` roughly 70–80%, and it must
  not sit at 90+ during loud playback.
- AEC: WebRTC AEC3 (`use_aec`) is optional. `barge_in` must stay off unless AEC is clean;
  otherwise the assistant's own TTS interrupts every reply.
- The `uni4mic` helper has its own front-end; its built-in AEC is off. App-side AEC is
  independent.
- `aec_render_delay_ms` is device-tuned (observed ~595–670 ms). Use the web AEC calibration
  if changing it.

## Validation checklist

Before reporting a change as done:

1. Host tests pass.
2. Relevant host/ARM build passes.
3. For APK changes: install with the documented `su -c 'pm install -r'`, start the activity,
   and check `/api/status` + `logcat -s xzcli`.
4. For continuous-conversation changes, hardware-check:
   - wake → command → reply → follow-up without wake word;
   - silence after reply closes the session;
   - TV/background chatter does not produce ASR/MCP actions;
   - assistant TTS tail does not self-trigger;
   - music wake/resume rules still work.
5. State exactly what was tested and what still needs a real device.

## Known pitfalls

- `adb` not on PATH; use the absolute path or `ADB=`.
- R1 DHCP address changes; confirm with `adb devices -l`.
- Plain `adb install` hangs; use root `pm install -r`.
- `pm list packages` can fail with `error: closed`; use `dumpsys package`.
- `adb push` is very slow; allow minutes. A stripped build pushes in ~30 s.
- R1 has ~490 MB RAM and little free memory; avoid parallel heavy work on-device.
- **`pm install` can hang the whole box** (adb shell dies, then it drops off the network)
  when free memory is low. Always `am force-stop com.xiaozhi.cli`, `sync`, and
  `echo 3 > /proc/sys/vm/drop_caches` before installing; never ship an unstripped
  `libxiaozhi.so` (86MB of install writes).
- `/api/status` `mem_used_mb` excludes reclaimable cache (3.10 has no `MemAvailable`);
  `app_rss_mb` is the app's own RSS. Do not read "free memory" from `ps`.
- A TTS/TTS-like stall is handled by the speaking watchdog in `App::EventLoop`
  (20 s no data / 30 s no audible audio / 180 s cap). Do not "fix" a stuck reply by
  touching `OnIncomingAudio`'s `TouchServerActivity()` — that re-breaks the watchdog.
- `/system` is read-only until remounted; HAL patching is risky and documented separately.
- The 4-mic HAL debug build floods logcat unless `r1-deploy/patch_uni4mic.sh` is applied.
- Config saved by the web UI persists across APK upgrades; code defaults do not override it.
- Do not put model paths in APK config; the APK uses packaged paths under `<files>/models/`.
- Do not call `CurrentVolume()`/JNI from the capture thread; use the cached
  `render_volume_` (see `FeedAecRender`).
