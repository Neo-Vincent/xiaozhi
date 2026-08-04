# xiaozhi-cli

把 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) 移植到 **斐讯 R1**（Android 5.1, ARMv7）的
C++ 命令行客户端。使用自研的最小 RFC6455 WebSocket 客户端、Opus 编解码、WebRTC AEC3 回声抑制和
sherpa-onnx 唤醒词引擎，可在 Linux 上开发调试，也可交叉编译为 ARMv7 Android 二进制。

> **测试服务器约定**：后续测试（CLI、R1、Web UI）默认使用内部小智服务器
> `ws://192.168.9.100:8001/xiaozhi/v1`，除非另有说明。

## 功能

- **协议**: 与 xiaozhi 服务器完成 `hello` 握手，二进制音频帧支持 v1/v2/v3，JSON 消息
  (`tts`/`stt`/`llm`/`mcp`/`system`/`alert`) 完整处理。
- **音频**: 16 kHz 单声道 16-bit PCM 采集/播放。Linux 开发机用 ALSA 后端；**R1 Android APK 用
  OpenSL ES 后端**（正常 App 音频通路，走系统 HAL，无需 root/`/dev/snd` 权限）。CLI 调试二进制
  仍可用 ALSA 直连（需 root 环境）。
- **AEC**: WebRTC AEC3 本地回声抑制（`webrtc-audio-processing` v1.3），配合 v2 协议时间戳可选
  服务端 AEC。
- **唤醒词**: sherpa-onnx 关键词识别，默认唤醒词「你好小智」，支持自定义中文唤醒词（自动转换为
  模型拼音 token）或直接提供拼音格式。**空闲态由 VAD 门控**：静音时完全跳过神经推理，仅有
  声音能量时才把音频喂给 VAD/KWS（详见「唤醒词 KWS CPU 优化」与「VAD（对齐 ESP32）」）。
- **交互**: 唤醒词或空格键开始对话，再按空格停止，`q` 退出。

## 目录结构

```
src/                 CLI 源码
  websocket.*        RFC6455 WebSocket 客户端（OpenSSL/明文）
  protocol.*         xiaozhi 协议（hello / 音频帧 / JSON）
  opus_codec.*       Opus 编解码封装
  aec.*              WebRTC AEC3 封装
  audio_io.*         音频后端抽象
  audio_io_alsa.*    ALSA 后端（Linux 开发机 / CLI 调试二进制）
  audio_io_opensl.*  OpenSL ES 后端（Android APK 使用，正常 App 音频通路）
  vad.*              VAD（能量预门控 + Silero 神经 VAD；电平表 + 唤醒词门控）
  wake_word.*        唤醒词接口
  wake_word_sherpa.* sherpa-onnx 唤醒词实现
  app.*              CLI 主循环与状态机
  config.*           配置解析
tools/
  audio_test.cc      独立音频链路测试工具（ALSA，见下）
  mic_test.cc        麦克风采集测试工具（ALSA，实时电平/超时/WAV，见下）
  test_capture.cc    直接驱动 AlsaAudioIO 采集路径的验证工具（打印每秒电平）
  i2creg.c           i2c 寄存器读取小工具（调试 ES7243/AK7755 用，需 root）
third_party/         依赖（见 fetch 脚本）
cmake/               Android ARMv7 NDK 工具链
scripts/             构建/下载脚本
models/              唤醒词模型（scripts/fetch_models.sh 下载）
tests/               单元测试
```

## 在 Linux 上构建（开发调试）

```sh
# 1. 安装系统依赖
sudo apt install build-essential cmake meson ninja-build libssl-dev libasound2-dev

# 2. 拉取依赖（libopus 静态库 + sherpa-onnx x86_64 库）
./scripts/fetch_linux_deps.sh

# 3. 编译 WebRTC AEC3 (webrtc-audio-processing v1.3)
./scripts/build_webrtc_apm.sh host

# 4. 下载唤醒词模型
./scripts/fetch_models.sh

# 5. 构建
export PKG_CONFIG_PATH="$PWD/third_party/webrtc-apm-prefix/lib/x86_64-linux-gnu/pkgconfig"
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

运行（无音频设备时用 `--no-audio` 做协议联调）：

```sh
./build/xiaozhi_cli --config config.json.example
# 或
./build/xiaozhi_cli -u wss://你的服务器 -t <token> -d 00:11:22:33:44:55 \
    -i <client-uuid> -m models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01
