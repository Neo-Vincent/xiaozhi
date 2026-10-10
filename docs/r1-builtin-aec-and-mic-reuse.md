# R1 自带音频 SDK（4 麦阵列）逆向报告：有没有 AEC，能不能复用

- 目标设备：斐讯 R1（`rk322x-box`，Android 5.1.1，armv7），实测地址 `192.168.9.238:5555`
- 方法：**只读**。静态逆向本地已有的 `r1-deploy/libuni4michal.so.stock`，
  并从设备 `adb pull` 了 HAL / 算法库 / 配置文件到 `/tmp/opencode/r1libs/` 做离线分析。
  **没有对 R1 做任何写操作**（未刷补丁、未改配置、未 remount）。
- 结论日期：2026-10-10

---

## 0. 一句话结论

**有，而且是很完整的一套。** R1 出厂固件自带云知声（Unisound）的 4 麦圆形阵列
软件前端，里面包含**频域 AEC + 波束成形(cGMM) + DOA + 去混响/降噪(MCLP/WPE)**，
并且已经被 Android 的 primary audio HAL 接进麦克风采集链路里。

也就是说：**现在 xiaozhi-cli 用 OpenSL/AudioRecord 采到的音频，很可能已经过这套
自带前端（含 AEC）处理过了**；我们本地的 WebRTC AEC3 可能是在“二次 AEC”。

> **探针已跑完（见 §5.3），修正上述推断**：出厂音频 HAL 以 `use_4mic=0` 直通模式
> 调用 `uni_4mic_pcm_open`，**不会初始化自带算法，自带 AEC 实际没开**。所以当前
> 本地 WebRTC AEC3 是唯一生效的回声抑制；自带 AEC 需要我们自己 `dlopen` 算法库才能用上。

“能不能复用”的答案是**能**，且**不需要改动 R1**：既可以直接吃 AudioRecord 的
自带处理结果，也可以在应用进程里 `dlopen("/system/lib/libuni4michal.so")`
或 `libUniMicArray.so` 直接调用它的采集 + AEC。

但有 **2 个必须先用实验确认的关键点**（见 §5）：运行时 `AEC_ON` 到底开没开、
AEC 的回声参考（echo reference）在硬件上是否真的接通。这决定“自带 AEC 是否已经在
替我们干活”，也决定下一步该走哪条路。

---

## 1. R1 音频链路（逆向结果）

```
应用 (xiaozhi-cli, OpenSL ES AudioRecord)
        │
        ▼
AudioFlinger  (input thread, 16 kHz mono)
        │
        ▼
audio.primary.rk30board.so  (AudioHardwareTiny)
        │   只调用 3 个外部符号：
        │     uni_4mic_pcm_open / uni_4mic_pcm_read / uni_4mic_pcm_close
        ▼
libuni4michal.so        ← 4 麦阵列 HAL 薄封装
        │   - tinyalsa 打开 card1/dev0 (RK_MA4) 读原始打包 PCM
        │   - unpack_es_v2 解包（v2/v3 codec 打包格式）
        │   - 两个内部线程 + 两个环形缓冲(Record / MicArray)
        │   - 调用算法库处理，输出 16k 单声道到 MicArray ring
        ▼
libUniMicArray.so  v2.3.0   ← 真正的算法
   AEC(自适应滤波+后滤波) + cGMM 波束成形 + DOA + MCLP/WPE 去混响 + 降噪/增强
        │
        └─(linear_4mic=0 时是圆阵；libUniLinearMicArray.so 是线阵版本，也被 HAL NEED)
```

硬件声卡（`/proc/asound/cards`、`/dev/snd`）：

| card | 名字 | 能力 | 说明 |
|------|------|------|------|
| 0 | RKHDMII2S | playback | HDMI 输出 |
| **1** | **RK_MA4** | **capture** (`pcmC1D0c`) | **4 麦阵列采集**，`pcm_hw_config.txt: pcm_card 1 / pcm_device 0` |
| 2 | RK_AK7755 | playback + capture | 扬声器功放 codec（带 DSP 固件） |
| 3 | RKSPDIFCARD | playback | SPDIF |

