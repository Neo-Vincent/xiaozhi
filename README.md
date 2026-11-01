# xiaozhi-cli

把 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) 移植到 **斐讯 R1**（Android 5.1, ARMv7）的
C++ 命令行客户端。使用自研的最小 RFC6455 WebSocket 客户端、Opus 编解码、WebRTC AEC3 回声抑制和
**MNN** 唤醒词（KWS）与 **MNN** 神经 VAD（Silero），可在 Linux 上开发调试，也可交叉编译为 ARMv7 Android 二进制。

> **测试服务器约定**：后续测试（CLI、R1、Web UI）默认使用内部小智服务器
> `ws://192.168.9.100:8001/xiaozhi/v1`，除非另有说明。

## 功能

- **协议**: 与 xiaozhi 服务器完成 `hello` 握手，二进制音频帧支持 v1/v2/v3，JSON 消息
  (`tts`/`stt`/`llm`/`mcp`/`system`/`alert`) 完整处理。
- **音频**: 16 kHz 单声道 16-bit PCM 采集/播放，**统一走 OpenSL ES 后端**（正常 App 音频通路，
  走系统 HAL，无需 root/`/dev/snd` 权限、无需 SELinux permissive）。Linux 开发机构建为**空音频
  后端**（headless，仅协议/MCP 调试）。
- **AEC**: WebRTC AEC3 本地回声抑制（`webrtc-audio-processing` v1.3），配合 v2 协议时间戳可选
  服务端 AEC。**默认关闭**（`use_aec:false`）：本地 AEC3 在部分设备上会把近端人声一起压制，
  需要时可显式开启。**已针对 OpenSL ES 通路重新校准**：渲染参考延迟缓冲对齐回声路径
  （`aec_render_delay_ms`，实测 R1 约 670ms）、渲染参考按扬声器音量缩放、渲染/采集在
  单线程串行调用（详见「回声抑制说明」）。内置**一键校准**（MCP `self.aec.calibrate` + 状态页按钮），
  换设备可重新测量并自动写回配置。
- **麦克风增益**: 软件固定增益（`mic_gain`，**默认 6 dB**）。增益加在**原始采集（AEC 之前）**。
  `uni4mic` 波束输出本身已经偏热（大音量音乐峰值接近 0 dBFS），+12~+18dB 会在 AEC 前
  削顶 2-7% 样本、破坏回声线性；而 OpenSL 原始麦约 -28dBFS，需要 +12~+18dB 才够 ASR/唤醒。
  默认 6 是远场收音与削顶之间的折中，按采集后端在网页/状态页按 `mic_level` 调整
  （详见「麦克风增益校准」）。
- **唤醒词**: **MNN** 关键词识别（`kws_mnn`：移植自 sherpa-onnx 的流式 zipformer transducer，
  encoder/decoder/joiner 由 MNN 推理，特征/切块/解码/拼音匹配在 `src/kws_mnn/`），默认唤醒词
  「天猫精灵」，内置「小爱同学」「你好小智」等可选词；`wake_word` 用逗号分隔可同时启用多个
  （如 `天猫精灵,小爱同学`），也支持自定义中文唤醒词（自动转换为
  模型拼音 token）或直接提供拼音格式。**空闲态由 VAD 门控**：静音时完全跳过神经推理，仅有
  声音能量时才把音频喂给 VAD/KWS（详见「唤醒词 KWS CPU 优化」与「VAD（对齐 ESP32）」）。
  **KWS 覆盖 idle/not_connected/music/speaking**（speaking 播报中可随时唤醒打断；not_connected
  未连接时唤醒会播「网络未连接」反馈提示音，见「唤醒提示音」），唯独 `kListening` 不跑
  KWS：进入会话后由服务器做 ASR/VAD。**默认连续对话模式 `followup`** 下，聆听态仍会在
  上行门控关闭时跑本地 VAD，只有确认到持续人声才把音频（含预滚）传给服务器；没人说话时
  只上传静音，追问窗口结束就本地结束会话，避免电视/旁人说话被服务器误识别成指令
  （详见「连续对话与上行门控」）。
- **灯光（呼吸灯状态指示）**: 用 R1 的 `multi_leds0` 多色 LED 直观展示小智状态——**软件驱动呼吸**，
  亮度跟随实时音频电平（聆听=mic 电平、播报/音乐=播放电平），idle 用低亮度暖色避免蓝色光污染。
  详见「灯光（呼吸灯）」。网页和 MCP 提供总开关与手动测试。
- **交互**: 唤醒词或空格键开始对话，再按空格停止，`q` 退出。**R1 的 OK 键也是唤醒键**
  （App 前台焦点时按下 OK = 一次唤醒，与唤醒词走同一分派：未连接播「网络未连接」反馈、已连接
  idle/music 播「在的」后进会话、播报中直接打断）。**音量键控制播放音量**：音量加减键每按
  一次调整 **5%**（按住连续调整，范围 0-100，与网页滑块 / `self.audio_speaker.*` MCP 工具是同一份音量）。
  **APK 下该音量就是 Android 系统音量**（AudioManager MUSIC 流，实际扬声器音量）；CLI/host
  无 Java 上下文时回退为设备内软件音量。**唤醒优先级最高**：除
  `kListening`（麦克风已直连服务器）外，其余状态都可唤醒并打断当前任务——`kSpeaking`
  播报中唤醒直接取消后续 TTS（发 `abort_speaking` + 清播放缓冲）；`kMusic` 播放中唤醒
  暂停音乐；`kNotConnected` 未连接时唤醒播「网络未连接」提示音作反馈（不开始会话）。
  空闲/音乐中唤醒时设备端会先播放**本地提示音**（`prompts/` 下的 `wake.wav`「在的」，
  见「唤醒提示音」），播完才进入聆听。

## 目录结构

```
src/                 CLI 源码
  mcp/                MCP 模块（JSON-RPC 2.0 + 设备工具）
  websocket.*        RFC6455 WebSocket 客户端（OpenSSL/明文）
  protocol.*         xiaozhi 协议（hello / 音频帧 / JSON）
  opus_codec.*       Opus 编解码封装
  aec.*              WebRTC AEC3 封装
  aec_calib.*        AEC 回声路径延迟校准（周期测试音 + 互相关，可一键重校准）
  audio_io.*         音频后端抽象 + 工厂（Android→OpenSL ES，host→空后端）
  audio_io_opensl.*  OpenSL ES 后端（正常 App 音频通路，走系统 HAL，无 root）
  vad.*              VAD（能量预门控 + MNN Silero 神经 VAD；电平表 + 唤醒词门控）
  vad_mnn/           MNN Silero VAD（`silero_vad.mnn`，LSTM 流式 + 语音/静音迟滞）
  wake_word.*        唤醒词接口
  wake_word_mnn.*    MNN 唤醒词实现（默认；kws_mnn）
  kws_mnn/           MNN 关键词识别（特征/切块/transducer 解码/拼音匹配，移植自 sherpa-onnx）
  prompt.*           设备端提示音播放（"在的"/"网络未连接"/定时提醒，WAV 解析 + 播放 + AEC 参考）
  app.*              CLI 主循环与状态机
  config.*           配置解析
  log_store.*        设备日志环形缓冲（可选，默认不编译；`XZ_ENABLE_LOG_PAGE=ON` 时供 /log 网页查看）
prompts/             提示音 WAV（wake.wav="在的"、network.wav="网络未连接"、alarm.wav=定时提醒，16k mono）
tools/
  i2creg.c           i2c 寄存器读取小工具（调试 ES7243/AK7755 用，需 root）
  led_driver/        呼吸灯 root 守护进程（SELinux 拦截 app 域写 sysfs，见「灯光」）
  aec_calib/         AEC 校准独立 APK
third_party/         依赖（见 fetch 脚本）
cmake/               Android ARMv7 NDK 工具链
scripts/             构建/下载脚本
models/              唤醒词模型（scripts/fetch_models.sh 下载）
tests/               单元测试
```

## 在 Linux 上构建（开发调试）