```

## HTTP 配置服务

内置一个最小 HTTP 服务，用于在设备上配置 xiaozhi 服务器（适合无屏的 R1）：

```sh
./build/xiaozhi_cli --http-port 8080 --config-file /data/local/tmp/xz/config.json
```

- `GET  /`           配置页面（HTML 表单：服务器 URL、令牌、设备 ID、唤醒词、协议版本…）
- `GET  /config`     当前配置（JSON）
- `POST /config`     保存表单（校验 URL 必须以 `ws://`/`wss://` 开头，自动写入配置文件）
- `GET  /status`     设备状态页（静态 HTML 骨架，JS 每 1 秒轮询 `/api/status` 动态刷新：
                      服务器连接、会话 ID、**VAD 检测（有人/无人说话）**、**Mic 电平**、音乐、音量、CPU、内存、运行时间）
- `GET  /api/status` 设备状态 JSON（`connection`/`session_id`/`vad_speaking`/`mic_level`/`cpu_percent`/`mem_used_mb`/`mem_total_mb`/`uptime_seconds` 等原始值，供程序调用；百分比、时长等由前端自行计算）
- `GET  /chat`       对话框聊天页（气泡 UI + 输入框，每 2 秒轮询）
- `POST /api/chat`   发送文本到服务器（`{"type":"listen","state":"detect","text":"..."}` 格式）
- `GET  /api/chat`   对话历史 JSON（user/assistant 消息）

保存后的配置写入 `--config-file` 指定的 JSON 文件，下次启动时自动加载；连接服务器失败时
CLI 会保持运行，方便通过网页修改配置后重启。

R1 上示例：

```sh
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. \
  ./xiaozhi_cli --http-port 8080 --config-file /data/local/tmp/xz/config.json --no-audio"
# 电脑浏览器打开 http://192.168.9.237:8080/
```

### 文本对话

`/chat` 页提供一个文字聊天界面：输入文字 → R1 以
`{"type":"listen","state":"detect","text":"..."}` 发给服务器 → 服务器走意图分析 + LLM 流程，
回复 TTS 语音（R1 播放），同时对话历史回填到页面显示。

> 协议细节：**助手回复文本来自 `tts` 消息的 `state="sentence_start"` 的 `text` 字段**，
> 每句一条。`llm` 消息只携带情绪（`emotion:"happy"`，其 `text` 字段是情绪 emoji，如 `🙂`），
> **不要**把它当回复文本入库——否则聊天页会一直显示表情包。

> 需要服务器支持该文本入口（把 `state=detect` 的 `text` 当用户语音处理）。若命中服务器
> `wakeup_words` 且 `enable_greeting:true`，则服务器只回问候语。

## 单元测试

```sh
cmake -B build-tests -S tests && cmake --build build-tests && ctest --test-dir build-tests
```

覆盖：Opus 编解码往返、协议 v2/v3 二进制帧结构、WebSocket 握手（见 `scripts/` 下的集成测试）。

## 交叉编译 ARMv7 Android（斐讯 R1）

1. 安装 Android NDK（r23+，本工程用 r27c 验证），导出 `ANDROID_NDK`。
2. `adb connect 192.168.9.237:5555` 连接 R1。
3. 运行 `./scripts/build_android.sh -a <ndk路径>`。

### 本机开发工具位置（2026-08-04 实测记录）

`adb` 不在系统 PATH 中，脚本默认使用裸命令 `adb`，部署时需用 `ADB=` 显式指定；其余工具通过
环境变量传给脚本：

| 工具 | 路径 |
|------|------|
| adb（platform-tools 37.0.1） | `/tmp/opencode/platform-tools/adb` |
| Android NDK r27c | `/home/neo/android-ndk-r27c` |
| build-tools（aapt2/d8/apksigner/zipalign） | `/home/neo/android-14` |
| android.jar（API 22） | `/home/neo/android-5.1.1/android.jar` |
| JDK（OpenJDK 11，coursier 安装） | `/home/neo/.cache/coursier/arc/.../jdk-11.0.25+9` |

完整构建 + 部署命令：

