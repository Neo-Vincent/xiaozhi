# R1「播报中但没声音 / 卡死」排查与内存优化（2026-11）

一次线上排查的记录：状态页长期显示「播报中」但喇叭没有声音、被挂起的音乐不恢复，
以及偶发的整机卡死（adb 无响应、随后掉网，必须断电）。结论是三层问题叠加：服务端 TTS
异常、客户端把「收到音频包」当成回复进度、R1 音频 HAL 的 3 秒 standby。内存不是直接
原因，但 490MB 的机器对安装/推包时的 86MB 写入极其敏感，已一并优化。

## 1. 现象与证据

客户端日志（`logcat -s xzcli`）：

```
21:11:18 [music] playback deferred until TTS ends: 哭砂
21:11:44 [opensl] device consumed 6000 buffers, queued=3 pending_dev=0
   ... 每 30s 涨 500（500 x 60ms = 30s，正好实时速率）
21:16:17 [opensl] device consumed 10500 buffers
21:16:22 [music] starting deferred playback        <- 5 分钟后才收到 tts:stop
```

同一时段 `/api/status`：`detail=播报中, mic_level=0, vad_speaking=false`，即设备在
「播放」但喇叭完全没有声音（对照：真在放音乐时 `mic_level` 34~67）。

服务端 `xiaozhi-server/tmp/server.log`：

```
21:11:10 语音生成成功: 随机为你播放8首歌曲
21:11:11 语音生成成功: 第一首《哭砂》
   ...5 分钟空白...
21:16:22 发送音频消息: SentenceType.FIRST, 随机为你播放8首歌曲
21:16:22 发送音频消息: SentenceType.LAST, None
```

`发送音频消息` 是 `sendAudio()` 发完一句才打印的 → 这两句的音频被拉了 ~5 分钟
（约 5000 个 60ms 包）。另一次（21:29）是：

```
21:29:31 TTS请求异常: Timeout on reading data from socket
21:30:31 TTS请求异常: Cannot connect to host 192.168.9.100:6006
```

**结论**：TTS 后端（`IndexStreamTTS` → `http://192.168.9.100:6006/tts/stream`，qwen3-tts）
会偶发返回超长/静音流，或直接读超时/拒连。另外 `src/providers/tts/index_stream.py` 的
`to_tts_single_stream()` 在失败时也会打印「语音生成成功」，把错误掩盖掉了。这是**服务端
问题**；客户端必须能在没有 tts:stop 时自愈。

## 2. 客户端根因

### 2.1 「收到音频包」被当成回复进度

`App::InitProtocol()` 的 `OnIncomingAudio()` 对每个下行包调用 `TouchServerActivity()`。
于是 kSpeaking 的两个超时全部失效：

- `kSpeakingStallMs`（20s 无服务端数据）——音频一直来，时间戳一直被刷新；
- `kSessionTimeoutMs`（120s 会话超时）同理。

服务端只要还在推（哪怕是静音）包，R1 就永远停在「播报中」，被 deferred 的音乐也永远
不开始 —— 看起来就是死机。

### 2.2 tts:stop 之后的残留 TTS 包

`tts:stop` 后服务端仍会漏出一些 TTS 包。它们走 `audio_->Play()` → `PushPcm()`，
设备队列被音乐占满时要等满 2s 才丢弃，日志刷 `PushPcm timed out after 2s ... dropping
960 samples`（一次事故里 48 条），还和音乐抢设备队列。

### 2.3 音乐 stall 误判与 RingPush 计时

- `MediaPlayer` 的 ring 反压（`kRingStallMs=10s`）在「下一首」和 TTS 同时发生时误判：
  每次都会 `[music] playback stalled (device not consuming); stopping track`，把正在
  放的歌直接停掉。
- `RingPush()` 的 deadline 从函数入口算起：暂停（kPaused）或 TTS 占用喇叭期间等久了，
  一旦恢复播放就立刻命中 deadline，被判成 stall 并结束曲目（实测 21:30:31、22:05 各一次）。

## 3. 音频 HAL standby（「没声音」的直接机制）