```sh
# 1. 安装系统依赖
sudo apt install build-essential cmake meson ninja-build libssl-dev

# 2. 拉取依赖（libopus 静态库；MNN/kaldi 由 CMake FetchContent 自动拉取）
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
    -i <client-uuid> -m models/kws-zipformer-wenetspeech-3.3M-MNN \
    --mic-gain 10 --aec-delay 670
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
                      服务器连接、会话 ID、**VAD 检测（有人/无人说话）**、**Mic 电平**、音乐、音量、
                      **AEC 延迟**、CPU、内存、运行时间）。页面含**「重新校准」按钮**一键触发 AEC
                      回声延迟校准（见「回声抑制说明」）
- `GET  /api/status` 设备状态 JSON（`connection`/`session_id`/`vad_speaking`/`mic_level`/
                      `cpu_percent`/`mem_used_mb`/`mem_total_mb`/`uptime_seconds`/
                      `aec_render_delay_ms` 等原始值，供程序调用；百分比、时长等由前端自行计算）
- `POST /api/aec/calibrate` 触发 AEC 回声延迟校准（播放测试音约 6s 后返回实测延迟，
                      `{"ok":true,"aec_render_delay_ms":670}`；结果自动写回配置并持久化）
- `GET  /chat`       对话框聊天页（气泡 UI + 输入框，每 2 秒轮询；语音输入的 ASR 识别结果
                      以「我」的气泡显示）
- `POST /api/chat`   发送文本到服务器（`{"type":"listen","state":"detect","text":"..."}` 格式）
- `GET  /api/chat`   对话历史 JSON（user/assistant 消息）
- `GET  /log`        设备日志页（**需 `-DXZ_ENABLE_LOG_PAGE=ON`，默认不编译**；终端风格，
                      JS 每秒轮询 `/api/log` 增量追加；含「清空」按钮）
- `GET  /api/log`    设备日志 JSON（滚动环形缓冲，最多 2000 条；支持 `?since=<seq>` 增量拉取、
                      `?limit=<n>` 上限）。每条含 `seq`/`time`（`YYYY-MM-DD HH:MM:SS.mmm`）/
                     `category`/`message`
- `POST /api/log/clear` 清空设备日志（同样仅在 `XZ_ENABLE_LOG_PAGE=ON` 时存在）

保存后的配置写入 `--config-file` 指定的 JSON 文件，下次启动时自动加载；连接服务器失败时
CLI 会保持运行，方便通过网页修改配置后重启。

### 设备日志页

日志页默认**不编译**（CMake 选项 `XZ_ENABLE_LOG_PAGE=OFF`），需要调试时加
`-DXZ_ENABLE_LOG_PAGE=ON`；关闭时 /log 页面、/api/log 接口和内存里的日志环形缓冲都不存在。

`/log` 页实时显示三类带时间戳的事件（环形缓冲，滚动保留最近 2000 条）：

- **状态转移**（`category=state`）：设备状态机每次切换，如 `idle -> listening`、`listening -> speaking`；
- **服务器消息**（`category=server`）：从服务器收到的每条 JSON（含 hello 握手、`tts`/`stt`/`llm`/`mcp`）；
- **发给服务器的消息**（`category=send`）：设备发给服务器的每条 JSON（含 hello、`listen` 指令、MCP 调用）。

`GET /api/log?since=<seq>` 返回 `seq > since` 的新条目（前端据此增量追加，前端每秒轮询）；
`POST /api/log/clear` 清空。二进制音频帧不记入日志（避免刷屏）。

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

语音对话时，服务器返回的 `stt` 消息（ASR 识别结果）也会写入对话历史，以「我」的气泡显示，
因此页面能同时看到「用户说了什么」和「助手回复了什么」。

> 协议细节：**助手回复文本来自 `tts` 消息的 `state="sentence_start"` 的 `text` 字段**，
> 每句一条。`llm` 消息只携带情绪（`emotion:"happy"`，其 `text` 字段是情绪 emoji，如 `🙂`），
> **不要**把它当回复文本入库——否则聊天页会一直显示表情包。

> 需要服务器支持该文本入口（把 `state=detect` 的 `text` 当用户语音处理）。若命中服务器
> `wakeup_words` 且 `enable_greeting:true`，则服务器只回问候语。

## AP 配网（无 WiFi 时通过开放热点配置）

R1 无屏幕，首次开机（或断网）时若系统**没有任何已保存的 WiFi 网络**，引擎会自动进入
**配网模式**：把 WiFi 射频切为**开放热点** `XiaozhiR1`（无密码），手机连上热点后浏览器打开
`http://192.168.43.1:8080`（复用上述 HTTP 配置页），在新增的「WiFi 配网」区输入目标
SSID/密码 →「保存并连接 WiFi」→ R1 通过 `WifiManager.addNetwork + enableNetwork`
（**无需 root**，Android 5.1 自动持久化）切到 STA 客户端模式，热点自动关闭，引擎自动重连
小智服务器。

**触发方式**：

| 方式 | 说明 |
|------|------|
| 自动 | 启动/断线后约 20s 仍在 `kNotConnected` 且无已保存网络 → 自动开热点；窗口期默认 600s（`ap_provision_timeout`），到期未连上自动关闭，避免反复开关 |
| 手动 | `kNotConnected` 时按 OK 键（或唤醒词）→ 直接开热点 |
| 网页 | 配置页「开启配网热点」按钮（需已能访问配置页时才可用） |

**配置**（`config.json` / CLI 参数）：

| 配置项 | CLI 参数 | 默认 | 说明 |
|--------|---------|------|------|
| `ap_provision` | `--no-ap-provision` 关闭 | `true` | 是否启用自动配网模式 |
| `ap_provision_timeout` | `--ap-timeout <sec>` | `600` | 热点保持时间，超时自动关闭 |
| `ap_ssid` | `--ap-ssid <ssid>` | `XiaozhiR1` | 开放热点名称（无密码） |
| `wifi_ssid` / `wifi_password` | —（仅页面） | 空 | 页面保存的目标网络凭据 |

**实现**（Phase A）：

- **Java `WifiBridge.java`**：封装 `WifiManager`/`ConnectivityManager`，`enableAp/disableAp`
  （反射 `setWifiApEnabled`，开放热点）、`startConnect`（`addNetwork`+`enableNetwork`，**后台线程**
  轮询连接结果，Web 页轮询 `/api/wifi/status` 拿结果）、`hasConfiguredNetworks`、
  `apIp()`（枚举接口，默认 `192.168.43.1`）。
- **Native `src/wifi.{h,cc}` + `wifi_stub.cc`（host）+ `wifi_jni.cc`（Android）**：`IWifi` 接口
  （对齐 `IBluetooth` 依赖注入），host 构建为 stub。
- **`config_server.cc`**：配置页新增「WiFi 配网」区 + `GET /api/wifi/status`、
  `POST /api/wifi/connect`、`POST /api/wifi/ap`。
- **`app.cc`**：`kNotConnected` 时 `UpdateProvisioning()` 驱动自动开/关热点；连上服务器自动
  `ExitProvisioning()`；OK 键/唤醒词在未连接态手动开热点。
- **Manifest**：新增 `ACCESS_WIFI_STATE`、`CHANGE_WIFI_STATE`、`ACCESS_NETWORK_STATE`、
  `CHANGE_NETWORK_STATE`。

**已知限制 / 待真机验证**：

- `setWifiApEnabled` 是 Android 5.1 的 @hide 反射 API，R1 的 RTL8723BS softAP 是否可用需真机
  验证（Phase A 首要验证项）；若失败，退路是蓝牙 SPP 配网（方案 A）。
- 热点 IP 默认 `192.168.43.1`（Android tethering 子网），运行时由 `apIp()` 枚举实际值。
- 开放热点无密码：仅在配网临时窗口期使用，配网成功后自动关闭；介意安全性可自行改为
  `ap_provision=false` + 手动触发。
- 配置页的 WiFi 表单只在 `WifiBridge` 可用（Android APK）时显示；host/CLI 构建隐藏。

## 单元测试

```sh
cmake -B build-tests -S tests && cmake --build build-tests && ctest --test-dir build-tests
```

覆盖：Opus 编解码往返、协议 v2/v3 二进制帧边界（含 32 位溢出回归）、状态机转移表、
resampler、日志环形缓冲、MCP JSON-RPC、音乐播放（本地 HTTP 服务）、VAD 能量回退
与 `Process()/Reset()` 并发、`MediaPlayer::CurrentUrl()` 读写并发、`ConfigServer`
配置写入与引擎读取并发（共享配置锁）。

并发相关用例的竞态需用 **ThreadSanitizer** 才能真正判定，提供可选开关：

```sh
cmake -B build-tests-tsan -S tests -DXZ_TEST_TSAN=ON
cmake --build build-tests-tsan
# 部分内核/ASLR 配置下需关闭地址随机化：
setarch "$(uname -m)" -R ./build-tests-tsan/vad_test
```

线程安全 / 编码队列 / AEC 打断的修复说明见
[`docs/thread-safety-and-queue-fixes.md`](docs/thread-safety-and-queue-fixes.md)。

## 交叉编译 ARMv7 Android（斐讯 R1）

1. 安装 Android NDK（r23+，本工程用 r27c 验证），导出 `ANDROID_NDK`。
2. `adb connect 192.168.9.237:5555` 连接 R1。
3. 运行 `./scripts/build_android.sh -a <ndk路径>`。

### 本机开发工具位置（2026-08-04 实测记录）

`adb` 不在系统 PATH 中，脚本默认使用裸命令 `adb`，部署时需用 `ADB=` 显式指定；其余工具通过
环境变量传给脚本：

| 工具 | 路径 |
|------|------|
| adb（platform-tools 37.0.1） | `/home/neo/git/xiaozhi/platform-tools/adb` |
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
ADB=/home/neo/git/xiaozhi/platform-tools/adb \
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
- 由 CMake FetchContent 拉取并静态编译 MNN + kaldi-native-fbank（KWS/VAD，无 onnxruntime 依赖）。

部署到 R1：

```sh
ANDROID_NDK=/path/to/ndk ./scripts/deploy_r1.sh run
```

产物 `build-android/xiaozhi_cli` 为 `armeabi-v7a` ELF。运行：

```sh
adb shell "cd /data/local/tmp/xz && LD_LIBRARY_PATH=. \
  ./xiaozhi_cli -m models/kws-zipformer-wenetspeech-3.3M-MNN -u ws://192.168.9.100:8001/xiaozhi/v1 -d <MAC> -i <uuid> --playback-rate 44100"
```

**音频全部走 OpenSL ES（正常 App 音频通路，系统 HAL），不依赖 ALSA、不需要 root、不需要
SELinux permissive、也不需要手动配置 codec**：OpenSL ES 打开 44.1 kHz 立体声流，由
AudioFlinger/HAL 自动转换到 AK7755 硬件时钟并完成 codec 配置。麦克风同样由 HAL 处理
（4 麦阵列 → 16k 单声道）。R1 的 AudioFlinger 硬件输出固定为 48 kHz，任意 OpenSL 采样率
都由 HAL 重采样。