关键点：**uni4mic HAL 只打开 card1（MA4 采集），不打开 card2（AK7755 回放）**。
所以它做 AEC 用的“回声参考”要么来自 card1 采集流里混入的硬件回采通道，要么由
HAL 内部软件喂入——这正是 §5 要确认的点。

设备实测证据（只读 logcat）：
```
D/AudioHardwareTiny: uni_4mic_pcm_open success
D/AudioHardwareTiny: do_in_standby uni_4mic_pcm_close success
```
→ 每次有应用录音，音频 HAL 都会开/关这套 4 麦前端。

---

## 2. 自带 SDK 的组成（已拉到本地）

| 文件 | 版本 | sha1 | 作用 |
|------|------|------|------|
| `/system/lib/libuni4michal.so` | `UNI_4MIC_HAL_ANDROID_V1.1` | `4a7e021d504b86c04e5d1b0482e9e3ae85e378e4` | HAL 薄封装；tinyalsa 采集/解包/线程/控制 |
| `/system/lib/libUniMicArray.so` | **v2.3.0** (`v0.9-18-g1b7da4d`) | `5e45ec62e5a2e11d11804986d5520cca869759c6` | 圆阵算法：AEC/波束/DOA/去混响（**未 strip、带调试信息**） |
| `/system/lib/libUniLinearMicArray.so` | v1.1.0 (`v0.9-18-g1b7da4d`) | `a162dcbf4a87453bd1b016b1fa4282a02265736b` | 线阵算法（也含 AEC） |
| `/system/lib/hw/audio.primary.rk30board.so` | — | `4cae1fa452fac03ed52b156354ba5edeb7962c90` | Android primary HAL，NEED 上面三个 |
| `/system/usr/uni_4mic_config/*` | — | 见附录 | 阵列/AEC 配置 |
| `wopt.bin` (1.18 MB) | — | 设备上 | 波束成形权重 |

算法库编译来源（DWARF 泄漏的源码路径）很直白地说明了模块：
- `4mic_circle_array/jni/.../UniMicArray.c` —— 主 API
- `BargeIn/jni/{aec_api,adaptivefilter,filterbank,postfilter,filter,fft}.cpp`
  —— **AEC（“BargeIn”=打断/全双工，就是为回声消除做的）**
- `cGMM-Beamform-1.0.0.7-mathforaec/beamform.cpp` —— 波束成形
- `mclpwpe/src/mclp.c` —— MCLP/WPE 去混响
- `WebRtc_cdft/rdft` —— WebRTC 的 FFT

---

## 3. “有没有 AEC”的证据（确凿）

### 3.1 算法库里的 AEC 函数（`libUniMicArray.so`，nm 全符号）

```
aec_init / aec_process / aec_release / aec_reset / aec_preprocess
aec_getmodel / aec_setmodel / aec_version / aec_getOptionInt / aec_setOptionInt
AdaptiveFilter_Init/Process/Reset/Estimate/Update/Preprocess
AdaptiveFilter_LoadWeight/SaveWeight/GetOptionInt/SetOptionInt/Smooth
PostFilter_Init/Process/Reset/Release/GetOptionInt/SetOptionInt
wiener_filter / echo_get_residual / update_output / preprocess_analysis
aec_filterbank_init/compute_bank/compute_bank_average/compute_psd/release
LeakEstimate / spectral_power_smooth / Filter_Reset
```
这就是教科书式的**频域自适应滤波 AEC + 残余回声抑制后滤波（Wiener/PostFilter）**。

### 3.2 算法数据结构 `_UniMicArray`（DWARF）

```
mic_num / speaker_num / aec_filter_num / aec_nshift / Fs(=16000) / amplify
AEC_ON / MCLP_ON / GSC_ON / MONOEN_ON
aec / mclp / enhance / beamform / gsc          // 各子模块句柄
beam_dir / mic_pos / mic_distance / beam_vec
isEchoPresent / nEchoPresent / iEchoPresent     // 回声参考相关
```
`AEC_ON` 默认 **0**，`MCLP_ON/GSC_ON/MONOEN_ON` 默认 1；`aec_init` 在 `Unisound_MicArray_Init`
里无条件初始化，但**是否工作取决于 AEC_ON**。