```sh
# 构建 CLI 的 ARMv7 二进制
ANDROID_NDK=/home/neo/android-ndk-r27c \
  ./scripts/build_android.sh -a /home/neo/android-ndk-r27c

# 部署到 R1（R1 地址默认 192.168.9.237:5555，可用 R1_IP 覆盖）
ADB=/tmp/opencode/platform-tools/adb \
ANDROID_NDK=/home/neo/android-ndk-r27c \
  ./scripts/deploy_r1.sh run

# 构建 APK
ANDROID_NDK=/home/neo/android-ndk-r27c \
ANDROID_BUILD_TOOLS=/home/neo/android-14 \
ANDROID_PLATFORM_JAR=/home/neo/android-5.1.1/android.jar \
  ./scripts/build_apk.sh -a /home/neo/android-ndk-r27c \
    -b /home/neo/android-14 -j /home/neo/android-5.1.1/android.jar
```

该脚本会自动：
- 用 NDK 交叉编译 libopus、OpenSSL 3.x（静态）和 webrtc-audio-processing v1.3（AEC3）；
- 拉取 R1 的 `/system/lib/libasound.so` 用于 ALSA 后端；
- 下载 sherpa-onnx 预编译库（onnxruntime 用 v1.9.15 —— 该版本带旧式 DT_HASH，能在 Android 5.1 老 linker 上加载；C API 用 v1.12.21）。

部署到 R1：

```sh
ANDROID_NDK=/path/to/ndk ./scripts/deploy_r1.sh run
```

产物 `build-android/xiaozhi_cli` 为 `armeabi-v7a` ELF。运行：

```sh
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. sh r1-setup-audio.sh; \
  XIAOZHI_ALSA_CAPTURE=plughw:1,0 XIAOZHI_ALSA_PLAYBACK=plughw:2,0 LD_LIBRARY_PATH=. \
  ./xiaozhi_cli -m models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01 -u ws://192.168.9.100:8001/xiaozhi/v1 -d <MAC> -i <uuid> --playback-rate 48000"
```

R1 音频设备映射：
- 麦克风阵列：`plughw:1,0`（RK_MA4，4 麦，48 kHz，CLI 自动重采样到 16 kHz）
- 扬声器：`plughw:2,0`（AK7755 → TPA3118D2 功放）

**AK7755 扬声器播放的正确配置（真机验证）**：DAC 必须**直连 SDIN1**（`DAC MUX=SDIN1`，
不走内部 DSP），并**开启 CLKO 主时钟**（`CLKO pin=CLKO Out Enable`、`CLKO Output Clock=256fs`
自动跟随采样率），`LineOut Amp1/2=On`。三个坑：
1. 默认 `CLKO pin=CLKO=L` → codec 无主时钟 → 播放完全静音。
2. `DAC MUX=DSP` 是原厂小爱用的路径，需要 DSP 固件，容易静音；直连 SDIN1 更稳。
3. **必须立体声（2 声道）播放**，单声道只出「嘟」一声瞬态。
4. 播放结束后驱动会重置混音器，应用需在每次会话开始重新配置（`AlsaAudioIO` 已自动处理）。

`scripts/r1-setup-audio.sh` 已包含上述配置。`xiaozhi_cli` 的 ALSA 后端会在初始化时自动
应用该配置，并把播放采样率固定为 48 kHz（`Config.playback_rate=48000`，AK7755 在 16 kHz
下失真），由软件重采样器把 16 kHz TTS/音乐转成 48 kHz 立体声输出。

## 独立音频链路测试工具 `xz_audio_test`

用于把 R1 扬声器链路（混音器→DAC→功放→喇叭）从 xiaozhi 协议/TTS/音乐栈中隔离出来，
只依赖 ALSA。与 `xiaozhi_cli` 一同交叉编译：

```sh
# 推到 R1
adb push build-android/xz_audio_test /data/local/tmp/xz/
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_audio_test list"   # 枚举声卡
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_audio_test tone -d plughw:2,0 -r 48000 -f 440 -s 5"
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_audio_test rec out.raw -i plughw:1,0 -r 48000 -s 5"
```

常用模式：
- `list` / `probe`：枚举声卡、打印设备支持的采样率/声道
- `tone`：正弦波（`-f` 频率、`-s` 秒、`-v` 音量、`--sweep` 扫频、`-c 2` 立体声）
- `wav <file>`：播放 WAV（PCM 16-bit）
- `raw <file> -r <hz>`：播放裸 PCM
- `rec <out.raw> -i <capture-dev>`：录音，用于配合播放做“回声路径”验证

> 提示：AK7755 是**立体声**设备（`tinyplay` 提示 `device only supports >= 2 channels`），
> 但 `plughw` 插件会自动做单/双声道转换，`tone -c 1` 也能正常写入。

## 麦克风采集测试工具 `xz_mic_test`