> 历史：早期方案用 ALSA 直连 `/dev/snd` 需要 root/permissive 并手动配置 AK7755
> （`DAC MUX=SDIN1` + `CLKO=256fs` 等），已废弃删除，全部改用 OpenSL ES。

## 真机验证结果（斐讯 R1 / Android 5.1.1 / rk322x）

在真实 R1 上已验证：

| 项目 | 结果 |
|------|------|
| ARMv7 二进制运行 | ✅ `armeabi-v7a` ELF，Android 5.1 linker 正常加载 |
| TLS/WebSocket | ✅ 与 `wss://api.xiaozhi.me` 完成 TLS 握手 + RFC6455 握手 |
| xiaozhi 协议 | ✅ hello 握手、`listen:start/stop`、二进制 Opus 帧上传 |
| 音频采集 | ✅ 4 麦阵列 48kHz 采集 → 重采样 16k → Opus 编码 → 网络上传 |
| 麦克风增益 | ✅ 原始采集峰值约 -28dBFS，`mic_gain=+18dB` 后约 -12dBFS，ASR 由乱码变为完整识别 |
| AEC3 回声抑制 | ✅ 针对 OpenSL 通路重新校准：回声路径延迟实测 ~670ms，渲染参考延迟对齐 + 音量匹配 + 单线程串行调用（修复 AEC 导致麦克风录音断断续续的问题）；扬声器 440Hz 回波实测 **ERLE = 28.6 dB** |
| AEC 一键校准 | ✅ 内置校准（MCP `self.aec.calibrate` / HTTP 按钮）实测 611ms 并自动写回配置 |
| 唤醒词 | ✅ MNN 模型在 R1 上加载并运行 |
| 音频播放 | ✅ AK7755 扬声器输出，麦克风可拾取（回声路径确认） |
| 4 麦波束成形采集（可选） | ✅ `capture_backend:"uni4mic"`：出厂 HAL 走 `use_4mic=0` 不用 4 麦算法；改用 root helper 直开 card1 + 云知声 4 麦前端（`unpack_es_v2` → 波束/降噪）→ 16k 单声道经本地 TCP 给 app，连不上自动回退 OpenSL。详见 [`docs/r1-builtin-aec-and-mic-reuse.md`](docs/r1-builtin-aec-and-mic-reuse.md) 与 [`r1-deploy/uni4mic/`](r1-deploy/uni4mic/README.md) |

> 说明：官方服务器 `wss://api.xiaozhi.me` 会对未激活设备返回 404，属正常；使用自己的
> xiaozhi 服务器或完成设备激活后即可正常对话。

## 唤醒词 KWS CPU 优化（VAD 门控）

**背景**：MNN 的 zipformer KWS 是神经模型，原实现空闲态 100% 时间对全部音频做推理
（`AudioCaptureHandler` 每帧无条件 `wake_word_->Feed`），R1（rk322x，A7）空闲 CPU 高达
**58-60%**。原先的 `VadDetector` 只是给网页电平表用，完全不参与音频门控。

**优化内容**（`src/app.cc` 的 `AudioCaptureHandler`）：

1. **VAD 门控 + 预滚缓冲**：空闲/未连接态仅在 `vad_.speaking()` 为真（由能量预门控 + MNN Silero 神经
   VAD 联合判定，见「VAD（对齐 ESP32）」）时才喂 MNN KWS；静音帧直接跳过（不
   `AcceptWaveform`、不 `DecodeKeywordStream`），省掉全部神经推理。为避免门控把唤醒词开头切掉
   （VAD 自身检测延迟 ~100-200ms，纯门控会让 KWS 从词中段开始喂，唤醒不可靠），每帧（代价仅为
   一次拷贝，无推理）都写入一个 **600ms 滚动预滚窗口**；VAD 判到说话起始的瞬间，先把窗口里起始
   之前的帧补喂给 KWS，再切换实时帧——KWS 能看到完整的唤醒词开头。
2. **不手动 `Reset()` KWS**：MNN zipformer 检测到关键词后靠内部 trailing-blanks 在静音中自动
   重武装（约 1.5s），手动 Reset 会破坏它，导致只能唤醒一次。静音期不喂帧，因此无需静音计数器。
3. **聆听态不跑 KWS**：已唤醒进入对话后不再喂 KWS（删除原 listening+AEC 分支里
   `wake_word_->Feed(AEC输出)` 的调用，那是多余的重复检测）。
4. **播报态喂 KWS**：`kSpeaking` 播报中也喂 KWS（**无条件喂帧**），保证「你好小智」能随时打断
   正在进行的 TTS。会话期 CPU 略增，但唤醒优先级优先；TTS 回声由 AEC/服务器 AEC 处理。

**音乐期（`kMusic`）门控**：音乐播放时扬声器声音灌进麦克风，Silero（按干净人声训练）常判
「无人说话」，若沿用上面的 VAD 门控，唤醒词 KWS 会被饿死、音乐期永远无法唤醒。处理分两种：

- **`use_aec:true`（推荐）**：音乐回声被 AEC 消掉，麦克风≈静音，VAD 门控照常工作（KWS 只在
  有人说话时跑，音乐期 CPU 低）。
- **`use_aec:false`（默认）**：无 AEC 时对音乐期 KWS **无条件喂帧**（跳过 VAD 门控），保证
  「你好小智」能打断音乐，代价是音乐期 CPU 明显升高。

**真机效果**（同一安静房间，`mic_level=0`，`vad_speaking=false`）：

| 版本 | 空闲 CPU |
|------|---------|
| 旧行为（无条件喂 KWS） | 58-60% |
| VAD 门控 + 预滚 + 聆听态停 KWS（含 AEC） | ~12% |
| VAD 门控 + 预滚 + 聆听态停 KWS（无 AEC） | 6-7% |

省约 **85-90%**。验证方法：`adb shell top -n 1` 看 `xiaozhi_cli` / `com.xiaozhi.cli` 进程，或访问
`http://<R1>:8080/api/status` 看 `vad_speaking`/`mic_level`/`cpu_percent`。

> 注意：2026-08 曾为修复「唤醒词开头被门控切掉」暂时移除门控、无条件喂帧，导致空闲 CPU 回到
> 58-60%（README 描述过 VAD 门控但代码已回退）。重新实现为「VAD 门控 + 预滚缓冲」后，空闲 CPU
> 回到 ~6-12% 且唤醒词开头不再丢失（真机验证：TTS 回放「你好小智」扬声器回声被麦克风拾取，
> KWS 正常唤醒并上报 `listen:start`）。

**调参**（均可通过 `config.json` / 启动参数 / 网页配置页修改，无需重编译）：

- `mic_gain`（dB，默认 **6**）：麦克风固定数字增益，加在 AEC 之前。
  - `uni4mic`（4 麦 helper）：输出已经接近满幅（大音量音乐峰值 ~0 dBFS），**6 是折中**；
    +12dB 会削顶约 2-7%，破坏 AEC 的线性回声路径；0 最干净但远场人声偏小。
  - `opensl`：原始麦峰值约 **-28dBFS**，需要 **+12~+18dB**，否则 VAD 门控 + KWS 只看到
    近乎静音、唤醒词不会触发。
  - 以状态页 `mic_level` 为准：安静环境正常人声 ~70-80%（约 -12~-18dBFS），且播放音乐时
    不应长期顶到 90+（说明在削顶）。
- `vad_threshold`（Silero 检测阈值，默认 0.25）：`src/vad.cc` 传给 MNN Silero VAD 的阈值。唤醒不灵可
  调低（更灵敏，门控更早打开喂 KWS），环境噪声大可调高。
- `vad_pre_gate_db`（能量预门控阈值，默认 **-50 dBFS**）：`src/vad.cc` 的能量预门控。
  低于它视为纯静音、跳过神经推理。提高省更多 CPU（但可能漏掉很轻的说话声），降低则更灵敏。
- `kws_preroll_frames`（唤醒词预滚窗口，默认 10 = 600ms）：`src/app.cc` 的
  `kKwsPrerollFrames`。VAD 门控只在 `speaking()` 时喂 KWS，唤醒词开头靠这个窗口补回；
  唤醒不可靠时适当加大，CPU 无影响（仅拷贝）。
- `src/vad.cc` 的 `kNeuralHangoverFrames`（8，约 0.5s）：说话结束后 `speaking` 保持的帧数（迟滞）。
- `src/vad.cc` 的 `kNeuralResetNoSpeechFrames`（50，约 3s）：有能量但 Silero 一直不判为语音时
  重置神经 VAD 的帧数（防止连续噪声/音乐让内部缓冲无界增长）。
- **KWS 解码器参数**（硬编码在 `src/wake_word_mnn.cc`，`config.json` / 网页均无法修改，改后需重编译）：
  `keywords_score=4.0`（context-graph 每 token 加分，越大召回越高、误唤醒越多）、
  `keywords_threshold=0.1`（命中要求 keyword token 平均后验概率下限）、
  `num_trailing_blanks=0`（判定条件是 `> num_trailing_blanks`，0 表示词尾需 1 帧 blank≈40ms；
  这是「说快一点就唤不醒」的主因——连读时词尾没有 80ms 静音，旧值 1 会一直不触发）、
  `max_active_paths=8`（每帧保留的假设数，越大越不容易把完整拼音链剪掉；只增加轻量 joiner 计算，
  encoder 成本不变，且 KWS 有 VAD 门控，仅说话时耗 CPU）。

## 唤醒提示音（设备端本地提示 / 未连接反馈 / 定时提醒）

