# R1 部署：停掉 UNI_4MIC 日志刷屏补丁

本目录记录并固化对 **斐讯 R1**（Android 5.1 / armv7）的一个系统级补丁：停掉 4 麦阵列
HAL 的 logcat 刷屏，缓解 `logd` 负载。补丁已在本机 R1 上应用并验证。

## 问题背景

R1 出厂固件里 4 麦阵列 HAL `libuni4michal.so` 是 **debug 版**，会 7x24 小时把原始
麦克风 PCM 以文本形式刷进 logcat：

```
UNI_4MIC: [UNI_4MIC]:<DEBUG> 01,00,e6,ff
```

实测速率约 **5,250 行/秒**（全天约 4.5 亿行），与 xiaozhi app 无关（停掉 app 后照刷）。
影响：

- **logd 内存膨胀**：RSS 从 ~9 MB 涨到 ~23 MB（main 缓冲被灌到 ~10 MB）
- **logd CPU 升高**：只要有 logcat 读取者（机内残留 logcat / `adb logcat` 调试），
  logd 就要格式化+投递，实测 ~24% CPU
- **logcat 无法用于调试**：缓冲被刷屏占满，正常日志被挤掉

经逆向确认没有运行期开关（无属性、无配置文件可关），只能改二进制。

## 补丁内容

`libuni4michal.so` 偏移 `0x3b4c`（`.text` 段，`uni_4mic_debug_print` 函数入口）：

| 偏移 | 原字节 | 含义 | 新字节 | 含义 |
|------|--------|------|--------|------|
| 0x3b4c | `0e b4` | `push {r1,r2,r3}` | `70 47` | `bx lr`（函数直接返回） |

改动后该函数立即返回，不再打日志。**4 麦阵列的 DSP 处理链完全不受影响**，仅关闭打印。

- 原始库：`libuni4michal.so.stock`（出厂 sha1 `c4e5000a…8ab9`，已校验）
- 打补丁后：`libuni4michal.so.patched`（脚本会自动重新生成）

## 使用方法

依赖：本机 `adb`（可用 `ADB=` 指定，如 `/tmp/opencode/platform-tools/adb`）、`xxd`。
R1 需已 root（Magisk，`su -c` 可用），默认地址 `192.168.9.237:5555`（可用 `R1_IP=` 覆盖）。

```sh
# 应用补丁（先连设备、备份原库、remount rw、部署、重启 mediaserver、自检）
ADB=/path/to/adb ./r1-deploy/patch_uni4mic.sh

# 回滚到出厂库
ADB=/path/to/adb ./r1-deploy/restore-uni4mic.sh
```

两个脚本都是幂等的；`patch_uni4mic.sh` 在字节与预期不符时拒绝执行（防止刷到别的固件）。

## 验证结果（本机 2026-08-04 实测）

| 指标 | 补丁前 | 补丁后 |
|------|--------|--------|
| logd RSS | ~23 MB | **1.3 MB** |
| UNI_4MIC 日志速率 | ~5,250 行/秒 | **0** |
| logd CPU（有读取者时） | ~24% | ~0% |
| 麦克风阵列 | — | `uni_4mic_pcm_open success`，app 采集正常 |
| 重启后 | — | 补丁持久，adb/唤醒词/采集均正常 |

## 注意事项与回滚

- 补丁直接写入 `/system/lib/libuni4michal.so`（R1 已 root，非 system-as-root）。
  **有风险**，但改动仅 2 字节、ELF 结构不变，已在设备上做不重启验证后才持久化。
- 设备上保留一键回滚：`su -c '/data/local/tmp/xz/restore-uni4mic.sh'`。
  另：`/data/local/tmp/xz/libuni4michal.so.orig` 是设备侧出厂备份。
- **恢复出厂 / 刷机后补丁会消失**，刷屏复现，重跑 `patch_uni4mic.sh` 即可。
- adbd 与 `libuni4michal.so` 无关，理论上不影响 adb 可用性；万一异常，先执行回滚再排查。