专门用于验证 R1 的 4 麦阵列（RK_MA4 / card 1，ES7243 ADC）能否真正录到声音，与协议 /
唤醒词 / AEC 栈完全隔离。与 `xz_audio_test` 相比它聚焦采集侧，并用 `poll()` 超时保证
死设备不会卡死：

```sh
# 推到 R1
adb push build-android/xz_mic_test /data/local/tmp/xz/
# 枚举声卡 / 查看采集能力（hw: 显示硬件真实范围，plughw: 显示插件通用范围）
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_mic_test list"
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_mic_test probe -i hw:1,0"
# 录音 + 实时电平表（默认每 0.5s 打印 VU 条），输出 WAV
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. ./xz_mic_test rec /data/local/tmp/xz/mic.wav -i hw:1,0 -r 48000 -c 2 -b 32 -s 10"
```

选项：`-i` 采集设备、`-r` 采样率、`-c` 声道、`-b 16|32` 位深（R1 麦阵原厂用 **32-bit**，
见 `/system/usr/uni_4mic_config/pcm_hw_config.txt`）、`-s` 秒数、`-t` 轮询超时（默认 3s，
超时 3 次判定设备 stall，退出码 2）、`-v` 逐块打印。

> **R1 麦克风修复（2026-08-04）**：card 1（RK_MA4，ES7243 4 麦阵列）必须按 **S32_LE 立体声
> 48 kHz** 原生读取——数据是左对齐的，顶部 16 位才是有效音频。之前用 plughw 的 S16/单声道转换
> 会拿到静音（插件读取被填充的低位）。`AlsaAudioIO` 现在以 32-bit 立体声打开采集，在代码里
> `>>16` 降混为单声道 16-bit 再重采样到 app 采样率，CLI 和 Android APK 都生效。注意该设备
> 的 `poll()` 不通知数据（必须阻塞读），麦克风测试工具需用 `-B`。

## 真机验证结果（斐讯 R1 / Android 5.1.1 / rk322x）

在真实 R1 上已验证：

| 项目 | 结果 |
|------|------|
| ARMv7 二进制运行 | ✅ `armeabi-v7a` ELF，Android 5.1 linker 正常加载 |
| TLS/WebSocket | ✅ 与 `wss://api.xiaozhi.me` 完成 TLS 握手 + RFC6455 握手 |
| xiaozhi 协议 | ✅ hello 握手、`listen:start/stop`、二进制 Opus 帧上传 |
| 音频采集 | ✅ 4 麦阵列 48kHz 采集 → 重采样 16k → Opus 编码 → 网络上传 |
| 唤醒词 | ✅ sherpa-onnx 模型在 R1 上加载并运行 |
| AEC3 回声抑制 | ✅ 扬声器 440Hz 回波实测 **ERLE = 28.6 dB**（回波 RMS 63.0 → 2.4，低于底噪） |
| 音频播放 | ✅ AK7755 扬声器输出，麦克风可拾取（回声路径确认） |

> 说明：官方服务器 `wss://api.xiaozhi.me` 会对未激活设备返回 404，属正常；使用自己的
> xiaozhi 服务器或完成设备激活后即可正常对话。

## 唤醒词 KWS CPU 优化（VAD 门控）

**背景**：sherpa-onnx 的 zipformer KWS 是神经模型，原实现空闲态 100% 时间对全部音频做推理
（`AudioCaptureHandler` 每帧无条件 `wake_word_->Feed`），R1（rk322x，A7）空闲 CPU 高达
**58-60%**。原先的 `VadDetector` 只是给网页电平表用，完全不参与音频门控。

**优化内容**（`src/app.cc` 的 `AudioCaptureHandler`）：

1. **VAD 门控**：空闲态仅在 `vad_.speaking()` 为真（由能量预门控 + Silero 神经 VAD 联合判定，
   见「VAD（对齐 ESP32）」）时才喂 sherpa KWS；静音帧直接跳过（不 `AcceptWaveform`、
   不 `DecodeKeywordStream`），省掉全部神经推理。
2. **静音重置**：连续静音超过 `kKwsResetAfterSilentFrames = 15` 帧（60ms/帧 ≈ 0.9s）调用
   `wake_word_->Reset()`（`SherpaOnnxResetKeywordStream`），清掉陈旧解码状态（防误触发），也
   防止跳过喂帧后特征积压、恢复说话时突发计算。
3. **聆听态不跑 KWS**：已唤醒进入对话后不再喂 KWS（删除原 listening+AEC 分支里
   `wake_word_->Feed(AEC输出)` 的调用，那是多余的重复检测）。