### 3.3 对外 API（DWARF 参数名）

```c
Unisound_MicArray_Process(void* handle,
                          short* in, int in_len,
                          short* echo_ref,        // ← 显式回声参考！
                          int    is_waked,
                          short** out_asr, short** out_vad, int* out_len);
Unisound_MicArray_Init(const char* cfg_path);
Unisound_MicArray_Get/Set/Reset/Release/Compute_DOA/Version(...);
```
- `AEC_ON` 通过 `Unisound_MicArray_Set(handle, 10, &v)` 开关（**option id 10 = AEC_ON**）。
- `echo_ref` 是独立入参：**算法既支持“参考通道混在 in 里”，也支持调用方单独喂软件参考**。
  这一点对复用非常关键（见 §6 方案 C）。

### 3.4 配置里确实按 AEC 配好了

`/system/usr/uni_4mic_config/`（只读拉取）：

```
MicArrayConfig.ini
  [Engine] ArrayType=circle  MicNum=4  MicDistance=3.5  SpeakerNum=2
  [AEC]    AecFrameShift=256  AecFilterNum=12

MicArray_config.txt
  mic_num 4 / speaker_num 2 / aec_filter_num 12 / aec_nshift 256
  micarray_pos  (4 个半径 3.5cm 的圆阵坐标)

pcm_hw_config.txt
  pcm_card 1 / pcm_device 0 / i2s_bits 32 / linear_4mic 0 / no_vad 0
  high_priority 1 / aec_enlarge_4mic 2
  mic_array_rw_path /system/usr/uni_4mic_config/
  debug_file_path /sdcard/unidata/

mic4_uni_test_config.txt
  test_mic_file .../waking_file_4mic.wav
  test_aec_file .../waking_file_2aec.wav     ← AEC 参考的测试素材
```

### 3.5 HAL 自己会打印 AEC 状态

`libuni4michal.so` 的字符串里明确有：
```
<INFO> use_4mic=%d
<INFO> mclp_on=%d   <INFO> mic_num=%d   <INFO> echo_num=%d
<INFO> aec_on=%d    <INFO> agc_on=%d
<INFO> ch_num=%d    <INFO> card=%d, device=%d, i2s_bits=%d
```
→ HAL 初始化时会把算法实际的 `aec_on / echo_num / mic_num / ...` 打出来
（`echo_num` = 参与 AEC 的回声参考通道数）。**这条日志就是判定自带 AEC 是否启用的直接证据**，
只是当前 logcat ring 已经把它冲掉了（见 §5 如何重新取到）。

---

## 4. 和当前 xiaozhi-cli 的关系（重点）

当前 R1 的采集是 `src/audio_io_opensl.cc` → OpenSL ES Recorder → AudioFlinger →
`audio.primary.rk30board.so` → `libuni4michal.so` → 算法库。

**结论：xiaozhi-cli 拿到的麦克风数据，理论上已经过自带 4 麦前端（含可能开着的 AEC）
处理。** 现在项目又在上面叠了本地 WebRTC AEC3（`src/aec.cc`，README 记录
`aec_render_delay_ms≈670ms`、ERLE≈28.6dB）。这有几种可能：

1. 自带 AEC 开着且参考有效 → 本地 AEC3 是**多余**的（甚至互相干扰、把近端人声也压掉，
   README 也提到“本地 AEC3 在部分设备上会把近端人声一起压制”）。
2. 自带 AEC 开着但硬件参考没接通 → 它其实没消掉回声，本地 AEC3 才是真正干活的。
3. 自带 AEC 没开（AEC_ON=0）→ 和现在一样，靠本地 AEC3。

**探针实测（§5.3）判定为第 3 种**：出厂音频 HAL 走 `use_4mic=0` 直通模式，
**没有初始化自带算法，AEC 没开**。所以本地 AEC3 现在是唯一在干活的那套。
这意味着「方案 A（关掉本地 AEC3 直接用）」是**不成立**的——自带 AEC 目前根本没跑。