HAL 日志（`D/AudioHardwareTiny`、`D/alsa_route`）显示每 3~4 秒一轮：

```
22:05:04.136 start_output_stream open hdmi/speaker/spdif success
22:05:04.136 LineOut Amp1/2 to On
22:05:07.311 pcm_close card 0/2/3          <- 只有 3s 没写入
22:05:07.335 LineOut Amp1/2 to Off         <- 功放被关
22:05:07.351 start_output_stream ...       <- 下一次写入重新 open + 重灌 AK7755 DSP
```

也就是 TTS 一有 >3s 的间隔，HAL 就把三张声卡全关、把功放关掉；下一次写入要重新 open
并重灌 DSP（~200ms）。期间客户端还可能 `[opensl] playback device stalled; reset queue`，
把已经排队的 TTS 帧直接清掉。**这是「显示播放中、喇叭没声音」的另一条直接路径。**

曾经实现过「会话期间灌数字静音」的 keep-alive 来消除 standby（`SetOutputKeepAlive`），
但装机后约 1 分钟整机卡死，无法排除相关性，**已回退**，列在待验证清单里。

## 4. 本次客户端改动

| 文件 | 改动 |
|------|------|
| `src/app.cc` / `src/app.h` | 播报进度看门狗：`tts:start` 记录 `speaking_start_ms_`；playback 线程只在解码出**有声** PCM（RMS >= 0.002）时更新 `last_loud_tts_ms_`；事件循环在 kSpeaking 下按三条规则 `EndSession`（并把被挂起的音乐恢复） |
| `src/app.cc` | `PlaybackLoop()` 在 `kIdle`/`kMusic` 直接丢弃下行 TTS 包（残留包/结束后的尾巴） |
| `src/mcp/media_player_impl.cc` | `RingPush()`：kPaused 或 TTS 占用喇叭期间不算 stall，并在这段时间重新武装 deadline |

看门狗阈值（`src/app.cc` 顶部常量）：

| 常量 | 值 | 含义 |
|------|----|------|
| `kSpeakingStallMs` | 20s | kSpeaking 期间完全收不到服务端数据（音频或 JSON） |
| `kSpeakingSilenceMs` | 30s | 收得到包，但解码出的 TTS 一直没有「有声」帧（静音流 / 慢速涓流） |
| `kSpeakingMaxMs` | 180s | 单条回复硬上限（防死循环 TTS） |
| `kTtsSilenceRms` | 0.002 | 判定「有声」的 RMS 阈值（约 -54 dBFS） |

## 5. 整机死机调查（未完全定位）

两次整机卡死：

1. **21:48**：`pm install -r` 一个 31.6MB 的 APK 时卡死（当时空闲内存只剩 9.5MB）。
   `adb shell` 无响应 → 之后 `No route to host`、ARP FAILED、全段扫不到 5555。
2. **22:18**：装了带 HAL keep-alive 的测试版后约 1 分钟卡死（同样整机掉网）。

排查结果：

- **没有崩溃记录**：`/data/tombstones` 只有调试命令自己的 SIGPIPE；`/data/system/dropbox`
  无 ANR/panic；`/data/anr/traces.txt` 是旧的。`/proc/last_kmsg` 是二进制垃圾，拿不到
  上一次启动的 kernel log。**要定位死机需要 UART 串口**。
- **内存账**（重启后实测 PSS）：`system_server` 39.5MB、Magisk 18MB、zygote 17MB、
  蓝牙 12MB、launcher 11MB、`uni4mic_helper` 9.8MB、ViPER4Android 6.8MB、mediaserver 6MB；
  app 只跑 service 43MB（其中 native 32MB 是 MNN），打开 WebView 界面 77MB。
- **zram**：配了 64MB swap，运行 47 分钟**使用量 0** —— 内核优先回收 page cache，
  说明稳态并没有被换页拖死；卡死更像是安装时的写入/回写峰值。
- **可复现的缓解**：先 `am force-stop` + `drop_caches` 再装，安装从「卡 15 分钟」变成 8s；
  strip .so 之后变成 3.3s。

## 6. 内存 / 体积优化（已落地）