**真机效果**（同一安静房间，`mic_level=0`，`vad_speaking=false`）：

| 版本 | 空闲 CPU |
|------|---------|
| 旧行为（无条件喂 KWS） | 58-60% |
| VAD 门控 + 聆听态停 KWS | 8-10% |

省约 **85%**。验证方法：`adb shell top -n 1` 看 `xiaozhi_cli` / `com.xiaozhi.cli` 进程，或访问
`http://<R1>:8080/api/status` 看 `vad_speaking`/`mic_level`/`cpu_percent`。

**调参**：
- `src/vad.cc` 的 `kPreGateDb`（-50 dBFS）：能量预门控阈值。低于它视为纯静音，跳过神经推理。
  提高则省更多 CPU（但可能漏掉很轻的说话声），降低则更灵敏。
- `src/vad.cc` 的 `kNeuralHangoverFrames`（8，约 0.5s）：说话结束后 `speaking` 保持的帧数（迟滞）。
- `src/vad.cc` 的 `kNeuralResetNoSpeechFrames`（50，约 3s）：有能量但 Silero 一直不判为语音时
  重置神经 VAD 的帧数（防止连续噪声/音乐让内部缓冲无界增长）。
- `src/app.cc:29` 的 `kKwsResetAfterSilentFrames = 15`：静音多久重置 KWS（60ms/帧）。

## VAD（对齐 ESP32）

**背景**：`xiaozhi-esp32` 的 VAD 不是能量检测，而是乐鑫 **ESP-SR AFE** 里的 **VADN 神经网络模型**
（`afe_config->vad_init=1`、`VAD_MODE_0`、`vad_min_noise_ms=100`，每个 AFE 输出块返回
`VAD_SPEECH`/`VAD_SILENCE`，见 `xiaozhi-esp32/main/audio/engines/afe_audio_engine.cc`）。
VADN 打包在 esp-sr SDK 的私有格式里，难以原样移植到 Android/ARMv7。

**R1 方案**：用 sherpa-onnx 的 **Silero VAD**（`silero_vad.onnx`，Whisper 等公认的神经 VAD，
效果不输甚至优于 ESP-SR VADN），且 sherpa-onnx 本来就是 CLI 依赖（宿主 + armeabi-v7a 都已编译）。

实现是「**能量预门控 + Silero 神经 VAD**」两级（`src/vad.cc`）：

1. **能量预门控**：每帧算 RMS，低于 `kPreGateDb`（-50 dBFS）视为纯静音，直接跳过神经推理
   （保空闲 CPU）；有能量才把音频喂给 Silero。
2. **Silero VAD**：对能量之上的音频逐帧做神经推断，`SherpaOnnxVoiceActivityDetectorDetected()`
   给出真实的「是否在说话」——能区分**人声 vs 噪声**（这在纯能量 VAD 下做不到，比如房间里的
   持续背景噪声会被一直当成语音）。
3. **迟滞与复位**：短停顿期间 `speaking` 保持（`kNeuralHangoverFrames`）；持续静音后关闭并
   Reset 神经 VAD；持续有能量但 Silero 不判语音（连续噪声/音乐）时周期性 Reset，防止 sherpa
   内部环形缓冲无限增长。

**配置**：CLI 用参数 `--vad-model <file>` 指定模型（如 `models/silero_vad.onnx`）；Android APK 固定使用
包内路径（`<files>/models/silero_vad.onnx`），不开放给 web 界面修改（用户无需关心模型路径）。
模型由 `scripts/fetch_models.sh` 下载（v4.0 版本，兼容 R1 的 onnxruntime 1.9.15）。未指定模型时回退到
纯能量 VAD（网页电平表照常工作）。启动日志出现 `[vad] neural VAD (Silero) ready` 即生效。

**验证**：`http://<R1>:8080/api/status` 的 `vad_speaking`/`mic_level`：静音时
`vad_speaking=false`；播放音乐/TV 噪声时（纯能量 VAD 会误判为语音）Silero 仍应为 `false`；
人说话时快速变 `true`。

## MCP 模块（音乐播放等工具）

MCP 框架独立成模块，与 xiaozhi 核心解耦（依赖注入）：