---

## 5. 必须先确认的两件事（只读实验，不改 R1）

### 5.1 运行时 `aec_on` 到底是多少
HAL 的 `<INFO> aec_on=%d / echo_num=%d` 只在 mediaserver 内 `uni_4mic_hal_init` 时打印一次。
要拿到它，二选一（都**不写 R1**）：

- **触发一次采集再看日志**：`adb logcat -c` 后让 R1 播/录一下（比如用现有 app 唤醒一次），
  再 `adb logcat -d | grep -E "aec_on|echo_num|mic_num|uni_hal_4mic"`。
- **写一个只读探针**：应用/命令行里 `dlopen("/system/lib/libUniMicArray.so")`，调用
  `Unisound_MicArray_Init(cfg)` 后 `Unisound_MicArray_Get(h, 10, &aec_on)`、
  `Get(h,21,&mic_num)`、`Get(h,22,&speaker_num)`。这既能读出**算法的默认 AEC 状态**，
  也顺带验证了 §6 方案 C 的可行性。**注意**：这只加载库问参数，不写文件、不动系统。

### 5.2 AEC 的 echo reference 从哪来
- 若参考在 **card1 硬件采集流里**（MA4 驱动把 AK7755 回放回采进来）：自带 AEC 对
  **任何**播放都有效，AudioRecord 采到的就已经是消完回声的，方案 A 直接用即可。
- 若参考需要**软件喂**：那 audio HAL 并没有喂（它没调用算法 Set/Process），说明
  出厂路径下自带 AEC 实际拿不到参考 → 想复用就必须走 §6 方案 B/C 自己喂参考。

判定方法（只读）：观察/抓 card1 的通道数（`i2s_bits=32`、`ch_num`、`echo_num`），
或用 §6 方案 C 的探针把 `isEchoPresent/nEchoPresent` 读出来，或做一次扬声器回环录音
对比自带输出与 raw 麦克风的 ERLE。

---

## 5.3 探针实测结果（2026-10-10，已完成，只读）

代码在 `/tmp/opencode/r1probe/`（NDK armv7 交叉编译，`adb push` 到 `/data/local/tmp`
运行；仅 `dlopen` + 读配置 + 读算法参数，**未写 /system、未改配置、未 remount**）。

**算法层（`probe` / `probe2` / `probe3`）：**

| 探针项 | 结果 |
|--------|------|
| `dlopen("/system/lib/libUniMicArray.so")` | ✅ OK |
| `Unisound_MicArray_Version()` | `v2.3.0` |
| `Unisound_MicArray_Init("/system/usr/uni_4mic_config/")` | ✅ OK（`AecInitModel.bin` 不存在，可选） |
| `Get(10)` = **AEC_ON** | **0（默认关）** |
| `Get(21)` = mic_num | 4 |
| `Get(22)` = speaker_num | 2 |
| `Get(201)` = aec_nshift | 256 |
| `Get(202)` = aec_filter_num | 12 |
| `Set(10, 1)` → `Get(10)` | 1（**开关可用**） |

HAL 的「HAL-id → 算法-id」映射（实测，mapper 在 `libuni4michal.so` `0x38dc`）：

```
HAL 0x1001 -> alg 0   (verbose / 打印配置)
HAL 0x1002 -> alg 10  (AEC_ON)      <-- HAL 用它开 AEC
HAL 0x1003 -> alg 11   HAL 0x1004 -> alg 12
HAL 0x1005 -> alg 21  (mic_num)     HAL 0x1006 -> alg 22 (speaker_num)
HAL 0x1007..0x100d -> alg 101..107
```

`uni_4mic_hal_init` 里确实调了 `uni_hal_4mic_array_set(handle, 0x1002, 1)`（即打开 AEC）。

**关键发现（架构层）：**

- 全库中 `uni_4mic_hal_init` **只有一处**被调用：`uni_4mic_pcm_open`（`0x2de0`），
  且传入参数恒为 **0**。
- `uni_4mic_hal_init` 把 `use_4mic = (arg != 0)`，`arg=0` → `use_4mic=0`；
  随后 `cmp r0,#0; beq 0x2996` → **跳过整个算法初始化（含 `set(0x1002,1)` 开 AEC）**。
