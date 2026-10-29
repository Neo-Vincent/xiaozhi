# xiaozhi-cli on Seeed ReSpeaker Core v2

把 `xiaozhi-cli` 移植到 Seeed ReSpeaker Core v2（RK3229，四核 Cortex-A7，
1GB RAM，Debian 9 armv7）的方案与使用说明。核心是**复用板上 librespeaker
SDK 的 6 麦阵列能力**（Alango VEP：AEC 回声消除 + BF 波束成形 + NR 降噪），
由 SDK 从 8 通道原始采集里完成处理，xiaozhi 只消费处理后的单通道干净人声；
唤醒词用 **MNN**（`kws_mnn`，sherpa-onnx 逻辑的 MNN 移植），**进程内直接运行**：用与
板子完全同版本的 **GCC 6.3.0** 交叉工具链编译 MNN 静态库，再由板端 g++ 6.3 链进主程序
（现代工具链编出的目标依赖 glibc 2.32+ 的符号，板子上链接不了）。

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

## 2. 唤醒词（MNN，进程内运行）

板子 glibc 2.24 / g++ 6.3。现代交叉工具链（GCC 13）编出的目标会引用
`__libc_single_threaded`（glibc 2.32+）等新符号，在板端**链接不上**；所以这里用
**与板子完全同版本的 GCC 6.3.0 交叉工具链**（Debian stretch，glibc 2.24、
libstdc++ GLIBCXX_3.4.22）在主机上把**整个 xiaozhi_cli 交叉编译**出来（动态链接
板子的 librespeaker/ALSA/OpenSSL，静态链接 MNN），板子只收二进制、**不在板端编译**，
KWS 在主程序进程内直接运行。

- **工具链**：`respeaker/setup_gcc6_toolchain.sh` 从 Debian stretch 归档拉取
  `gcc-6/g++-6-arm-linux-gnueabihf` + `libc6-dev-armhf-cross`(2.24) 等解包到
  `toolchain/gcc6`。
- **板端 sysroot**：`respeaker/setup_board_sysroot.sh` 把板子的
  librespeaker/snowboy/ALSA/OpenSSL 头与库拷到 `toolchain/board-sysroot`（供主机链接）。
- **交叉编译 MNN**：`respeaker/kws_mnn/CMakeLists.txt` + `respeaker/build_kws_mnn.sh`
  用 `cmake/respeaker-gcc6.toolchain.cmake` 编出 `libMNN.a` +
  `libkaldi-native-fbank-core.a` + `libkissfft-float.a`，stage 到
  `build-respeaker-kws/stage/{lib,include}`。
- **交叉编译主程序**：`respeaker/build_respeaker.sh` 用 GCC 6.3 + 板端 sysroot +
  MNN 静态库编出 `build-respeaker/xiaozhi_cli`（`src/wake_word_mnn.cc` +
  `src/kws_mnn/*` 直接编入）。
- **VAD 门控**：主程序沿用 `src/app.cc` 的 VAD 门控 + 预滚（`kws_always_feed` 时
  连续喂），并为板端启用 **MNN Silero VAD**（`src/vad_mnn/`，`--vad-model
  models/silero_vad.mnn`）；唤醒词引擎内部靠 trailing-blanks 自动重武装。
- **模型**：`models/kws-zipformer-wenetspeech-3.3M-MNN`（sherpa-onnx wenetspeech 3.3M
  的 MNN 转换：`encoder-*.mnn`/`decoder-*.mnn`/`joiner-*.mnn` + `tokens.txt`）。
  关键词走拼音 phone token，例如 `你好小智` →
  `n ǐ h ǎo x iǎo zh ì @你好小智`（`src/wake_word_keywords.h` 里的 `kMap` 做汉字→拼音；
  表里没有的字会被跳过，换词时按需补充）。
