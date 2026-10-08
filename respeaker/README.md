# xiaozhi-cli on Seeed ReSpeaker Core v2

把 `xiaozhi-cli` 移植到 Seeed ReSpeaker Core v2（RK3229，四核 Cortex-A7，
1GB RAM，Debian 9 armv7）的方案与使用说明。核心是**复用板上 librespeaker
SDK 的 6 麦阵列能力**（Alango VEP：AEC 回声消除 + BF 波束成形 + NR 降噪），
由 SDK 从 8 通道原始采集里完成处理，xiaozhi 只消费处理后的单通道干净人声；
唤醒词用 **sherpa-onnx**，为了绕开板子的老 glibc 而跑在一个**全静态 helper 进程**里。

> 目标板：`192.168.9.101`（用户 `neo`，SSH 免密）。系统：Debian 9
> (stretch)，glibc 2.24，内核 `4.4.138-respeaker-r0`，见 `/etc/issue.net`。

## 1. 音频链路（采集）

```
 ac108 8ch @48k (hw:0,0; ch0-5=6 麦, ch6/7=硬件回采 loopback)
        │
        ▼
 PulseCollectorNode(Create_48Kto16K, "alsa_input.platform-sound_0.seeed-8ch")
        │  8ch @16k
        ▼
 VepAecBeamformingNode(CIRCULAR_6MIC_7BEAM, single-beam, ref=6)
        │  3ch @16k = [beam, reference, vep-scores]（去交织）
        ▼
 SelectorNode([0]) ──► 单通道 16k 干净波束 ──► 上行 / 唤醒 KWS
```

- **AEC 用硬件回采参考**：VEP 的参考通道取原始采集的 `ch6`（ReSpeaker Core v2
  的硬件 loopback，回采扬声器输出）。因此回声消除不依赖软件喂 render 参考，
  也不需要校准 `aec_render_delay_ms`。
- **不用 WebRTC APM**：AEC/NS/BF 全在设备端由 VEP 完成，固件以
  `XZ_USE_WEBRTC_APM=OFF` 编译（链接 `src/aec_stub.cc`），
  `config.json` 里 `use_aec=false, use_ns=false`。
- **播放走 ALSA `default`**：该镜像上 `default` 即 PulseAudio 插件；PulseAudio
  同时被 SDK 的 `PulseCollectorNode` 依赖，所以运行时**必须**保持 PulseAudio
  在跑（默认镜像已自动运行）。

## 2. 唤醒词（sherpa-onnx，静态 helper + socketpair）

板子 glibc 2.24，而上游 sherpa-onnx 的 arm 产物要求 glibc ≥2.27（新版 API 还要
libstdc++ `GLIBCXX_3.4.29`），直接跑不了。解决办法：**交叉编译一个完全静态的
armv7 `kws_helper`**（静态链接 glibc，不依赖板子运行时），主程序与它通信。

- 助手源码：`tools/kws_helper.cc`（复用 `src/wake_word_sherpa.cc` 的同一套 KWS 逻辑）。
- 主程序侧引擎：`src/wake_word_helper.cc`（`ExternalWakeWord`）。
- **IPC**：`AF_UNIX` + `SOCK_SEQPACKET` 的 `socketpair`（双向、带消息边界）。
  主程序把 PCM 帧作为数据报发过去，helper 把 `READY` / `DETECTED <词>` 事件发回；
  helper 的 fd 通过环境变量 `XZ_KWS_FD` 传入，日志走 stderr（不与协议混用 stdout）。
  未设置 `XZ_KWS_FD` 时回退到 stdin/stdout（离线测试用）。
- **VAD 门控**：`kws_helper` 内置 Silero VAD（`models/silero_vad.onnx`，`--vad` 传入），
  只在说话段解码 KWS，并带 300ms 预滚（不切掉关键词头）。静音时不跑昂贵推理，
  A7 上 CPU 从 ~220% 降到 ~25%。
- **模型**：`models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01`。
  关键词走拼音 phone token，例如 `你好小智` →
  `n ǐ h ǎo x iǎo zh ì @你好小智`（`src/wake_word_sherpa.cc` 里的 `kMap` 做汉字→拼音；
  表里没有的字会被跳过，换词时按需补充）。
- **配置热更新**：网页保存配置后，若 `wake_word`/`wake_word_model` 变化，主程序会在
  事件循环里重建引擎并重新拉起 `kws_helper`（无需手动重启）。

## 3. RT 调度垫片

`librespeaker` 的 `BaseNode::RecursivelyStartThread()` 会把
`pthread_setschedparam()`（SCHED_FIFO）失败当作致命错误，打印
`Failed to setschedparam: Operation not permitted` 并**中止整条处理链**，
导致麦克风阵列根本不启动。板子镜像通过 `/etc/security/limits.d/respeaker.conf`
和 systemd 的 `LimitRTPRIO=99` 把该权限只给了 `respeaker`/`pi` 用户，普通
SSH 登录（rtprio=0）会失败。

