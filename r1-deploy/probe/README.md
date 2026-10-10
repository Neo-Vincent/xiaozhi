# R1 自带 4 麦 SDK 只读探针 / 算法直连 PoC

针对 `docs/r1-builtin-aec-and-mic-reuse.md` 的只读验证工具。**不写 /system、不改配置、
不 remount**（`memread`/`memdump` 用 `PTRACE_ATTACH` 读 mediaserver 内存，读完立即 detach）。

编译（NDK，armv7，API22）：

```sh
NDK=$HOME/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
$NDK/armv7a-linux-androideabi22-clang -O2 -o <bin> <src> -ldl -llog -lm
# memread/memdump 需要大地址读取：追加 -D_FILE_OFFSET_BITS=64
```

运行：`adb -s <R1_IP> push <bin> /data/local/tmp/ && adb shell chmod 755 ... && adb shell ...`

| 文件 | 作用 |
|------|------|
| `probe.c` | dlopen `libUniMicArray.so`，`Init` 后读 AEC_ON/mic_num/speaker_num/…（证明可直连 + AEC 默认关） |
| `probe2.c` | 同时 dlopen HAL，验证 HAL-id↔算法-id 映射（`0x1002`=AEC_ON 等） |
| `probe3.c` | 逐 HAL-id 实测映射：`hset(0x1002,1)` 打开 AEC |
| `probe4.c` | 直接调 `uni_4mic_pcm_open`（会卡在 board/i2c，说明整套 HAL 不可复用） |
| `memread.c` | 读 mediaserver 内存（读 `s_hal`/`use_4mic`/算法句柄） |
| `memdump.c` | dump mediaserver 内存缓冲（HAL 的 Record/MicArray 环形缓冲）到文件 |
| `probe_cap.c` | 直接 tinyalsa 抓 card1（设备被占时会阻塞，仅备用） |
| `poc.c` / `poc2.c` | 合成回声直连算法的早期尝试（I/O 布局不对，保留对比） |
| **`poc3.c`** | **正确 I/O 布局的算法直连 PoC**（见下），测 AEC ERLE |

## 关键结论（poc3）

`Unisound_MicArray_Process` 的正确调用（来自 `libuni4michal.so` `mic_array_thread_proc`
`0x243e`）：

```
Process(handle,
        in       = int16[256*4],   // 4 麦交织，256 帧
        in_len   = 256,            // 帧数（不是样本总数！）
        echo_ref = int16[256*2],   // 2 路扬声器参考交织，256 帧
        is_waked = 1,
        &out_asr, &out_vad, &out_len);
```

合成回声（每麦不同延时，纯回声无近端）实测：

```
AEC_ON=0: out_rms=386.1   （仅前端 ~14.9 dB）
AEC_ON=1: out_rms= 83.6   （总抑制 ~28.2 dB，AEC 额外 ~13 dB）
```

→ **自带算法可直连复用，且 AEC 确实有效。**