除连续对话（`kSpeaking` 中唤醒直接打断）外，其他场景唤醒时设备会先播放一段**预制的本地
提示音**：空闲/音乐唤醒播「在的」，提醒用户状态已切换，播完才进入聆听（避免服务器把提示音
当用户语音）；未连接唤醒播「网络未连接」，仅作反馈、不开始会话（联网后需再次唤醒）：

| 场景 | 提示音 | 文件 |
|------|--------|------|
| 空闲唤醒 `kIdle` | 「在的」 | `prompts/wake.wav` |
| 音乐中唤醒 `kMusic` | 「在的」（先暂停音乐） | `prompts/wake.wav` |
| 未连接唤醒 `kNotConnected` | 「网络未连接」（仅反馈，不开始会话） | `prompts/network.wav` |
| 播报中唤醒 `kSpeaking` | 无（连续对话，直接取消 TTS） | — |
| 定时器/闹钟到期 | 三声双音提示 | `prompts/alarm.wav` |

实现（`src/prompt.*`）：

- 提示音为 **16 kHz mono 16-bit WAV**，通过 `audio_->Play()` 播放（与 TTS 同一通路，后端自动
  重采样到 44.1k）；PCM 同时喂 AEC render 参考，回声被本地 AEC 消掉。
- 播放由一个专用线程按帧喂入——`AudioIO::Play` 在缓冲满时阻塞、由设备时钟驱动节奏，所以无需
  软件定时；播完（含尾部 `kPromptTailMs` 收尾）通过 `kPromptDone` 事件通知事件循环，再发
  `listen:start`。**播放期间（`kPrompting`）麦克风不上传**。
- 缺文件 / 无音频后端 / headless 时**自动跳过并立即进入聆听**，行为与未启用提示音完全一致。
- 播放期间新增状态 **`kPrompting`**：LED 白色快呼吸，状态页显示「唤醒提示中」。

配置：

- CLI：`--prompt-dir <dir>`（或 `config.json` 的 `prompt_dir`），目录下放 `wake.wav`、
  `network.wav` 与 `alarm.wav`；**留空 = 禁用提示音**（唤醒直接开始会话，老配置不受影响）。
- APK：提示音打进 `assets/prompts/`，首次运行解压到 `<files>/prompts/`，路径由 `xz_jni.cc`
  固定设置，不可在网页修改。
- `deploy_r1.sh run` 自动推送 `prompts/` 并带 `--prompt-dir`。

提示音文件用 edge-tts 生成（`zh-CN-XiaoxiaoNeural`），已裁剪前后静音；如不满意发音可自行替换
同名 WAV（保持 16k mono）。

## VAD（对齐 ESP32）

**背景**：`xiaozhi-esp32` 的 VAD 不是能量检测，而是乐鑫 **ESP-SR AFE** 里的 **VADN 神经网络模型**
（`afe_config->vad_init=1`、`VAD_MODE_0`、`vad_min_noise_ms=100`，每个 AFE 输出块返回
`VAD_SPEECH`/`VAD_SILENCE`，见 `xiaozhi-esp32/main/audio/engines/afe_audio_engine.cc`）。
VADN 打包在 esp-sr SDK 的私有格式里，难以原样移植到 Android/ARMv7。

**R1 方案**：用 **MNN** 跑 **Silero VAD**（`silero_vad.mnn`，Whisper 等公认的神经 VAD，
效果不输甚至优于 ESP-SR VADN），与唤醒词 KWS 共用同一套 MNN 静态库，**不再依赖
sherpa-onnx/onnxruntime**。模型由 `scripts/fetch_models.sh` 下载 Silero v4 ONNX 后用
`scripts/convert_silero_vad_mnn.sh` 转成 MNN（MNN `Module` 跑含 `If`/LSTM 子图的 Silero v4，
输入 `input/sr/h/c`，输出 `output/hn/cn`）。

实现是「**能量预门控 + Silero 神经 VAD**」两级（`src/vad.cc` + `src/vad_mnn/`）：

1. **能量预门控**：每帧算 RMS，低于 `vad_pre_gate_db`（-50 dBFS）视为纯静音，直接跳过神经推理
   （保空闲 CPU）；有能量才把音频喂给 Silero。
2. **Silero VAD（MNN）**：对能量之上的音频按 512 样本（16k）窗口流式推断，`MnnSileroVad` 内部
   维护 LSTM `h/c` 状态并移植 sherpa-onnx 的语音/静音迟滞（`min_speech_duration`/
   `min_silence_duration`），给出真实的「是否在说话」——能区分**人声 vs 噪声**（这在纯能量
   VAD 下做不到，比如房间里的持续背景噪声会被一直当成语音）。
3. **迟滞与复位**：短停顿期间 `speaking` 保持（`kNeuralHangoverFrames`）；持续静音后关闭并
   Reset 神经 VAD；持续有能量但 Silero 不判语音（连续噪声/音乐）时周期性 Reset，防止内部
   LSTM/分帧状态漂移。

**配置**：CLI 用参数 `--vad-model <file>` 指定模型（如 `models/silero_vad.mnn`）；Android APK 固定使用
包内路径（`<files>/models/silero_vad.mnn`），不开放给 web 界面修改（用户无需关心模型路径）。
未指定模型时回退到纯能量 VAD（网页电平表照常工作）。启动日志出现
`[vad_mnn] Silero VAD (MNN) ready` 即生效。可用 `-DXZ_USE_MNN_VAD=OFF` 编译掉 MNN VAD
（退回能量 VAD）。

**验证**：`http://<R1>:8080/api/status` 的 `vad_speaking`/`mic_level`：静音时
`vad_speaking=false`；播放音乐/TV 噪声时（纯能量 VAD 会误判为语音）Silero 仍应为 `false`；
人说话时快速变 `true`。

> **作用域**：VAD 在空闲/音乐态用于门控唤醒词 KWS；`kListening` 会话期间在默认
> `followup` 模式下还用于**上行门控**（见「连续对话与上行门控」）：门控关闭时本地上传静音、
> 继续跑 VAD 等语音起始；门控打开后服务器接管 endpointing。`mic_level` 电平表全程照常更新。
> `continuous_mode=always`（旧行为）下才是一直上传服务器、本地只留电平表。

## MCP 模块（音乐播放等工具）

MCP 框架独立成模块，与 xiaozhi 核心解耦（依赖注入）：

```
src/mcp/
  mcp_server.{h,cc}       JSON-RPC 2.0 框架（initialize、tools/list 分页、
                          tools/call、schema 校验、user-only、结果/错误）
  media_player.{h,cc}     IMediaPlayer 接口（注入给 MCP 工具）
  media_player_impl.{h,cc} minimp3 MP3 流式解码 + 环形缓冲（含播放进度）
  http_stream.{h,cc}      HTTP GET 流（支持 302 重定向、分段读取）
  led.{h,cc}              ILedController 接口 + sysfs 实现（呼吸线程、状态/电平驱动）
  tools/
    tool_args.h           参数读取小工具（ArgStr/ArgInt/ArgBool）
    music_tool.{h,cc}     self.music.* 工具集
    volume_tool.{h,cc}    self.audio_speaker.* 工具集（音量/静音）
    aec_tool.{h,cc}       self.aec.calibrate（回声延迟校准，user-only）
    led_tool.{h,cc}       self.led.*（开关/状态/颜色/亮度/模式）
    bluetooth_tool.{h,cc} self.bluetooth.* 工具集（pair/unpair 为 user-only）
    wifi_tool.{h,cc}      self.wifi.get_status
    device_tool.{h,cc}    self.get_device_status / self.get_system_info
    session_tool.{h,cc}   self.session.end / self.session.stop_speaking
    timer_tool.{h,cc}     self.timer.*（定时器/闹钟）
```

### 工具命名与分层

遵循 xiaozhi 生态约定：**`self.<子系统>.<动作>`**，读取类用 `get_`（如
`self.get_device_status`、`self.audio_speaker.set_volume`、`self.led.get_status`）。

- **user-only 工具**（`McpTool::SetUserOnly`）默认对 AI 隐藏，仅在 `tools/list`
  传 `params.withUserTools=true` 时列出，供配套 App/用户直接触发，避免 AI 被
  提示注入而自主调用：`self.aec.calibrate`、`self.bluetooth.pair` /
  `self.bluetooth.unpair`。
- **schema 校验**：`AddIntParam`/`AddEnumParam`/`AddBoolParam` 会把
  `minimum`/`maximum`/`enum` 写进 inputSchema，并在 `tools/call` 时校验，
  非法参数返回 JSON-RPC `-32602`；`AddStringArrayParam`/`AddStringOrArrayParam`
  用于数组参数（后者接受字符串或字符串数组，如音乐播放列表）。
- `initialize` 返回 `serverInfo`（`xiaozhi-cli` + 固件版本）；`tools/list`
  支持 `cursor`/`nextCursor` 分页（单页上限 8 KB，对齐上游）。

### 工具总览