`src/respeaker_rt_shim.cc` 在主可执行文件中定义了 `pthread_setschedparam`
（可执行文件的符号优先于 libc，SDK 通过 PLT 调用会命中它）：仍调用真实实现
（有权限时获得真正的 RT），只在返回 `EPERM` 时返回 0，优雅降级为普通调度而
不中止链路。部署为 systemd 服务时同时设置 `LimitRTPRIO=99`，可获得真正的 RT。

## 4. 关键实现文件

| 文件 | 说明 |
| --- | --- |
| `src/audio_io_respeaker.{h,cc}` | `AudioIO` 后端：librespeaker 采集链 + ALSA 播放 |
| `src/respeaker_rt_shim.cc` | 容忍 `pthread_setschedparam` EPERM 的垫片 |
| `src/aec_stub.cc` | 无 WebRTC 时的 `Aec` 空实现（`Init()` 返回 false） |
| `src/wake_word_helper.cc` | 外部 KWS 引擎（socketpair 拉起/通信 `kws_helper`） |
| `src/wake_word_stub.cc` | 无外部 KWS 时的唤醒词工厂（返回 nullptr） |
| `tools/kws_helper.cc` | 静态 helper：读 PCM、Silero VAD 门控、sherpa KWS、发事件 |
| `respeaker/build_kws_helper.sh` | 在 x86 主机交叉编译出静态 `kws_helper` |
| `src/audio_io.cc` | 后端工厂，`XZ_USE_RESPEAKER_BACKEND` 分支 |
| `src/config.{h,cc}` | `vad_trigger`、`kws_always_feed`、`use_keyboard` 的 JSON/CLI |
| `src/app.{h,cc}` | VAD 触发、KWS 喂送门控、唤醒状态、配置热更新 |
| `src/config_server.{h,cc}` | 状态页新增：唤醒引擎/次数/最近唤醒 |
| `CMakeLists.txt` | `XZ_USE_RESPEAKER_BACKEND` / `XZ_USE_WEBRTC_APM` 选项 |

## 5. 构建与部署

在开发机（本仓库根）执行：

```bash
bash respeaker/deploy.sh            # 推源码 + 在板上取 SDK 依赖 + 板端编译 + 推 helper/模型
bash respeaker/deploy.sh --run      # 构建后前台运行
bash respeaker/deploy.sh --install  # 额外安装 systemd 服务（需要 sudo）
```

`deploy.sh` 会：

1. `tar` 推送 `src/`、`third_party/cJSON`、`third_party/minimp3`、`prompts/`、
   `models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01`、
   `models/silero_vad.onnx`、`respeaker/` 到板上 `~/xiaozhi-cli`；
2. 运行 `respeaker/setup_sdk.sh`：**无需 root**，`apt-get download`
   `librespeaker-dev` + `libopus-dev` 并 `dpkg-deb -x` 解包到 `~/xz-sdk/root`；
3. 运行 `respeaker/board_build.sh`：板端 g++ 6.3 原生编译（不走 CMake，
   因为镜像的 cmake 3.7 不支持 `CXX_STANDARD 17`）；
4. 若存在 `build-respeaker/kws_helper` 则推送到板上（否则告警）。

产物：`~/xiaozhi-cli/build-respeaker/xiaozhi_cli`（约 2.8MB）。

### 依赖来源（板端）

- `librespeaker` / `librespeaker-dev`：Seeed apt 源
  `http://respeaker.seeed.io/deb stretch`，运行时 `.so.2` 与 `libsnowboy.so` 已预装。
- `libopus-dev`：Debian ELTS 镜像（清华源）。头在
  `~/xz-sdk/root/usr/include/opus`，静态库可在板端直接链接。
- OpenSSL：镜像里版本不一致（`/usr/lib` 是 1.1.0l，`/usr/local` 是 1.1.1c，
  且 `libssl.so.1.1` 指向 `/usr/local`）。构建脚本链接 `/usr/local/lib`
  的 **1.1.1c 静态库** 规避版本冲突；本移植用 `ws://`，运行时并不用 TLS。

### 交叉编译静态 helper（在 x86 主机上）

1. 交叉工具链（无需 root 可用 Ubuntu 包解包）：
   ```sh
   apt-get download binutils-arm-linux-gnueabihf gcc-13-arm-linux-gnueabihf \
     g++-13-arm-linux-gnueabihf cpp-13-arm-linux-gnueabihf \
     libgcc-13-dev-armhf-cross libstdc++-13-dev-armhf-cross \
     libc6-dev-armhf-cross linux-libc-dev-armhf-cross
   # 全部 dpkg-deb -x 到某个前缀 XC（含 usr/bin 与 usr/arm-linux-gnueabihf 的 sysroot）
   ```
   注意：需要 `LD_LIBRARY_PATH=$XC/usr/lib/x86_64-linux-gnu` 让交叉 `as` 找到
   `libbfd-*.so`。