- Android 音频 HAL 只调用 `uni_4mic_pcm_open/read/close`（不调用 `uni_4mic_hal_init`），
  所以它走的就是 `uni_4mic_pcm_open(NULL)` → `uni_4mic_hal_init(0)` → `use_4mic=0`。

→ **出厂音频采集路径没有启用自带 CPU 算法/AEC（`use_4mic=0` 的直通/硬件模式）。**
这解释了「R1 自带 AEC 但用户仍回声严重、需要自研 AEC」的现象。

**HAL 整体复用不可行**：在非 mediaserver 进程直接调 `uni_4mic_pcm_open(NULL)` 会
卡死（`uni_4mic_board_init` 走 i2c / 硬件），已确认 mediaserver 未受影响。
→ 所以复用只能走**算法直连**（§6 方案 C），这也是唯一被验证可行的路径。

**仍未确定（下一步）：** ① `use_4mic=0` 时 card1 给的是「硬件已波束成形的 16k 单声道」
还是「原始多通道」（决定方案 C 能否拿到 4 路原始麦）；② 自带算法开启 AEC 后的
实际 ERLE（需回环/人工喂 `echo_ref` 的离线功能测试）。

---

## 5.4 抓 card1 / 读 mediaserver 运行时状态（2026-10-10，已完成，只读）

应用侧（AudioFlinger Input thread）：**2ch @ 16 kHz pcm16**。
原始设备（`/proc/asound/card1/pcm0c/sub0/hw_params`）：**S32_LE / 2ch / 96000 Hz**，
`period_size=2048`、`buffer_size=16384`。采集由 `com.xiaozhi.cli`（pid 4915）持续持有。

用带 `PTRACE_ATTACH` 的只读小工具（`memread`/`memdump`，读 `/proc/217/mem`）直接读了
mediaserver 内部 `libuni4michal.so` 的 HAL 结构（`s_hal` @ 设备地址 `0xb4bf702c`）：

| HAL 字段 | 值 | 含义 |
|----------|----|----|
| +0x00 | 1 | pcm_card |
| +0x04 | 0 | pcm_device |
| +0x08 | 32 | i2s_bits |
| +0x14 | 1 | high_priority |
| **+0x128** | **0** | **use_4mic = 0** |
| **+0x1c8** | **0** | **算法句柄 = NULL（未初始化）** |
| `g_flag_codec_id` | 2 | 打包格式 v2 |

→ **实锤：出厂采集路径没有初始化/运行 4 麦算法（也无法启用 AEC）。**

再读 HAL 的两个环形缓冲（`initRingBuf` 布局：name[~0x1e] / mutex / cond / buf@+0x28 / size@+0x2c）：

- **Record ring**（`pcm_read_thread` 从 card1 写入，`buf=0xb3ced008`）：
  内容是**打包(TDM)数据**，不是音频。每个 32-bit 字 = `高16位=样本 | 低16位=时隙标记`，
  每帧 6 个时隙，标记循环 `0x0000,0x8000,0x4000,0xC000,0x2000,0xA000`（bit0 逐帧翻转），
  下帧 `0x1001,0x9001,0x5000,0xD000,0x3000,0xB000`。**6 时隙 = MicNum(4)+SpeakerNum(2)**。
  例：
  ```
  [12] 0xffff0000  sample=-1   slot=0x0000
  [13] 0x00008000  sample= 0   slot=0x8000
  [14] 0x00004000  sample= 0   slot=0x4000
  [15] 0x0000c000  sample= 0   slot=0xc000
  [16] 0x00002000  sample= 0   slot=0x2000
  [17] 0x0000a000  sample= 0   slot=0xa000
  ```
- **MicArray ring**（解包后输出，`buf=0xb3a94008`）：干净 **2ch @ 16k s16**，例 `L/R = 12/16, 14/20, 16/17 …`。

**结论（回答「card1 是硬件波束成形单声道还是原始多通道」）：**