```
src/mcp/
  mcp_server.{h,cc}       JSON-RPC 2.0 框架（tools/list、tools/call、结果/错误）
  media_player.{h,cc}     IMediaPlayer 接口（注入给 MCP 工具）
  media_player_impl.{h,cc} libmad MP3 流式解码 + 软件音量 + 环形缓冲
  http_stream.{h,cc}      HTTP GET 流（支持 302 重定向、分段读取）
  tools/
    music_tool.{h,cc}     music.* 工具集
    volume_tool.{h,cc}    volume.* 工具集（音响音量）
```

### 音乐工具

| 工具 | 说明 |
|------|------|
| `music.play(url)` | 播放 mp3 URL（HTTP 拉流，libmad 解码） |
| `music.pause` / `music.resume` | 暂停 / 继续 |
| `music.stop` | 停止并清空缓冲 |
| `music.get_status` | 返回 state/url |

特性：
- **独立播放通道**：音乐解码在独立线程 + 环形缓冲，TTS 开始时自动暂停音乐、结束后恢复
- **音量统一控制**：播放器不做内部音量缩放，音量统一由 `volume.*` 工具（AudioIO 软件音量）控制，
  作用于 TTS/音乐等所有播放通路
- **依赖注入**：MCP 工具通过 `IMediaPlayer` 接口访问播放器，MCP 模块不触碰核心实现

依赖：libmad（`scripts/build_libmad.sh host|android`）。

已在 R1 真机验证：MCP tools/list + music.play 回复正常，R1 成功从局域网服务器拉流下载 mp3。

### 音量工具

| 工具 | 说明 |
|------|------|
| `volume.set(volume)` | 设置音响播放音量（0-100） |
| `volume.get` | 查询音响当前音量（0-100） |

通过注入的 `AudioIO` 接口控制**音响输出音量**（与 web 界面音量滑块同一份软件音量，作用于
TTS/音乐/所有播放通路；`--no-audio` 无音频设备时返回当前设定值不落盘）。依赖注入与
`IMediaPlayer` 一致，MCP 模块不触碰核心实现。

### 蓝牙工具（bt.*）

让 AI 助手通过 MCP 控制 R1 的蓝牙：配对、扫描、可发现模式。典型场景是**手机连接 R1 播放
音乐**（R1 作为蓝牙音箱，A2DP sink 接收手机音频），也支持 R1 主动与外部蓝牙设备配对
（A2DP source）。

架构（沿用依赖注入，与 `IMediaPlayer`/`AudioIO` 一致）：

```
src/mcp/
  bluetooth.{h,cc}         IBluetooth 接口 + 工厂（Android → JNI，CLI → stub）
  bluetooth_stub.cc        CLI/Linux stub：无蓝牙环境返回"无蓝牙"
  bluetooth_jni.cc         Android APK：JNI 桥接，调用 Java BluetoothBridge
  tools/bluetooth_tool.*   注册 bt.* 工具
android/app/src/main/java/com/xiaozhi/cli/BluetoothBridge.java
                           封装 BluetoothAdapter/BluetoothDevice（@hide 方法用反射）
```

| 工具 | 说明 |
|------|------|
| `bt.status` | 蓝牙适配器状态、已配对/已连接设备（JSON） |
| `bt.enable` / `bt.disable` | 开启 / 关闭蓝牙 |
| `bt.discoverable(seconds)` | 进入可发现状态（供手机配对；0=不限时） |
| `bt.scan(timeout_ms)` | 扫描附近蓝牙设备 |
| `bt.pair(mac)` | 与指定 MAC 配对 |
| `bt.unpair(mac)` | 解除配对 |
| `bt.disconnect(mac)` | 断开连接 |

要点：

- **必须由 App 调用 `BluetoothAdapter.enable()` 才能开蓝牙**。R1 的 shell（`settings put
  global bluetooth_on`、`am start` 蓝牙 intent）都无法启用，因为蓝牙进程需要 App 通过
  `BLUETOOTH_ADMIN` 权限触发。`BluetoothBridge` 在 `XzService.onCreate` 中 `init()`（注册
  配对自动确认 receiver + 解析 JNI 桥）。
- **Manifest** 增加 `BLUETOOTH`、`BLUETOOTH_ADMIN`、`MODIFY_AUDIO_SETTINGS`（Android 5.1
  普通权限，安装即授予）。
- **配对自动确认**：收到 `ACTION_PAIRING_REQUEST`（PASSKEY_CONFIRMATION/Numeric Comparison）
  时自动 `setPairingConfirmation(true)`，R1 无屏幕也能完成配对。