| 子系统 | 工具 | 说明 |
|--------|------|------|
| 设备 | `self.get_device_status` | 聚合实时状态（音量/静音、音乐、灯光、蓝牙、WiFi、系统负载、固件） |
| 设备 | `self.get_system_info` | 型号、固件版本、设备 ID、uptime、内存/CPU |
| 音量 | `self.audio_speaker.set_volume` / `get_volume` | 设置/查询音量 0-100 |
| 音量 | `self.audio_speaker.adjust_volume` | 相对增减（"大声点/小声点"） |
| 音量 | `self.audio_speaker.set_mute` / `get_mute` | 静音/取消（记住静音前音量） |
| 音乐 | `self.music.play/pause/resume/stop` | 播放控制（play 支持单曲或播放列表） |
| 音乐 | `self.music.get_status` | state/url/position_ms/index/total |
| 灯光 | `self.led.set_enabled` / `get_status` | 开关、状态 |
| 灯光 | `self.led.set_color` / `set_brightness` / `set_mode` | 颜色 RRGGBB、亮度、模式 auto/manual/off |
| 蓝牙 | `self.bluetooth.get_status` / `set_enabled` | 状态、开关 |
| 蓝牙 | `self.bluetooth.set_discoverable` / `scan` | 可发现、扫描 |
| 蓝牙 | `self.bluetooth.disconnect` | 断开连接 |
| 蓝牙 | `self.bluetooth.pair` / `unpair` *(user-only)* | 配对/解除配对 |
| WiFi | `self.wifi.get_status` | 连接状态/SSID/IP/配网热点 |
| 定时 | `self.timer.set_timer` | 倒计时（"X 分钟后提醒我"） |
| 定时 | `self.timer.set_alarm` | 闹钟 "HH:MM"，可 `daily` 每天重复 |
| 定时 | `self.timer.list` / `cancel` / `cancel_all` | 查询/取消 |
| 会话 | `self.session.end` | 结束会话（用户说再见） |
| 会话 | `self.session.stop_speaking` | 打断播报（"别说了/停一下"） |
| 校准 | `self.aec.calibrate` *(user-only)* | AEC 回声延迟校准 |

### 音乐工具

| 工具 | 说明 |
|------|------|
| `self.music.play(url[, title, artist])` | 播放 mp3 URL（HTTP 拉流，minimp3 解码）；**同步打开流**，失败向服务器返回错误。`title`/`artist` 为可选元信息，状态页用于显示歌名/歌手 |
| `self.music.play(urls[, titles, artists])` | `url` 传 **URL 数组**时按列表顺序自动续播：一首播完立即打开下一首；打不开的条目跳过；整张列表播完才发一次 `music.finished`。`titles`/`artists` 与 `urls` 顺序一一对应 |
| `self.music.pause` / `self.music.resume` | 暂停 / 继续 |
| `self.music.stop` | 停止并清空缓冲（同时清空播放列表） |
| `self.music.get_status` | 返回 state/url/title/artist/position_ms/index/total（index 为当前曲目在列表中的下标，从 0 开始；position_ms 为当前曲目的估算播放进度） |

`title`/`artist` 也可以传字符串或字符串数组（与 `url` 同形），缺省或为空时状态页只显示
“播放中”/“已暂停”，不会回退到 URL 文件名（缓存 URL 是 percent-encoded，直接显示会乱码）。

播放列表示例（带元信息）：

```json
{"type":"mcp","payload":{
  "jsonrpc":"2.0","id":10,"method":"tools/call",
  "params":{"name":"self.music.play","arguments":{
    "url":["https://example.com/01.mp3","https://example.com/02.mp3","https://example.com/03.mp3"],
    "title":["晴天","十年","稻香"],
    "artist":["周杰伦","陈奕迅","周杰伦"]
  }}
}}
```

特性：
- **TTS/音乐互斥**（R1 单扬声器）：`tts:start` 暂停正在播放的音乐，`tts:stop` 恢复。
  若 `self.music.play` 在 TTS 播放期间到达（服务器先发 TTS、随后发音乐指令），设备会先打开
  音频流但**保持静音等待**，直到 `tts:stop`（TTS 队列已 flush）才真正开始播放并进入 `kMusic`；
  不会中断/截断 TTS，也不会让两者重叠。播放被中断或会话结束时，等待中的音乐会直接取消。
- **音乐是会话内状态**：`self.music.play` 结束当前聆听进入 `kMusic`；单曲/整张播放列表**自然播完**后发一次
  `music.finished` 并回到 `kListening` 等待服务器（列表中间的曲目切换不发）；`self.music.stop/pause` 同样回 `kListening`
- **音乐期唤醒（临时打断）**：音乐播放时说「你好小智」→ 暂停当前歌进入聆听（记 `music_suspended_`）；
  若 **5s 无说话**（本地 Silero VAD 判决，见下）则自动结束会话、**无条件恢复被打断的歌**
  （`kMusicInterruptSilenceMs`，不依赖服务器 TTS 规则）；若 5s 内说话则走正常连续会话流程。
  **前置条件 `use_aec:true`**：AEC 把音乐回声从麦克风消掉，唤醒词 KWS 才能保持 VAD 门控
  （音乐期低 CPU）。AEC 关闭时设备在音乐期对 KWS **无条件喂帧**保证能唤醒，代价是音乐期
  CPU 明显升高（见「唤醒词 KWS CPU 优化」）。5s 静音检测在聆听态运行本地 VAD（音乐已暂停，
  麦克风干净，与 AEC 无关）。
- **音量统一控制**：播放器不做内部音量缩放，音量统一由 `self.audio_speaker.*` 工具控制
  （APK → Android 系统音量 AudioManager MUSIC 流；CLI/host → AudioIO 软件音量），
  作用于 TTS/音乐等所有播放通路
- **依赖注入**：MCP 工具通过 `IMediaPlayer` 接口访问播放器，MCP 模块不触碰核心实现
- **R1 播放健壮性**：曾误判为 R1 OpenSL 驱动"停拉"，实为**代码 bug + 服务器断连**的组合——
  ① 服务器在无语音 ~120-180s 后主动关闭会话连接（`close_connection_no_voice_time`）；
  ② 设备断连处理器 `OnDisconnected` 调 `FlushPlayback()`，而 **`FlushPlayback` 清空缓冲后没有
  `notify play_cv_`**，导致阻塞在 `PushPcm` 的输出线程永久卡死 → 环形缓冲满 → 解码卡 → 表现为
  "播放中途断掉"。已修复：`FlushPlayback` 加 `play_cv_.notify_all()`；`OnDisconnected` 在音乐播放
  时不再 flush（音乐是本地播放，断连不打断）。**根治**：设备在 `kMusic` 每 60s 发 `music.playing`
  心跳，服务器端需在收到设备 MCP 方法时刷新 `last_activity_time`，避免无语音超时触发。

依赖：minimp3（单头文件 `third_party/minimp3/minimp3.h`，无编译依赖）。

### 状态机与连续会话

`src/app.*` 状态机（对齐 xiaozhi-esp32 + 服务器驱动）。**`kIdle` 表示「已连接、未唤醒」**；
设备未连上服务器（启动、断线重连中）时处于 **`kNotConnected`**（无独立的「连接中」瞬时状态）：

```
kNotConnected ⇄ kIdle              （连接建立 → 已连接空闲；断线 → 未连接）
kIdle ⇄ kListening ⇄ kSpeaking     （唤醒 → 连续会话，多轮对话）
               ⇄ kMusic             （音乐是会话内的一个状态）
        → kPrompting → kListening   （唤醒提示音播放中，播完才发 listen:start）
```

- **事件驱动（对齐 xiaozhi-esp32）**：状态转移由**带合法性校验的状态机**（`src/state_machine.*`，
  非法转移打警告并拒绝，不静默改状态）管理，且**全部发生在事件循环线程**上。跨线程来源
  （唤醒词/采集线程、媒体 decode 线程自然播完、键盘空格、提示音线程播完）只往事件队列 Post
  事件，回调绝不直接改状态；MCP/协议回调本来就在事件循环线程，内联处理（保持 TTS/音乐互斥的
  同步顺序）。音乐/会话标志（`session_active_`/`session_had_tts_`/`music_suspended_`/
  `music_paused_by_tts_`）因此归事件循环线程独占，无需原子。采集线程仍可原子读当前状态做
  上传/唤醒词门控。

- **唤醒（打断）规则**：唤醒词在 `kIdle`/`kSpeaking`/`kMusic` 生效（`kListening` 麦克风已直连
  服务器），按状态分派——
  - `kIdle`/`kMusic`：进入 `kPrompting` 播「在的」提示音（音乐先暂停并记
    `music_suspended_`），播完发 `listen:start`；
  - `kSpeaking`：连续对话场景，直接 `abort_speaking` + 清播放缓冲重新聆听，**无本地提示音**。
  - `kNotConnected`：播「网络未连接」提示音作**反馈**，唤醒词被消耗、不开始会话（没有服务器
    连接无从开始；联网后需再次唤醒）。
  提示音播放期间（`kPrompting`）麦克风不上传，避免服务器把提示音当用户语音。

- **会话**：唤醒（或空格）→ `listen:start realtime` 连续流式会话。`tts:stop` **回到 kListening
  继续对话**，但默认只在**追问窗口**（`followup_window_ms`，默认 8 s）内继续聆听；窗口内没人
  说话就本地结束会话（发 `listen:stop`）回到 idle。首轮唤醒后同样有 `first_turn_window_ms`
  （默认 10 s）等待用户开口。会话结束由以下任一条件触发：
  1. 服务器调用 MCP **`self.session.end`**（用户说再见/拜拜）；
  2. **追问/首轮窗口超时**（默认 8 s / 10 s，`continuous_mode=always` 时关闭）；
  3. **本地会话空闲超时** `session_idle_timeout_s`（默认 8 s，兜底）；
  4. **120 s 无服务器数据**（对齐 ESP32 `Protocol::IsTimeout`；仅 kListening/kSpeaking 生效，
     kMusic 播放中不触发）；
  5. 断线。
- **播报停滞保护**：服务器发 `tts:start` 后若 **20 s 无任何服务器数据**（TTS 音频/消息），判定
  服务器挂死（如音乐搜索流程卡住），直接结束会话回 idle（唤醒打断的音乐一并恢复），不再死等
  120 s 超时。正常 TTS 音频连续下发，不会触发。