### 6.1 APK 里的 `libxiaozhi.so` 去符号（`scripts/build_apk.sh`）

构建产物 `libxiaozhi.so` 带完整符号表有 **86MB**；Android 5.1 会在安装时把它从 APK
解压到 `/data/app`，等于每次安装都要写 86MB。现在打包前用 `llvm-strip --strip-unneeded`
处理**拷贝到 `android/out/lib/<abi>/` 的那一份**，`android/build-cmake/libxiaozhi.so`
保留未 strip 版本供 `addr2line`/debuggerd 符号化。

| 指标 | 之前 | 现在 |
|------|------|------|
| `libxiaozhi.so` | 86.4 MB | 8.0 MB |
| APK | 31.6 MB | 9.2 MB |
| `/data/app` 占用 | 116 MB | 18 MB |
| `/data` 剩余 | 241 MB | 355 MB |
| `adb push` | 163 s | 27 s |
| `pm install` | 8 s ~ 卡死 15 分钟 | 3.3 s |

### 6.2 状态页内存显示

`/api/status` 原来用 `MemTotal - MemFree` 算已用，把可回收的 page cache 也算了进去，
长期显示 483/490MB，误导排查。现在：

- 有 `MemAvailable`（>= 3.14）就用它；R1 是 3.10，回退为 `total - free - Buffers - Cached`，
  实测 **197.6/489.7 MB**；
- 新增 `app_rss_mb`（本进程 `/proc/self/statm` 的 RSS），便于观察 app 自己的增长：
  只跑 service 约 63MB，打开 WebView 界面约 101MB。

### 6.3 还能省的地方（未执行，需要决策）

| 项目 | 省 | 说明 |
|------|----|------|
| `com.vipercn.viper4android_v2` | 6.8MB | Magisk 音频 DSP，也可能是音频异常的隐患；不用可禁 |
| `com.phicomm.speaker.launcher` | 11MB | 无头运行（app 开机自启）可禁，屏上 UI 会消失 |
| `com.android.bluetooth` | 12MB | 不用 BLE 遥控/音箱时可 `svc bluetooth disable` + 禁用包 |
| WebView 界面 | 33MB | 只有打开 MainActivity 时；换成原生状态页可省，但界面会变简单 |
| MNN native heap | 32MB | encoder/decoder/joiner + Silero VAD 四个 session；模型文件仅 5.6MB，其余是权重+中间张量。可试 decoder/joiner 单线程，预计仅省 1–3MB |
| Magisk | 18MB | 必须保留（4 麦 helper、LED driver 需要 root） |
| zram | — | 已有 64MB swap 且稳定态未使用，扩容解决不了安装卡死，不动 |

## 7. 验证记录

- host tests：`ctest` 14/14 通过（每次构建后都跑）。
- 硬件（R1，装 9.2MB 版本后）：
  - 正常一轮对话：`tts` → 播放 → 回「聆听中」，无看门狗误触发；
  - `播放音乐`：TTS 播完 → deferred 音乐启动 → 音乐正常播放；
  - 安装：`force-stop` + `drop_caches` 后 3.3s 成功，没有再卡死；
  - `/api/status` 的 `mem_used_mb` / `app_rss_mb` 与 `dumpsys meminfo` 一致。
- **未验证 / 已知限制**：
  - 「静音 TTS 流」这条看门狗分支来自真实事故（21:11），但没有在硬件上人为复现过；
  - HAL standby 的 keep-alive 方案已回退，需要单独验证（建议只在 kSpeaking 且限时）；
  - 整机死机没有定位，需要串口抓 kernel log；
  - `music.get_status` 对被 deferred 的曲目仍返回 `state: idle`（未在本次范围内修）。

## 8. 后续 TODO

1. 用 UART/串口复现整机卡死，确认是 kernel hang 还是 reclaim 活锁。
2. 单独验证 HAL standby 的 keep-alive（限 kSpeaking、限时长），确认与整机稳定性无关。
3. 服务端：`IndexStreamTTS` 加单句时长上限、静音检测，并修掉「失败也打印成功」的日志。
4. 视需要在服务端把 `music.get_status` 的 deferred 状态改成 `paused`。