- **配置热更新**：网页保存配置后，若 `wake_word`/`wake_word_model` 变化，主程序会在
  事件循环里就地重建唤醒词引擎（无需手动重启）。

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
| `src/wake_word_mnn.cc` | MNN 唤醒词引擎（进程内，`WakeWordEngine::Create()`） |
| `src/kws_mnn/` | MNN KWS（特征/切块/transducer 解码/拼音匹配，移植自 sherpa-onnx） |
| `src/vad_mnn/` | MNN Silero VAD（LSTM 流式 + 语音/静音迟滞，移植自 sherpa-onnx） |
| `respeaker/setup_gcc6_toolchain.sh` | 拉取与板子同版本的 GCC 6.3.0 交叉工具链 |
| `respeaker/setup_board_sysroot.sh` | 把板端 librespeaker/ALSA/OpenSSL 头库拷到主机 sysroot |
| `respeaker/build_kws_mnn.sh` | 用 GCC 6.3 交叉编译 MNN + kaldi-native-fbank 静态库 |
| `respeaker/kws_mnn/CMakeLists.txt` | 上述静态库的 CMake 工程（stage lib+include） |
| `respeaker/build_respeaker.sh` | 交叉编译整个 xiaozhi_cli（进程内 MNN） |
| `src/audio_io.cc` | 后端工厂，`XZ_USE_RESPEAKER_BACKEND` 分支 |
| `src/config.{h,cc}` | `vad_trigger`、`kws_always_feed`、`use_keyboard` 的 JSON/CLI |
| `src/app.{h,cc}` | VAD 触发、KWS 喂送门控、唤醒状态、配置热更新 |
| `src/config_server.{h,cc}` | 状态页新增：唤醒引擎/次数/最近唤醒 |
| `CMakeLists.txt` | `XZ_USE_RESPEAKER_BACKEND` / `XZ_USE_WEBRTC_APM` 选项 |

## 5. 构建与部署

首次需要准备三样东西（都在主机上，无需板端编译）：

```bash
bash respeaker/setup_gcc6_toolchain.sh   # 1. GCC 6.3 交叉工具链 -> toolchain/gcc6
bash respeaker/setup_board_sysroot.sh    # 2. 板端头/库 -> toolchain/board-sysroot
# 3. MNN + kaldi-native-fbank 静态库由 deploy 自动交叉编译
```

之后构建与部署：

```bash
bash respeaker/deploy.sh            # 交叉编译整个 xiaozhi_cli + 推送二进制/模型/配置
bash respeaker/deploy.sh --run      # 构建后前台运行
bash respeaker/deploy.sh --install  # 额外在板端安装 systemd 服务（需要 sudo）
```

若想在板子上自己安装（root 直接运行），先让 host 推好文件，然后在板端：

```bash
sudo bash ~/xiaozhi-cli/respeaker/install.sh            # 就地安装并启动服务
sudo bash ~/xiaozhi-cli/respeaker/install.sh --user neo # 指定运行服务的普通用户
sudo bash ~/xiaozhi-cli/respeaker/install.sh --no-start # 只安装不启动
sudo bash ~/xiaozhi-cli/respeaker/install.sh --uninstall
```

`deploy.sh --install` 实际上就是推到板上后调用这个 `install.sh`。

`deploy.sh` 会：

1. 用 GCC 6.3 交叉编译 MNN + kaldi-native-fbank 静态库；
2. 用 `respeaker/build_respeaker.sh` 交叉编译整个 `xiaozhi_cli`（动态链接板端
   librespeaker/ALSA/OpenSSL，静态链接 MNN）；
3. 只推送 `build-respeaker/xiaozhi_cli`、`models/`、`prompts/`、`respeaker/`
   （脚本/配置）到板上，**板端不做任何编译**。

产物：`~/xiaozhi-cli/build-respeaker/xiaozhi_cli`（armv7 动态可执行，约 5MB）。

### 依赖来源（板端 -> 主机 sysroot）

`setup_board_sysroot.sh` 会把下列文件从板子拷到 `toolchain/board-sysroot` 供主机链接：

- `librespeaker-dev` + `libopus-dev`：板上 `setup_sdk.sh` 从 Seeed apt 源
  (`http://respeaker.seeed.io/deb stretch`) 与 Debian 镜像 `apt-get download` 解包到
  `~/xz-sdk/root`；脚本拉取其中的头（`respeaker`/`opus`）与 `libopus.a`、
  `librespeaker.so` 符号链接。
- 板端 `/usr/lib/arm-linux-gnueabihf`：`librespeaker.so.2`、`libsnowboy.so`、
  `libasound.so*`、`libz.a`。
- OpenSSL：板端 `/usr/local/lib` 的 **1.1.1c 静态库**（`libssl.a`/`libcrypto.a`）+
  `/usr/local/include`、`/usr/include/openssl` 头。本移植用 `ws://`，运行时不用 TLS。

### 交叉编译 MNN 静态库（在 x86 主机上）

之所以要用 **GCC 6.3.0** 而不是现代工具链：现代（GCC ≥11）编出的目标会引用
`__libc_single_threaded`（glibc 2.32+）等板子（glibc 2.24）没有的符号，导致板端
链接失败。GCC 6.3.0 + glibc 2.24 与板子完全一致，产物可直接在板上链接运行。