- **音乐规则**：唤醒打断正在播的音乐（暂停并记 `music_suspended_`）；会话结束时若**没有 TTS**
  （假唤醒/静默）则恢复音乐，否则保持暂停（"有 TTS 则停止播放"）。会话中 `self.music.play` 播放的新歌
  由服务器 MCP 管理。
- 已移除 `--vad-trigger` / `--always-stream`（原为调试用的非连续模式，统一为唤醒 → 连续会话）。

### 连续对话与上行门控

旧的连续对话实现是"唤醒后麦克风一直上传，直到服务器结束会话或 120 s 超时"。在电视、旁人聊天
或持续噪声环境下，服务器 ASR 很容易把这些声音识别成指令，再触发 MCP 动作（"瞎搞"）。默认
`continuous_mode=followup` 把它改成**按轮次开门**：

```text
Idle（只跑唤醒词）
  │ 唤醒词 / OK 键
  ▼
首轮窗口 first_turn_window_ms（默认 10 s）
  │ 本地 VAD 确认持续人声
  ▼
上行门控打开：预滚 + 本轮音频 → 服务器 ASR/LLM → TTS
  │ tts:stop
  ▼
追问窗口 followup_window_ms（默认 8 s）
  ├─ 本地 VAD 确认人声 → 下一轮，无需再唤醒
  └─ 窗口内无人说话 → listen:stop → Idle
```

上行门控由 `src/uplink_gate.h` 实现：

- **闭合**：只上传数字静音（时间轴连续，服务器 VAD 不会跳变），本地 VAD 继续检测。
- **打开**：连续/累计检测到 `uplink_open_ms`（默认 300 ms）语音后打开，先补传
  `uplink_preroll_ms`（默认 500 ms）的预滚，避免 VAD 延迟吃掉第一个字。
- **整轮放行**：打开后不再逐帧切断，直到 `tts:start` / 会话结束 / `uplink_max_turn_ms`
  （默认 15 s）安全阀，避免用户句中停顿被切碎。
- **尾音保护**：`tts:stop` 后重置 VAD 和门控，并沿用 `tx_resume_guard_ms` 屏蔽扬声器尾音。

配置（Web 配置页 / JSON 均可）：

| 配置项 | 默认值 | 说明 |
|---|---:|---|
| `continuous_mode` | `followup` | `followup`=追问窗口；`always`=一直上传（配合 `session_idle_timeout_s=0` 才是完整旧行为） |
| `first_turn_window_ms` | `10000` | 唤醒后等待首句的时间 |
| `followup_window_ms` | `8000` | 回答结束后等待下一句的时间 |
| `uplink_vad_gate` | `true` | 聆听时是否由本地 VAD 门控上行 |
| `uplink_open_ms` | `300` | 持续语音多久才打开上行 |
| `uplink_preroll_ms` | `500` | 打开前补传的音频 |
| `uplink_max_turn_ms` | `15000` | 单轮最长上传安全阀 |
| `session_idle_timeout_s` | `8` | 会话空闲兜底结束时间（0=关闭） |

调参建议：误触发多 → 调大 `uplink_open_ms` / `vad_threshold`，或缩短
`followup_window_ms`；说话开头被吃掉 → 调大 `uplink_preroll_ms`；觉得不够连续 →
调大 `followup_window_ms`（或临时切 `always` 对比）。状态页的「连续对话」一栏会显示
门控是否打开以及追问窗口剩余秒数。

> 注意：本地 VAD 只能判断"有没有人声"，不能判断"是不是在跟小智说话"。追问窗口内如果
> 电视/旁人恰好说了话，仍可能被服务器 ASR 识别；窗口越短、`uplink_open_ms` 越大，误触发
> 越少，但连续对话的等待时间也越短。这是当前方案的固有权衡。

### MCP 扩展（会话控制 / 音乐通知）

服务器与设备之间新增两个 MCP 端点，用于「会话结束」和「音乐播完」的协作。**需要服务器配合实现**。

**1. `self.session.end`（服务器 → 设备工具）**

用户明确说再见/拜拜时，服务器调用该工具结束对话会话，设备回到待机（并按音乐规则决定是否恢复
被打断的音乐）。若用户在助手播报中说"别说了/停一下"，服务器可调用 `self.session.stop_speaking`
打断当前播报并回到聆听（不结束会话）。调用格式（走标准 `tools/call`）：

```json
{"type":"mcp","payload":{
  "jsonrpc":"2.0","method":"tools/call","id":1,
  "params":{"name":"self.session.end","arguments":{}}
}}
```

设备返回：

```json
{"type":"mcp","payload":{
  "jsonrpc":"2.0","id":1,
  "result":{"content":[{"type":"text","text":"ok"}],"isError":false}
}}
```

> 服务器也可以不调用该工具：默认 `followup` 模式下设备在追问窗口内没人说话就会本地结束会话；
> **120 s 无服务器数据**只是最终兜底（见上节）。

**2. `music.finished`（设备 → 服务器通知）**

歌曲**自然播完**时设备主动通知服务器，由服务器决定：继续对话（发 TTS），或再发
`self.music.play` 播放下一批歌曲，或无动作（保持，随后 120 s 超时收尾）：

```json
{"type":"mcp","payload":{
  "jsonrpc":"2.0","method":"music.finished",
  "params":{"url":"<最后一首的 mp3 url>"}
}}
```

> 播放列表（`self.music.play` 传数组）由设备端自动续播，**中间曲目结束不发**
> `music.finished`，整张列表播完后只发一次，`url` 为最后一首。服务器不要再为列表中的
> 每一首重复下发 `self.music.play`。

服务器若希望设备端报错更及时：`self.music.play` 打开流失败时，设备在 `tools/call` 的结果里返回
`{"isError":true,"content":[...]}`，服务器可据此回复用户「播放失败」。

**3. `music.playing`（设备 → 服务器心跳）**

音乐播放期间设备每 **60 s** 发一次，告诉服务器"正在播放音乐"。目的：**避免服务器的无语音会话
超时（`close_connection_no_voice_time`，默认 120+60 s）在歌曲播放中断开连接**。

```json
{"type":"mcp","payload":{
  "jsonrpc":"2.0","method":"music.playing",
  "params":{"state":"playing","url":"<mp3 url>"}
}}
```

> **服务器必须配合**：在收到设备发来的 MCP `method`（含 `music.playing`、`music.finished`）时刷新
> `conn.last_activity_time = time.time() * 1000`，否则无语音超时仍会触发断连（设备侧已加保险：
> 断连时不再打断正在播放的音乐，但会话仍会重置）。

### 定时器 / 闹钟工具（self.timer.*）

设备本地定时器（不依赖服务器，离线也能响铃）：

| 工具 | 说明 |
|------|------|
| `self.timer.set_timer(duration_s, label?)` | 倒计时，用于"X 分钟后提醒我" |
| `self.timer.set_alarm(time, daily?, label?)` | 闹钟，`time` 为 24 小时制 `"HH:MM"`，取下一次到来时刻；`daily=true` 每天重复 |
| `self.timer.list` | 列出所有定时器/闹钟（含 `remaining_s`） |
| `self.timer.cancel(id)` / `self.timer.cancel_all` | 取消 |

要点：

- **持久化**：写入 `config.json` 的 `timers` 数组（绝对触发时刻），重启不丢。一次性且已过期的在
  启动时丢弃，`daily` 的自动滚动到下一次。
- **触发**：事件循环轮询到期（`TimerScheduler::PopDue`）→ 暂停正在播放的音乐（响铃后恢复）→
  播放 `prompt_dir/alarm.wav`（缺失时回退 `wake.wav`），并向服务器发
  `notifications/timer`（`{"id","type","daily","label"}`），由服务器决定是否让助手播报。
  若响铃时助手正在播报，先 `abort_speaking` 再响。
- **提示音**：`prompts/alarm.wav`（16k 单声道三声双音提示）。

### 音乐播放音质（R1 真机解决过程，2026-08-04）

R1 音乐播放最初音质差（杂音/吱吱声/快进）。逐层排查后最终方案：

1. **解码器换 minimp3**：libmad 解码会在 16-22 kHz 产生约 50 dB 的伪噪声（ffmpeg 参考无此
   噪声），在 R1 全频功放上可闻。minimp3 解码与 ffmpeg 逐位一致（样本级误差 -82 dB），干净。
2. **音乐 44.1 kHz 原生（零重采样）**：R1 的 AudioFlinger/HAL 固定 48 kHz 硬件时钟，OpenSL ES
   打开 44.1 kHz 流时由 HAL 自动重采样，音高/速度正确（实测 1 kHz 正弦播后仍 1 kHz）。所以
   `playback_rate=44100`，MP3 解码后直接以原生 44.1k 送入设备，**不经过软件重采样**。
3. **TTS 16 kHz → 44.1 kHz 软件重采样**：曾尝试 TTS 也用 16 kHz 原生（双 OpenSL 播放器），
   但 R1 同时跑两个不同采样率的 OpenSL 播放器会导致其中一个变速/变调（实测确认），故回退为
   单播放器 @44.1 kHz：音乐走 `PlayDeviceRate()` 原生直通，TTS 走 `Play()` 软件重采样到 44.1k。
4. **设备节奏驱动（修快进）**：播放器不再用 `sleep` 软件定时（双时钟漂移会让缓冲队列过满、
   丢弃音频 = 快进），改为 `PlayDeviceRate()`/`Play()` 在队列满时**阻塞**等待设备消费，由设备
   时钟驱动节奏。实测 25 秒播放写入 25.15 秒音频（ratio 1.006）。