2. 静态编译 sherpa-onnx v1.13.8（`BUILD_SHARED_LIBS=OFF`，C API，关闭 TTS/
   PortAudio/WebSocket/Python；静态 onnxruntime 1.28.2 由 cmake 自动下载，
   若 GitHub release 被墙可用 ghproxy 预下到 `${CMAKE_BINARY_DIR}`）：
   ```sh
   cmake -S sherpa-src -B sherpa-build -G Ninja \
     -DCMAKE_TOOLCHAIN_FILE=arm-static.toolchain.cmake \
     -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static \
     -DBUILD_SHARED_LIBS=OFF -DSHERPA_ONNX_ENABLE_C_API=ON \
     -DSHERPA_ONNX_ENABLE_TTS=OFF -DSHERPA_ONNX_ENABLE_PORTAUDIO=OFF \
     -DSHERPA_ONNX_ENABLE_WEBSOCKET=OFF -DSHERPA_ONNX_ENABLE_PYTHON=OFF
   cmake --build sherpa-build -j
   ```
3. 生成静态 helper：
   ```sh
   XC=... SHERPA_SRC=... SHERPA_BUILD=... respeaker/build_kws_helper.sh
   # 产出 build-respeaker/kws_helper（armv7 全静态）
   ```

## 6. 运行与配置

```bash
# 前台运行（自动设置 XDG_RUNTIME_DIR 以连到用户 PulseAudio）
~/xiaozhi-cli/respeaker/run.sh
```

配置 `~/xiaozhi-cli/respeaker/config.json`，重点字段：

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `server_url` | `ws://<服务器>:<端口>/xiaozhi/v1` | xiaozhi 服务端 WebSocket 地址 |
| `token` | 视服务端而定 | 公网 `api.xiaozhi.me` 需要 |
| `protocol_version` | `2` | 与 R1 配置一致 |
| `sample_rate` / `playback_rate` | `16000` / `16000` | 波束输出 16k；播放设备开 16k 单声道 |
| `wake_word` | `你好小智` | 走拼音 token；改后网页保存即热重载 |
| `use_aec` / `use_ns` | `false` | AEC/NS 由设备端 VEP 完成 |
| `kws_always_feed` | `true` | 持续把音频喂给 helper；helper 内部用 Silero VAD 门控 |
| `vad_trigger` | `false` | 用真实 KWS，不用 VAD 触发 |
| `mic_gain` | `12` | 把波束抬到合适电平供 KWS/上行 |
| `prompt_dir` | `prompts` | 唤醒提示音（“在的”/“网络未连接”） |
| `input_device` | `alsa_input.platform-sound_0.seeed-8ch` | SDK 采集源（PulseAudio source） |
| `output_device` | `default` | ALSA→PulseAudio 播放 |
| `use_keyboard` | `false` | 无 TTY，关闭键盘线程 |

状态/配置网页：`http://192.168.9.101:8080/`，状态在 `/status`，含
**唤醒引擎（已就绪）/ 唤醒次数 / 最近唤醒**、VAD、Mic 电平。

运行时日志默认写到 `~/xiaozhi-cli/xiaozhi.log`，`run.sh` 内置看门狗把它**限制在
10MB 以内**（超过就裁剪保留最后 ~2MB），避免把 3.4G 的根分区撑满（可用 `LOG=...`
覆盖路径）。

> 注意：`config.json` 会被程序按运行值重写；若用网页改了 `wake_word`，程序会热重载
> 唤醒引擎，但请保持该字段有效（曾因被写成“你好小**字**”导致识别失败）。

## 7. systemd 服务

`respeaker/xiaozhi.service`（`deploy.sh --install` 会替换 `@USER@`/`@REMOTE_DIR@`
并 `enable --now`）。要点：

- `User=neo`，`Environment=XDG_RUNTIME_DIR=/run/user/1001`（连用户 PulseAudio）；
- `LimitRTPRIO=99`、`LimitMEMLOCK=infinity`（librespeaker 实时调度）；
- `Restart=on-failure`。

## 8. 已验证 / 待办

已验证（板端实机）：

- 8ch 原始采集 `hw:0,0` @16k/48k 正常；ch6 为扬声器回采参考；VEP AEC 有效
  （扬声器自播被消）。
- 静态 `kws_helper` 在板端加载模型；离线识别 TTS 生成的「你好小智」「小智」正常；
  真实麦克风链路可用（用户说「你好」能识别），socketpair + Silero VAD 门控正常，
  静音时 CPU ~25%。
- 唤醒状态已上状态页；网页改唤醒词可热重载。
- 宿主/Android 的 CMake 构建未被破坏。

待办 / 注意：

- 接入实际 xiaozhi 服务端做完整对话验证（需要 `server_url`/`token`）。
- 唤醒词拼音表（`src/wake_word_sherpa.cc` 的 `kMap`）未覆盖的汉字会被跳过；
  换词时按需补充并重编 helper。
- 如需打断（全双工）：VEP 的 AEC 已支持，可把 `use_aec` 作为“全双工开关”打开
  （此时 `DefaultListeningMode()` 会选 realtime）。
- 磁盘：板子根分区约 3.4G，注意 `xiaozhi.log` 增长（已修复重连错误串无限累积的 bug）。