- **扫描干扰可发现**：`startDiscovery()` 期间设备不可被发现（AOSP 行为）。需要配对时应先
  `bt.discoverable` 停止扫描，不要同时 `bt.scan`。

真机验证（斐讯 R1，Realtek RTL8723BS，`bluetooth_rtk.default.so`）：

1. R1 的 shell 无法启用蓝牙，但 App 调用 `enable()` 后 bluedroid 正常启动（`TURNING_ON`→`ON`）。
2. 发现/扫描正常（能扫到附近的 midea 等设备）。
3. **手机成功配对 R1** 并通过 A2DP sink 播放音乐，R1 扬声器出声；重启后配对记录保留、手机
   自动重连（`A2dpSinkStateMachine: Connected` + `AudioTrack` 44100Hz 播放）。
4. JNI 桥端到端可用：引擎启动日志打印
   `[bt] controller ready: {"available":true,"enabled":true,"name":"小智R1",...}`。

## Android APK 应用

把引擎封装成一个简单的 Android App，方便在 R1 上安装部署（无需 adb 命令行）。

### 构建 APK

需要：Android NDK、build-tools（aapt2/d8/apksigner）、API 22 的 `android.jar`、JDK。

```sh
./scripts/build_apk.sh -a <ndk> -b <build-tools> -j <android.jar>
# 产物：android/out/xiaozhi.apk（已签名）
```

### App 功能

- **自动启动**：引擎由前台 `XzService` 承载，打开 App 即自动启动（无需点按钮）；
  注册 `BOOT_COMPLETED` 广播，**开机后自动运行**（无需手动打开 App）
- **启动/停止**按钮：手动启停引擎（备用）
- **WebView 配置界面**：内嵌 HTTP 配置页（`http://127.0.0.1:8080/`），可配置服务器
  URL、令牌、唤醒词等；配置持久化到 `/data/data/com.xiaozhi.cli/files/config.json`
- 状态栏显示引擎运行状态

### 安装到 R1

R1 内存较小（512MB），`adb install` 可能因内存不足失败；建议先卸载预装应用释放内存，
再用 root 安装：

```sh
# 释放内存（R1 上有小爱AI等预装应用占用大量内存）
adb shell "su -c 'pm disable com.xiaomi.xiaoailite'"   # 卸载小爱AI

# 升级安装前，先用 root 卸载旧包 —— 直接 `adb install -r` 会一直卡在
# "waiting for device"（R1 内存小 + shell 用户的 pm 被拦截）
adb shell "su -c 'pm uninstall com.xiaozhi.cli'"

# 推送并用 root 安装（普通 shell 的 pm install 会被设备的 create_subproc 拦截）
adb push android/out/xiaozhi.apk /data/local/tmp/xz/
adb shell "su -c 'pm install /data/local/tmp/xz/xiaozhi.apk'"
adb shell "am start -n com.xiaozhi.cli/.MainActivity"
```

> 注意：`pm install`/`pm uninstall` 都必须用 `su -c` 以 root 执行 —— R1 固件对
> shell 用户的 `pm` 做了拦截（`create_subproc not support`），会导致 adb 连接断开；
> 且 R1 内存小（512MB），覆盖安装 `adb install -r` 常卡死在 "waiting for device"，
> 正确的做法是先 `su -c 'pm uninstall'` 卸掉旧包再推包安装。

> **无需修改 SELinux / root 权限**：APK 用 OpenSL ES（正常 App 音频通路，走系统 HAL），
> 在默认 Enforcing 下即可访问扬声器和麦克风。CLI 调试二进制走 ALSA 直连 `/dev/snd` 才需要
> permissive（`scripts/r1-selinux-permissive.sh`）。

### APK 部署经验（2026-08-04 实测）

**模型和配置已打包进 APK**（`assets/`），首次运行自动解压到应用数据目录
（`<files>/models/`、`<files>/config.json`），**无需手动拷贝**。文件由 App 自己创建、归 App
所有，所以 web 配置页可以正常保存。只需安装即可：

```sh
adb push android/out/xiaozhi.apk /data/local/tmp/xz/
adb shell "su -c 'pm install /data/local/tmp/xz/xiaozhi.apk'"
adb shell "am start -n com.xiaozhi.cli/.MainActivity"   # 首次启动（清除 stopped 状态）
```

**自动启动**：
- **开机自启**：`BOOT_COMPLETED` 已注册，R1 重启后自动运行引擎（需先手动启动过一次，
  Android 不向从未启动过的应用派发开机广播）。