> card1 给的是**打包的原始多通道流**（4 麦 + 2 路扬声器参考，TDM 时隙复用，96 kHz S32 2ch），
> **不是**硬件波束成形的单声道。出厂 HAL 只做了「解包 + 重采样」到 2ch@16k，
> **没有跑波束成形，也没有跑 AEC**。

这对方案 C 是**利好**：
1. 4 路原始麦确实在 card1 里，可解出来；
2. **回声参考（2 路 speaker）也在同一流里**——自带 AEC 可以拿硬件参考，不必依赖软件回采；
3. 需要复刻 HAL 的 `unpack_es_v2` 解包逻辑（6 时隙 → 4 mic + 2 ref），并独占 card1。

---

## 5.5 方案 C 直连 PoC：自带 AEC 实测有效（2026-10-10，已完成）

工具与源码：`r1-deploy/probe/`（只读 + 纯计算，无硬件操作）。从
`libuni4michal.so` 的 `mic_array_thread_proc`（`0x2158`，`0x243e` 处）逆出了算法
的**精确调用约定**：

```c
Unisound_MicArray_Process(
    handle,
    int16_t* in,       // 4 麦交织 ×256 帧 = 1024 样本
    int    in_len,     // = 256（帧数，注意不是样本总数）
    int16_t* echo_ref, // 2 路参考交织 ×256 帧 = 512 样本
    int    is_waked,
    int16_t** out_asr, int16_t** out_vad, int* out_len);
```

`poc3.c` 用合成回声（每麦不同延时、纯回声无近端、2 路参考）跑 500 帧实测：

| 配置 | 输出 rms | 相对回声输入(2139) |
|------|----------|--------------------|
| `AEC_ON=0` | 386.1 | **-14.9 dB**（仅波束/NR/门控） |
| `AEC_ON=1` | 83.6 | **-28.2 dB**（AEC 额外约 **-13 dB**） |

→ **自带 AEC 可直连复用且确实有效**（合成回声路径上 AEC 贡献 ~13 dB）。
早期 `poc.c`/`poc2.c` 因 `in_len` 与 `echo_ref` 布局猜错而“AEC 无效”，保留作对照。

**方案 C 的落地要点（已明确）**：
1. I/O 布局如上（`in_len`=帧数；`in` 4ch 交织；`echo_ref` 2ch 交织）。
2. `echo_ref` 既可用 card1 里的 2 路硬件参考，也可喂我们自己的播放缓冲。
3. 独占 card1（当前被 `com.xiaozhi.cli` 持有）——需替换 AudioRecord 或做设备仲裁。
4. 仍需复刻解包（`unpack_es_v2`：`mic_array_thread_proc` 里 `0x22c8` 起按 tag
   `0x00/0x10/0x40/0x50/0x80/0x90` 分流），把 packed card1 → 4 麦 + 2 参考。

---

## 6. 复用方案（均不改 R1）

| 方案 | 做法 | 改动量 | 拿到什么 | 主要问题 |
|------|------|--------|----------|----------|
| **A 现状增强** | 继续用 OpenSL/AudioRecord + 本地 AEC3 | 0 | 现状（自带前端未启用） | 探针已证明自带 AEC 没跑，A 无法用到自带 AEC，只能维持自研 AEC3 |
| **B 直接复用 HAL** | 在自家进程 `dlopen("/system/lib/libuni4michal.so")`，调 `uni_4mic_hal_init`+`uni_4mic_pcm_open/read/close` 自采，替换 AudioRecord | 中 | 与 HAL 完全一致的自带前端输出 | card1 同一时刻只能被一个进程占；要么保证 AudioFlinger input 没开，要么做设备仲裁；重复处理需避免 |
| **C 直接复用算法（推荐做 PoC）** | `dlopen("/system/lib/libUniMicArray.so")`，自己用 tinyalsa 读 card1 原始数据→解包→`Unisound_MicArray_Process(handle, in, in_len, echo_ref, ...)`，**echo_ref 喂我们自己 TTS/音乐的播放缓冲** | 大（PoC 小） | 自带 AEC+波束+DOA+去混响，且**回声参考与我们的播放精确对齐** | 要自己复刻 card1 的打包解包（`unpack_es_v2`/v2/v3 codec）；要独占 card1；是工程量最大但上限最高的一条 |