1. 准备工具链（从 Debian stretch 归档拉取并解包，无需 root）：
   ```sh
   bash respeaker/setup_gcc6_toolchain.sh   # 默认装到 toolchain/gcc6
   ```
   （需要 `LD_LIBRARY_PATH=$XC6/usr/lib/x86_64-linux-gnu:$XC6/usr/lib` 让 GCC 6
   驱动找到 `libisl.so.15` / `libmpfr.so.4` 等旧版宿主库。）
2. MNN 3.6.1 与 kaldi-native-fbank 由 `respeaker/kws_mnn/CMakeLists.txt` 自动
   FetchContent 拉取；离线/复用已有检出可设
   `MNN_SRC=/path/to/mnn` / `KNF_SRC=/path/to/kaldi-native-fbank`。
3. 生成静态库：
   ```sh
   XC6=... MNN_SRC=... KNF_SRC=... respeaker/build_kws_mnn.sh
   # 产出 build-respeaker-kws/stage/{lib/*.a, include/}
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
| `kws_always_feed` | `true` | 持续把音频喂给进程内 MNN KWS（不做本地 VAD 门控） |
| `vad_trigger` | `false` | 用真实 KWS，不用 VAD 触发 |
| `full_duplex` | `true` | 全双工：VEP 已完成 AEC，播报时麦克风持续上行，本地 VAD 检测到用户说话即打断（无需唤醒词）。`false` 退回半双工 |
| `session_idle_timeout_s` | `20` | 会话内用户与服务器都静音超过 20s 就在本地结束会话（0=关闭，靠服务器/120s） |
| `continuous_mode` | `followup` | 回答后只在追问窗口内继续聆听，没人说话就本地结束会话；`always`=旧行为 |
| `first_turn_window_ms` / `followup_window_ms` | `10000` / `8000` | 首轮/追问窗口时长（ms） |
| `uplink_vad_gate` | `true` | 聆听时由本地 VAD 确认持续人声才上传；等待期间上传静音，避免环境噪声被 ASR 成指令 |
| `uplink_open_ms` / `uplink_preroll_ms` | `300` / `500` | 开麦所需持续语音 / 开麦前补传预滚（ms） |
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

`respeaker/install.sh`（板端、root 运行）会渲染 `respeaker/xiaozhi.service` 的
`@USER@`/`@GROUP@`/`@REMOTE_DIR@`/`@XDG_RUNTIME_DIR@` 并安装为
`/etc/systemd/system/xiaozhi.service`，然后 `enable --now`。要点：

- `User=<普通用户>`（默认取部署目录 owner，可用 `--user`/`USER_RUN` 指定），
  `Environment=XDG_RUNTIME_DIR=/run/user/<uid>`（连该用户 PulseAudio）；
- `LimitRTPRIO=99`、`LimitMEMLOCK=infinity`（librespeaker 实时调度）；
- `Restart=on-failure`。

`respeaker/deploy.sh --install` 也会 ssh 过去调用这个 `install.sh`；也可在板端
直接 `sudo bash respeaker/install.sh` 手动安装/更新（`--uninstall` 卸载服务）。

## 8. 已验证 / 待办

已验证（板端实机）：

- 8ch 原始采集 `hw:0,0` @16k/48k 正常；ch6 为扬声器回采参考；VEP AEC 有效
  （扬声器自播被消）。
- **整个 xiaozhi_cli 主机交叉编译**（GCC 6.3）后在板上直接运行：`ldd` 全部解析，
  8ch 采集链 + MNN KWS 进程内初始化正常；`test_wavs` 离线识别与基线一致。
  真实麦克风链路可用（用户说「你好」能识别），KWS 能量/VAD 门控正常，
  静音时 CPU ~25%。
- 唤醒状态已上状态页；网页改唤醒词可热重载。
- 宿主/Android 的 CMake 构建未被破坏。

待办 / 注意：

- 接入实际 xiaozhi 服务端做完整对话验证（需要 `server_url`/`token`）。
- **全双工/打断**：已实现。VEP 的 AEC 使 `AudioIO::echo_cancelled()` 返回 true，
  因此默认 `full_duplex=true` 时 `DefaultListeningMode()` 选 realtime：`kSpeaking`
  期间麦克风持续上行（服务端可自行 VAD/AEC），本地 VAD 检出持续人声即 `kBargeIn`
  中止播报并重新聆听（无需唤醒词）。若现场发现 VEP 回声消除不足导致自打断，把
  `full_duplex` 置 false 即可退回半双工。
- 唤醒词拼音表（`src/wake_word_keywords.h` 的 `kMap`）未覆盖的汉字会被跳过；
  换词时按需补充（host/进程内均生效）。
- 磁盘：板子根分区约 3.4G，注意 `xiaozhi.log` 增长（已修复重连错误串无限累积的 bug）。