音乐通路：mp3 URL → HTTP 拉流 → minimp3 解码 → 44.1k 原生 → OpenSL 44.1k → HAL → AK7755。

### 音量工具

| 工具 | 说明 |
|------|------|
| `self.audio_speaker.set_volume(volume)` | 设置播放音量（0-100） |
| `self.audio_speaker.get_volume` | 查询当前播放音量（0-100）与静音状态 |
| `self.audio_speaker.adjust_volume(delta)` | 相对增减（-100..100，用于"大声一点/小声一点"） |
| `self.audio_speaker.set_mute(muted)` / `get_mute` | 静音/取消静音（记住静音前音量，设为非零音量自动解除静音） |

通过注入的 `IVolumeController`（Android APK → `AudioManager` 系统音量）或 `AudioIO` 软件音量
（CLI/host 回退）接口控制**播放音量**，与 web 状态页音量滑块、物理音量键是同一份音量。APK 下
调节的是 Android 系统 MUSIC 流音量（0-100%），状态页滑块即真实扬声器音量；此时设备内部软件
音量固定为 100%（避免双重衰减），系统音量变化也会被 `self.audio_speaker.get_volume` 如实返回。`--no-audio`
无音频设备时返回当前设定值不落盘。依赖注入与 `IMediaPlayer` 一致，MCP 模块不触碰核心实现。
实现：`src/volume.{h,cc}` 接口 + 工厂，`src/volume_jni.cc`（APK JNI → Java `VolumeBridge.java` ->
`AudioManager`），`src/volume_stub.cc`（CLI/host）；`VolumeBridge` 在 `XzService` 启动时
`init()`（与 `WifiBridge`/`BluetoothBridge` 同模式）。

### 蓝牙工具（self.bluetooth.*）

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
| `self.bluetooth.get_status` | 蓝牙适配器状态、已配对/已连接设备（JSON） |
| `self.bluetooth.set_enabled(enabled)` | 开启 / 关闭蓝牙 |
| `self.bluetooth.set_discoverable(seconds)` | 进入可发现状态（供手机配对；0=不限时） |
| `self.bluetooth.scan(timeout_ms)` | 扫描附近蓝牙设备 |
| `self.bluetooth.disconnect(mac)` | 断开连接 |
| `self.bluetooth.pair(mac)` *(user-only)* | 与指定 MAC 配对 |
| `self.bluetooth.unpair(mac)` *(user-only)* | 解除配对 |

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
  `self.bluetooth.set_discoverable` 停止扫描，不要同时 `self.bluetooth.scan`。

真机验证（斐讯 R1，Realtek RTL8723BS，`bluetooth_rtk.default.so`）：

1. R1 的 shell 无法启用蓝牙，但 App 调用 `enable()` 后 bluedroid 正常启动（`TURNING_ON`→`ON`）。
2. 发现/扫描正常（能扫到附近的 midea 等设备）。
3. **手机成功配对 R1** 并通过 A2DP sink 播放音乐，R1 扬声器出声；重启后配对记录保留、手机
   自动重连（`A2dpSinkStateMachine: Connected` + `AudioTrack` 44100Hz 播放）。
4. JNI 桥端到端可用：引擎启动日志打印
   `[bt] controller ready: {"available":true,"enabled":true,"name":"小智R1",...}`。

## 灯光（呼吸灯）

用 R1 的 `multi_leds0` 多色 LED 把设备状态直观展示出来（**软件驱动呼吸**，驱动文件只渲染静态色）：

| 场景 | 颜色 | 亮度 | 呼吸 |
|------|------|------|------|
| 未连接 `kNotConnected` | 红 `FF4D4D` | 固定 40% | 呼吸 |
| 待机 `kIdle` | 暖橙 `FFB878` | 固定 **5%**（夜间友好，避免蓝色光污染） | 慢呼吸 |
| 聆听 `kListening` | 绿 `00FF66` | **跟随 mic 电平** | 呼吸 |
| 播报 `kSpeaking` | 青 `00D5FF` | **跟随 TTS 播放电平** | 呼吸 |
| 音乐 `kMusic` | 紫 `B24BFF` | **跟随音乐播放电平** | 呼吸 |
| 唤醒提示 `kPrompting` | 白 `FFFFFF` | 固定中亮（70% 峰值） | 快呼吸 |

- **呼吸实现**：`src/mcp/led.*` 的 `SysfsLedController` 用一个专用线程按 30fps 写
  `7fff RRGGBB`（RGB 数值即亮度，实测平滑渐变）。电平做**攻击快/释放慢**平滑，静音时保持
  最暗可见（5-8%）不灭。
- **电平来源**：聆听→`vad_.level()`（采集线程）；播报→TTS 解码 PCM RMS；音乐→
  `IMediaPlayer::SetLevelObserver` 回调。三路都只喂给对应场景，互不覆盖。
- **状态联动**：挂在 `App::SetState()` 单一入口，设备状态切换即换灯色。
- **总开关与手动控制**：网页 `/api/led`（`enabled=0/1`、选色/亮度）和 MCP
  `self.led.set_enabled` / `self.led.get_status` / `self.led.set_color` /
  `self.led.set_brightness` / `self.led.set_mode`（auto/manual/off）。手动模式与网页共享同一
  份状态，`mode=auto` 恢复状态联动。
- **网页**：状态页「灯光」区块——总开关、自动/关灯按钮、取色器 + 亮度滑块；`GET /api/led`
  返回 `{available, enabled, mode, scene, color, brightness}`。

### SELinux 与 led_driver（APK 场景）

`led_color` 虽为 0666，但 **SELinux Enforcing 下 `untrusted_app` 域无法写 sysfs**
（`avc: denied { write } ... tcontext=u:object_r:sysfs:s0`）。CLI（shell 域）可直接写，无需处理；
APK 则通过一个 **root 守护进程 `led_driver`**（`tools/led_driver/led_driver.c`）代写：

- `led_driver` 以 root（magisk su）运行，监听 **127.0.0.1:17482**（仅 loopback），把收到的
  `7fff RRGGBB\n` 行写入 sysfs。`led.cc` 直写失败（EACCES）时自动回退到该 socket，**app 自身
  不需要 root、不需要改 SELinux**（已验证 untrusted_app 可连该 loopback socket）。
- 构建：`scripts/build_android.sh` 会一并产出 `build-android/led_driver`。
- 部署：`scripts/deploy_led_driver.sh`（push + su 启动 + 安装 magisk `service.d` 开机自启）。

```sh
ADB=/home/neo/git/xiaozhi/platform-tools/adb R1_IP=192.168.9.237:5555 ./scripts/deploy_led_driver.sh
```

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
再用 root 安装。**升级时优先用 root 覆盖安装，保留配置**：

```sh
# 释放内存（R1 上有小爱AI等预装应用占用大量内存）
adb shell "su -c 'pm disable com.xiaomi.xiaoailite'"   # 卸载小爱AI

# 推送 APK
adb push android/out/xiaozhi.apk /data/local/tmp/xz/

# 推荐：先停进程，再 root 覆盖安装（保留 config.json / 模型等应用数据）
adb shell "su -c 'am force-stop com.xiaozhi.cli'"
adb shell "su -c 'pm install -r /data/local/tmp/xz/xiaozhi.apk'"
adb shell "am start -n com.xiaozhi.cli/.MainActivity"

# 若覆盖安装因内存不足失败，再卸载重装（会清空应用数据，先备份 config.json）：
adb shell "su -c 'cp /data/data/com.xiaozhi.cli/files/config.json /data/local/tmp/xz/config.json.backup'"
adb shell "su -c 'pm uninstall com.xiaozhi.cli'"
adb shell "su -c 'pm install /data/local/tmp/xz/xiaozhi.apk'"
adb shell "am start -n com.xiaozhi.cli/.MainActivity"
```

> 注意：`pm install`/`pm uninstall` 都必须用 `su -c` 以 root 执行 —— R1 固件对
> shell 用户的 `pm` 做了拦截（`create_subproc not support`），会导致 adb 连接断开；
> 普通的 `adb install -r` 也常卡在 "waiting for device"，改用
> `su -c 'pm install -r'` 可覆盖安装并保留配置（2026-10-26 实测）。

> **无需修改 SELinux / root 权限**：APK 和 CLI 都用 OpenSL ES（正常 App 音频通路，走系统
> HAL），在默认 Enforcing 下即可访问扬声器和麦克风。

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
`ws://192.168.9.100:8001/xiaozhi/v1/`）、`wake_word`（默认"天猫精灵"，如
"天猫精灵,小爱同学"）、`playback_rate: 44100`
（音乐 44.1 kHz 原生）。`input_device`/`output_device` 已被 OpenSL ES 忽略（走系统 HAL），
配置里可不填。

> 模型路径不放在 config.json 里：APK 自动使用包内默认路径
> （`<files>/models/kws-zipformer-wenetspeech-3.3M-MNN` 与
> `<files>/models/silero_vad.mnn`），web 配置页不显示也不允许修改；CLI 用 `-m`/`--vad-model`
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
| `audio/wake_words/custom_wake_word.*` | `src/wake_word_mnn.*` + `src/kws_mnn/`   |
| `boards/common` I2S 驱动       | `src/audio_io_opensl.*`（OpenSL ES，走系统 HAL） |

## 回声抑制说明

R1 扬声器音量较大，必须做回声抑制否则设备会听到自己播放的声音。本实现：

