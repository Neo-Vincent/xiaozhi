# xiaozhi-cli

把 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) 移植到 **斐讯 R1**（Android 5.1, ARMv7）的
C++ 命令行客户端。使用自研的最小 RFC6455 WebSocket 客户端、Opus 编解码、WebRTC AEC3 回声抑制和
sherpa-onnx 唤醒词引擎，可在 Linux 上开发调试，也可交叉编译为 ARMv7 Android 二进制。

## 功能

- **协议**: 与 xiaozhi 服务器完成 `hello` 握手，二进制音频帧支持 v1/v2/v3，JSON 消息
  (`tts`/`stt`/`llm`/`mcp`/`system`/`alert`) 完整处理。
- **音频**: 16 kHz 单声道 16-bit PCM 采集/播放。Linux 后端使用 ALSA，Android 后端使用 OpenSL ES。
- **AEC**: WebRTC AEC3 本地回声抑制（`webrtc-audio-processing` v1.3），配合 v2 协议时间戳可选
  服务端 AEC。
- **唤醒词**: sherpa-onnx 关键词识别，默认唤醒词「你好小智」，支持自定义中文唤醒词（自动转换为
  模型拼音 token）或直接提供拼音格式。
- **交互**: 唤醒词或空格键开始对话，再按空格停止，`q` 退出。

## 目录结构

```
src/                 CLI 源码
  websocket.*        RFC6455 WebSocket 客户端（OpenSSL/明文）
  protocol.*         xiaozhi 协议（hello / 音频帧 / JSON）
  opus_codec.*       Opus 编解码封装
  aec.*              WebRTC AEC3 封装
  audio_io.*         音频后端抽象
  audio_io_alsa.*    Linux ALSA 后端
  audio_io_opensl.*  Android OpenSL ES 后端
  wake_word.*        唤醒词接口
  wake_word_sherpa.* sherpa-onnx 唤醒词实现
  app.*              CLI 主循环与状态机
  config.*           配置解析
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

- `GET  /`       配置页面（HTML 表单：服务器 URL、令牌、设备 ID、唤醒词、协议版本…）
- `GET  /config` 当前配置（JSON）
- `POST /config` 保存表单（校验 URL 必须以 `ws://`/`wss://` 开头，自动写入配置文件）
- `GET  /status` 设备状态页

保存后的配置写入 `--config-file` 指定的 JSON 文件，下次启动时自动加载；连接服务器失败时
CLI 会保持运行，方便通过网页修改配置后重启。

R1 上示例：

```sh
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. \
  ./xiaozhi_cli --http-port 8080 --config-file /data/local/tmp/xz/config.json --no-audio"
# 电脑浏览器打开 http://192.168.9.237:8080/
```

## 单元测试

```sh
cmake -B build-tests -S tests && cmake --build build-tests && ctest --test-dir build-tests
```

覆盖：Opus 编解码往返、协议 v2/v3 二进制帧结构、WebSocket 握手（见 `scripts/` 下的集成测试）。

## 交叉编译 ARMv7 Android（斐讯 R1）

1. 安装 Android NDK（r23+，本工程用 r27c 验证），导出 `ANDROID_NDK`。
2. `adb connect 192.168.9.237:5555` 连接 R1。
3. 运行 `./scripts/build_android.sh -a <ndk路径>`。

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
  ./xiaozhi_cli -m models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01 -u wss://... -d <MAC> -i <uuid>"
```

R1 音频设备映射：
- 麦克风阵列：`plughw:1,0`（RK_MA4，4 麦，48 kHz，CLI 自动重采样到 16 kHz）
- 扬声器：`plughw:2,0`（AK7755）
- `scripts/r1-setup-audio.sh` 负责配置 AK7755 混音器（解除 DAC Mute、打开 SDOUT 采集）。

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

## 与 xiaozhi-esp32 的对应关系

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

1. **本地 AEC**: 播放 PCM 喂给 AEC3 的 render 通道（远场参考），麦克风信号经
   `ProcessCapture` 去除回声后再编码上传（`use_aec`）。
2. **服务端 AEC**: `protocol_version=2` 时每个上行音频帧携带毫秒级时间戳，xiaozhi 服务器可据此做
   二次 AEC。hello 消息中声明 `"features": {"aec": true}`。

## 已知限制

- 唤醒词模型当前固定使用 `sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01` 的文件名布局；
  其它 zipformer KWS 模型结构相同也可用。
- 自定义中文唤醒词依赖内置的小型拼音映射表；未收录的字会被跳过（回退到「你好小智」）。
- Android 端 OpenSL ES 后端需要真机验证（无硬件无法在本仓库自动测试）。