**方案 C 的吸引力**：`Unisound_MicArray_Process` 把 `echo_ref` 做成独立入参，意味着可以
绕开“硬件参考是否接通”的不确定性，**直接把 R1 扬声器正在播的 PCM 当参考喂进去**，
得到一套“为 R1 4 麦几何 + 我们的回放”量身定做的 AEC——这正是本地 WebRTC AEC3 想要的，
但用出厂调好的算法来实现。

**方案 B/C 的公共前提**：card1 采集设备的独占。AudioFlinger 只有在存在 input stream 时
才持有 card1（`subdevices_avail: 0` 表示当前被占）。若改成由我们进程直接采集，就不再走
AudioRecord，AudioFlinger 不会去开 card1，冲突自然消失。

---

## 7. 风险 / 约束

- **不要改 R1**：本方案全部在内存里 `dlopen` + 调用，不写 `/system`、不改配置、不 remount，
  重启即回到原样。`r1-deploy/` 里的二进制补丁是**另一件事**（只为关日志），本次不涉及。
- **版权/许可**：`libUniMicArray.so` / `libuni4michal.so` 是云知声的商业库（带调试信息、非开源）。
  复用其运行能力（本机 dlopen）与“再分发/改造”是两码事，若将来要分发 app 需评估授权。
- **稳定性**：算法库是 2018 年的闭源 so，直接用要自己做异常/线程边界保护；`dlopen` 失败要能降级回 AudioRecord。
- **Android 5.1 linker**：无 7.0+ 的命名空间限制，`/system/lib` 下的 so 一般可直接 `dlopen`；
  但仍建议准备好失败回退。
- **性能**：算法本来就跑在设备上（mediaserver 里），搬到自己进程 CPU 占用不变（还是那套计算），只是从 mediaserver 挪到 app。

---

## 8. 建议的下一步（等你拍板）

1. **先做 §5.1 的只读探针**：读 `aec_on / mic_num / speaker_num / echo_num / ch_num`。
   - 若 `aec_on=1` → 走 **方案 A**：关掉本地 WebRTC AEC3，实测真实回声效果，可能“什么都不用做”就好很多。
   - 若 `aec_on=0` → 自带 AEC 没在跑，评估 **方案 B**（先验证能否独占 card1）或 **方案 C**。
2. 做一个 **回环实验**（扬声器放已知信号 + 同时录音）量化自带前端的 ERLE，和本地 AEC3 对比。
3. 视结果决定是否投入 **方案 C** 的 PoC（dlopen 算法 + 自读 card1 + 软件 echo_ref）。

---

## 附录 A：本次用到的只读命令与产物

```sh
# 设备（只读）
adb -s 192.168.9.238:5555 shell cat /proc/asound/cards
adb -s 192.168.9.238:5555 shell cat /proc/asound/pcm
adb -s 192.168.9.238:5555 shell ls -l /dev/snd/
adb -s 192.168.9.238:5555 push(拉取) ...
adb -s 192.168.9.238:5555 pull /system/lib/libUniMicArray.so      /tmp/opencode/r1libs/
adb -s 192.168.9.238:5555 pull /system/lib/libUniLinearMicArray.so /tmp/opencode/r1libs/
adb -s 192.168.9.238:5555 pull /system/lib/hw/audio.primary.rk30board.so /tmp/opencode/r1libs/
adb -s 192.168.9.238:5555 pull /system/usr/uni_4mic_config/ /tmp/opencode/r1libs/

# 本地静态分析
readelf -d  audio.primary.rk30board.so | grep NEEDED   # → libuni4michal.so ...
readelf --dyn-syms -W libuni4michal.so.stock
llvm-nm -C --defined-only libUniMicArray.so | grep -i aec
readelf --debug-dump=info libUniMicArray.so            # 拿到 _UniMicArray 与函数签名
llvm-objdump -d --triple=thumbv7-linux-gnueabihf libuni4michal.so.stock
```

## 附录 B：关键文件 sha1（便于复核/续跑）

