# R1 4 麦采集 helper（root + 本地 TCP + Magisk service.d）

让 R1 上的 xiaozhi app 用上**自带 4 麦阵列的波束成形**。背景与逆向详见
[`../../docs/r1-builtin-aec-and-mic-reuse.md`](../../docs/r1-builtin-aec-and-mic-reuse.md)。

## 为什么需要它

Android app 跑在 `untrusted_app` 域，SELinux（Enforcing）**拒绝**它访问 `/dev/snd`
（`avc: denied { search } ... audio_device`），所以 app 无法直接打开 4 麦设备
`card1`（RK_MA4）。出厂里 4 麦算法（云知声 `libUniMicArray.so`）也没被启用
（HAL 走 `use_4mic=0`）。

做法：把「抓 card1 + 解包 + 4 麦波束成形」放进一个 **root helper**，用本地 TCP
把 16k 单声道流给 app；app 只连 `127.0.0.1`，**不需要 root**。

```
card1(RK_MA4 96k/2ch/S32 packed)
  └─[root] tools/uni4mic_helper  : unpack_es_v2 → 4mic → Unisound_MicArray_Process(AEC off)
       └─ 16k mono ──TCP 127.0.0.1:12800──▶ app(src/uni4mic_capture.cc) → 现有管线
```

app 侧配 `capture_backend: "uni4mic"`；连不上自动回退 OpenSL。回放/AEC 参考仍走 OpenSL。

## 安装（H2：开机自启，不需要给 app root）

```sh
ANDROID_NDK=/path/to/ndk ADB=adb R1_IP=192.168.9.238:5555 \
    bash r1-deploy/uni4mic/install.sh
```

脚本会：编译 helper → 推到 `/data/adb/uni4mic/uni4mic_helper` → 写
`/data/adb/service.d/uni4mic.sh`（Magisk 在 boot 时以 root 起，崩溃自动重启）→ 立即启动。

然后让 app 用 4 麦：编辑 app 的 config（`/data/data/com.xiaozhi.cli/files/config.json`）
加 `"capture_backend": "uni4mic"`，重启 app。或直接用带该默认值的 APK
（`scripts/build_apk.sh` 支持 `CAPTURE_BACKEND=uni4mic`）。

## A/B 对比

改回 `"capture_backend": "opensl"` 重启即可（或删除该键，默认 opensl）；对比
唤醒率 / ASR / 回声主观听感。

## 回滚

```sh
su -c 'rm -f /data/adb/service.d/uni4mic.sh; killall uni4mic_helper 2>/dev/null; rm -rf /data/adb/uni4mic'
```

删除即恢复原状（该方案唯一的 R1 改动就是这几个新增文件）。

## 备注

- 需要 Magisk root（R1 已 root）。helper 由 `service.d` 以 root 起，app 不碰 su。
- helper 用 `-f` 前台、由脚本 `while` 守护；不带 `-f` 时它自己 fork 自守护。
- 若要「app 自启 helper」（G1）：给 `com.xiaozhi.cli` 在 Magisk 授权 root，并把
  `src/uni4mic_capture.cc` 里 `kAutoSpawnHelper` 改为 `true`。headless R1 无法点
  Magisk 授权弹窗，故默认关闭、改用本 service.d 方案。