1. **本地 AEC**: 播放 PCM 喂给 AEC3 的 render 通道（远场参考），麦克风信号先经
   `ProcessCapture` 去回声，**再喂给 VAD / 唤醒词 KWS**（与 ESP32 AFE 的 AEC→VAD 顺序一致），
   最后在聆听态编码上传（`use_aec`）。因此 TTS 播放时 VAD/电平反映的是消回声后的输入。
   除 TTS 外，**音乐播放也喂 AEC render 参考**（`MediaPlayer` 在输出点把 44.1k PCM 重采样到
   16k 后送进 render 队列，避开 media player 环形缓冲的可变延迟）——这样音乐回声被消掉，
   音乐期唤醒词检测才能工作，同时唤醒词 KWS 保持 VAD 门控省 CPU。注意：音乐的 render 参考
   走同一 `aec_render_delay_ms` 对齐，若真机对齐不佳（唤醒仍失败）可退化为无条件喂 KWS。
2. **自播抑制**: 设备自己播放 TTS（`kSpeaking`）时，状态页不上报 `vad_speaking`（设备知道自己
   在说话，麦克风听到的是自己）；麦克风电平表仍显示真实输入。
3. **服务端 AEC**: `protocol_version=2` 时每个上行音频帧携带**正在播放的下行 TTS 帧的服务端
   时间戳**（`PopUplinkTimestamp()`，与 xiaozhi-esp32 的 timestamp 队列一致），服务器据此对齐
   回声参考做二次 AEC。hello 中的 `features.aec` 只在**设备端 AEC 未运行**时声明（
   `use_aec=false` 且后端未做 AEC），与上游「设备 AEC / 服务端 AEC 二选一」的语义一致——
   避免服务端在设备已消回声时再叠一层（此前硬编码 `true`）。
4. **播报尾巴抑制**: `tts:stop` / 唤醒打断时，扬声器已被切断，但采集回调里还排着「当时扬声器
   还在响」时录到的采样（OpenSL 播放缓冲 + HAL + AudioFlinger 输入延迟）。这段时间
   （`tx_resume_guard_ms`，默认 400ms）内**不上行麦克风**，避免服务器把设备的尾音当成用户说话。
   期间 VAD/电平照常运行；**设备端 AEC 生效时（`use_aec` 或后端已消回声）跳过该保护**（尾巴本
   就被消掉，避免多余地吞掉用户下一个字）；设为 0 关闭。不同采集后端延迟不同（`uni4mic` 比
   AudioFlinger 短），尾巴仍漏就调大，回复后第一个字被吃掉就调小。

### OpenSL 通路重新校准（2026-08 实测）

早期 AEC 参数通过 ALSA 直连 `/dev/snd` 测试得到；切换到 OpenSL ES（走 Android HAL）后，发现
**AEC 会导致麦克风录音断断续续**。逐项排查后修复：

1. **线程竞争（主因）**：WebRTC APM 不是线程安全的。原实现 `ProcessRender`（轮询线程）与
   `ProcessCapture`（采集线程）并发调用同一 APM，内部状态（延迟估计/自适应滤波）被并发破坏，
   输出断断续续。修复：**渲染参考移到采集线程喂**，渲染/采集在单线程串行执行。
2. **回声路径延迟**：OpenSL 播放管线有大量缓冲（TTS 缓冲 + OpenSL 队列 + HAL 延迟），解码时喂
   的渲染参考比真实回声早约数百毫秒，AEC3 无法对齐。修复：新增 `aec_render_delay_ms` 延迟缓冲，
   渲染参考先缓存 `delay` ms 再从采集线程喂给 AEC，使参考与麦克风中的回波对齐。
   - 实测（播放周期测试音 + 麦克风互相关，见下）：R1 回声路径延迟约 **670ms**（各音量 610-704ms
     稳定）。`TTS 播放缓冲从 32 帧减到 6 帧`，让延迟更小更稳定。
3. **参考电平匹配**：播放按软件音量缩放（默认 50%），但渲染参考用满幅信号，回声路径增益相差
   ~14dB。修复：**渲染参考按当前播放音量缩放**（APK 下即 Android 系统音量），与真实回波电平
   匹配，AEC 建模更准、少压制人声。
4. **一键校准**：不同设备 OpenSL/HAL 延迟不同，换设备需重测。内置 `AecCalibrator`
   （`src/aec_calib.cc`）播放周期测试音、折叠采集信号互相关求延迟，通过：
   - **MCP 工具** `self.aec.calibrate`
   - **HTTP** 状态页「重新校准」按钮 / `POST /api/aec/calibrate`
   校准结果自动写回 `aec_render_delay_ms` 并持久化（`config.json`）。

> 空闲 CPU 影响：AEC 现在每个采集帧都运行，空闲 CPU 由 ~8-10% 升到 ~12%（A7 上可接受）。

## 麦克风增益校准

R1 4 麦阵列经 OpenSL 采集的信号极低（原始峰值约 **-28dBFS**，正常语音应接近满幅），服务器 ASR
在此电平下识别出的是乱码/短词。修复：软件固定增益 `mic_gain`（R1 实测 **+10dB**，峰值抬到
约 -18dBFS），加在**原始采集上、AEC 之前**（先饱和放大，再喂 AEC/VAD/编码——AEC 关闭时上传
信号也保持满幅）。

- 尝试过 WebRTC AGC 的 `compression_gain_db`，实测在该版本（webrtc-audio-processing v1.3）**不生效**，
  故用确定性软件增益。
- 配置项：`mic_gain`（dB，**默认 6**）；CLI 参数 `--mic-gain <db>`；网页配置页可调。
  `uni4mic` 后端建议 6（0 最干净但人声偏小，+12 会削顶）；`opensl` 后端按原始麦电平加到 +12~+18。
- 增益位置：`AudioCaptureHandler` 中原始 PCM 先放大再进 AEC（`src/app.cc`）。
- **与 VAD 门控的关系**：mic_gain 太低会直接导致唤醒词失效——VAD 门控只在 `speaking()`
  为真时喂唤醒词 KWS，信号太弱时 VAD 判不出「有人说话」，KWS 被饿死。检查顺序：
  状态页看 `mic_level`（人声 ~70-80% 合适）和 `vad_speaking`（说话时应变 true）、
  `/api/status` 看 `mic_gain`/`vad_threshold` 实际生效值。
- 验证：开增益前 ASR 为乱码；+18dB 后可完整识别。增益过大（如 +24dB）会把背景噪声/扬声器
  残响一起放大，反而降低 ASR 准确率，建议用 WAV dump 调到语音峰值约 -12~-18dBFS。

## AEC 校准工具（独立 APK）

换设备/调扬声器后需要重新校准回声延迟，除内置的一键校准外，`tools/aec_calib/` 提供独立校准 APK：
播放 2s 周期的噪声脉冲（100ms），录制麦克风原始信号，折叠多周期后与脉冲模板互相关，得到回声
路径延迟。在 20/40/60/80/100% 音量下分别测量并输出 logcat（tag `AecCalib`）：

```sh
export JAVA_HOME=<jdk11> ANDROID_NDK=/path/to/ndk ANDROID_BUILD_TOOLS=/path/build-tools \
  ANDROID_PLATFORM_JAR=/path/android.jar
tools/aec_calib/build.sh -a $ANDROID_NDK -b $ANDROID_BUILD_TOOLS -j $ANDROID_PLATFORM_JAR
# 安装后 am start，logcat -s AecCalib 查看结果
```

实测结果：音量 20/40/60/80/100% → 延迟 704/696/644/678/610ms，回声电平随音量线性变化。

## 已知限制

- 唤醒词 KWS 使用 MNN 模型（`models/kws-zipformer-wenetspeech-3.3M-MNN`，sherpa-onnx
  wenetspeech 3.3M 的 MNN 转换），`models/` 下按 `encoder-*`/`decoder-*`/`joiner-*` 前缀匹配
  `.mnn`。神经 VAD 也移植到 MNN（`models/silero_vad.mnn`，`src/vad_mnn/`）；
  已无 sherpa-onnx/onnxruntime 依赖，`XZ_USE_MNN_KWS=OFF` 构建为无唤醒词（VAD/按键触发），
  `XZ_USE_MNN_VAD=OFF` 回退能量 VAD。
- 自定义中文唤醒词依赖内置的小型拼音映射表；未收录的字会被跳过（回退到内置词「你好小智」）。
  已覆盖的唤醒词：天猫精灵、小爱同学、你好小智；默认值写在配置里（`config.json`），
  多个词用逗号分隔。
- 音频统一走 OpenSL ES（真机验证通过：SELinux Enforcing 下扬声器/麦克风正常），无 ALSA 通路。
- `aec_render_delay_ms`（回声路径延迟）和 `mic_gain`（麦克风增益）与具体设备相关：R1 实测
  670ms / +18dB，换设备后可用内置校准（`self.aec.calibrate` 或状态页按钮）重新测量延迟；增益需按
  WAV dump 电平手工调整（太小唤醒词 VAD 门控会饿死 KWS，建议人声峰值 -12~-18dBFS）。
  `tx_resume_guard_ms`（播报尾巴抑制窗口，默认 400ms，`--tx-guard`）同理与采集后端相关。
- **AEC 默认关闭**（`use_aec:false`）。开启本地 AEC3 时注意：近端人声可能被过度压制导致 ASR
  漏识别，且 AEC 会占用额外 CPU（空闲 ~12%）；R1 上的回声主要靠**自播抑制**（`kSpeaking` 时
  不上报 VAD）+ 服务端 AEC 兜底。
- 音乐播放采样率固定 44.1 kHz（`playback_rate=44100`），MP3 44.1k 原生播放；R1 不支持同时跑
  两个不同采样率的 OpenSL 播放器，故 TTS 16k 需软件重采样到 44.1k。