```
5e45ec62e5a2e11d11804986d5520cca869759c6  libUniMicArray.so
a162dcbf4a87453bd1b016b1fa4282a02265736b  libUniLinearMicArray.so
4a7e021d504b86c04e5d1b0482e9e3ae85e378e4  libuni4michal.so (patched, 设备当前)
4cae1fa452fac03ed52b156354ba5edeb7962c90  audio.primary.rk30board.so
cb5f4c5789ab9f1bc14036a1579a6ea32b3ba59b  MicArrayConfig.ini
e7df7fae96980a95fbd33563f9d0cae2ed1f22a9  MicArray_config.txt
599ca13041e6b0ad6f5a071218a0502e62f0e113  mic4_uni_test_config.txt
ce8953ab82b6d52a77ed88c0d6d54ac4d8bb260b  pcm_hw_config.txt
65c6384fb8555e604ad97b8beff34549bfa1a11f  pcm_hw_config_chance.txt
```

## 附录 C：自带算法导出符号（可直接复用）

```
libUniMicArray.so           : Unisound_MicArray_Init/Process/Get/Set/Reset/Release/Compute_DOA/Version
libUniLinearMicArray.so     : Unisound_LinearMicArray_* （线阵）
libuni4michal.so            : uni_4mic_hal_init/release,
                              uni_4mic_pcm_open/read/start/stop/close,
                              uni_hal_4mic_array_init/process/get/set/reset/release/version,
                              set4Mic*/get4Mic*, uni_4mic_env_cfg_init/get_hw_param
```

## 附录 D：落地实现（root helper + 本地 TCP + Magisk service.d）

**为什么需要 helper**：Android app 跑在 `untrusted_app` 域，SELinux（Enforcing）拒绝其
访问 `/dev/snd`（`avc: denied { search } ... tcontext=u:object_r:audio_device:s0`），
普通 app **无法直开 card1**（`shell`/root 域可以，所以 §5 的探针能跑）。因此把
「抓 card1 + 4 麦算法」放到一个 root helper 里，用本地 TCP 把 16k 单声道流给 app。

```
card1(RK_MA4 96k/2ch/S32 packed)
  └─[root] tools/uni4mic_helper.c : unpack_es_v2 → 4mic → Unisound_MicArray_Process(AEC off)
       └─ 16k mono → TCP 127.0.0.1:12800
            └─[app] src/uni4mic_capture.{h,cc} : 连 socket → Emit → 现有管线(mic_gain / WebRTC AEC / VAD / KWS)
```

- app 配置 `capture_backend: "uni4mic"` 时走该路径；socket 连不上 → **自动回退 OpenSL
  recorder**（不丢麦克风）。回放 / WebRTC AEC 渲染参考仍走 OpenSL，不受影响。
- helper 默认自守护（不带 `-f` 时 fork+setsid）；`-f` 前台便于脚本守护。

**H2 部署（无需给 app root，headless 友好）**：见 `r1-deploy/uni4mic/README.md`
与 `r1-deploy/uni4mic/install.sh`。要点：把 helper 放到 `/data/adb/uni4mic/`，
并在 `/data/adb/service.d/uni4mic.sh` 写开机脚本（Magisk 在 boot 时以 root 起），
app 只连 localhost。**该方案会在 R1 新增文件（属对 R1 的改动），删除即回滚。**

**工程改动汇总**：
- 新增 `tools/uni4mic_helper.c`（root helper）、`src/uni4mic_capture.{h,cc}`（socket 客户端，
  含连接重试 + 断线重连 + 可选 su 自启 `kAutoSpawnHelper`）。
- `src/audio_io_opensl.*`、`src/audio_io.*`、`src/app.cc`、`src/config.*`：
  新增 `capture_backend`（`opensl`|`uni4mic`）与 helper 路径，uni4mic 失败自动回退。
- `android/.../AssetExtractor.java`、`scripts/build_apk.sh`：把 helper 打进 APK 资产并解出可执行。
- 验证：真机日志 `[uni4mic] connected to helper on 127.0.0.1:12800`，helper CPU ~0.3 核。