- **升级自启**：`MY_PACKAGE_REPLACED` 已注册，覆盖安装后自动重启引擎。
- 全新安装后需要 `am start`（或用户点开应用）一次，之后开机/升级都全自动。

> 首包内的默认 `config.json` 指向内部测试服务器 `ws://192.168.9.100:8001`；`device_id` 为空时
> App 自动从 MAC 读取（`/sys/class/net/{wlan0,eth0}/address`）。web 页保存后会覆盖默认配置。

`config.json` 关键项（与 CLI 同格式，见 `config.json.example`）：`server_url`（内部测试服务器
`ws://192.168.9.100:8001/xiaozhi/v1/`）、`wake_word`（如"你好小智"）、`playback_rate: 48000`、
`input_device: "plughw:1,0"`、`output_device: "plughw:2,0"`。

> 模型路径不放在 config.json 里：APK 自动使用包内默认路径
> （`<files>/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01` 与
> `<files>/models/silero_vad.onnx`），web 配置页不显示也不允许修改；CLI 用 `-m`/`--vad-model`
> 参数指定。模型必须放在 app 数据目录下（`<files>/models/`），之前相对路径
> `files/models/...` 会因 App 进程 cwd 不可靠导致加载失败。

启动后验证：`adb forward tcp:8080 tcp:8080` 后浏览器打开 `http://127.0.0.1:8080/`（WebView 里的
配置页同地址），或 `curl http://127.0.0.1:8080/api/status` 看 `connection`/`wake_word`/
`vad_speaking`/`mic_level`/`cpu_percent`。注意 `cpu_percent` 是系统级数值，进程自身 CPU 用
`adb shell top -n 1` 看。

### 与 xiaozhi-esp32 的对应关系

| xiaozhi-esp32                 | xiaozhi-cli                       |
|-------------------------------|-----------------------------------|
| `protocols/websocket_protocol.*` | `src/protocol.*` + `src/websocket.*` |
| `audio/audio_service.*`       | `src/app.*`（状态机 + 队列）       |
| `audio/codecs` (Opus)         | `src/opus_codec.*`                 |
| `audio/engines/*` (AFE/AEC)   | `src/aec.*`（WebRTC AEC3）         |
| `audio/wake_words/custom_wake_word.*` | `src/wake_word_sherpa.*`   |
| `boards/common` I2S 驱动       | `src/audio_io_alsa.*` / `src/audio_io_opensl.*` |

## 回声抑制说明

R1 扬声器音量较大，必须做回声抑制否则设备会听到自己播放的声音。本实现：

1. **本地 AEC**: 播放 PCM 喂给 AEC3 的 render 通道（远场参考），麦克风信号先经
   `ProcessCapture` 去回声，**再喂给 VAD / 唤醒词 KWS**（与 ESP32 AFE 的 AEC→VAD 顺序一致），
   最后在聆听态编码上传（`use_aec`）。因此 TTS 播放时 VAD/电平反映的是消回声后的输入。
2. **自播抑制**: 设备自己播放 TTS（`kSpeaking`）时，状态页不上报 `vad_speaking`（设备知道自己
   在说话，麦克风听到的是自己）；麦克风电平表仍显示真实输入。
3. **服务端 AEC**: `protocol_version=2` 时每个上行音频帧携带毫秒级时间戳，xiaozhi 服务器可据此做
   二次 AEC。hello 消息中声明 `"features": {"aec": true}`。

> 空闲 CPU 影响：AEC 现在每个采集帧都运行，空闲 CPU 由 ~8-10% 升到 ~12%（A7 上可接受）。

## 已知限制

- 唤醒词模型当前固定使用 `sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01` 的文件名布局；
  其它 zipformer KWS 模型结构相同也可用。
- 自定义中文唤醒词依赖内置的小型拼音映射表；未收录的字会被跳过（回退到「你好小智」）。
- Android APK 用 OpenSL ES 后端（真机验证通过：SELinux Enforcing 下扬声器/麦克风正常）。
  CLI 调试二进制用 ALSA 直连 `/dev/snd`，需 root/permissive 环境。
- **AK7755 扬声器播放已解决**（见「R1 音频设备映射」）：直连 SDIN1 + CLKO=256fs + 立体声
  48 kHz。排查过程详见 `tools/audio_test.cc` 注释；曾误以为需要 DSP 固件，实际直连路径即可。
- 16 kHz 播放采样率在 AK7755 上失真/断续，必须用 48 kHz（`--playback-rate 48000`）。
