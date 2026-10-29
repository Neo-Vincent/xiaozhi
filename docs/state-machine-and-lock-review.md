# 状态机切换与锁审查报告

> 注：本报告是当时的审查快照。设备端唤醒提示音及 `kPrompting` 状态曾在 62e0d5a 中移除，
> 现已恢复：空闲/音乐唤醒先播 `wake.wav`（「在的」），播完再发 `listen:start`。文中涉及
> `kPrompting` 的转换表与结论重新适用。

审查目标：排查"显示播报中 / 唤醒无反应"这类**事件循环卡死**问题的同类隐患，覆盖
①`DeviceState` 全部切换点；②全部互斥量与加锁路径。

结论先行：本次卡死的直接原因是 `OpenSlAudioIO::KeepPlaybackAlive()` 对
`play_mutex_` **自锁死**（已在 `src/audio_io_opensl.cc` 修复）。除此之外，状态机转换表
本身自洽，未发现第二处"同线程重复加同一把非递归锁"的死锁；另有若干锁序依赖和低风险
问题需要留意。

---

## 一、审查范围与方法

- `src/state_machine.{h,cc}`：转换表与 `TransitionTo`。
- `src/app.{h,cc}`：全部 `SetState()` 调用点、`config_mutex_/wake_mutex_/render_mutex_/
  pcm_mutex_/playback_mutex_/event_mutex_/provision_mutex_/server_json_mutex_/net_mutex_/
  chat_mutex_/aec_calib_mutex_`。
- 各子模块互斥量：`audio_io_opensl`、`audio_io_respeaker`、`media_player_impl`、
  `websocket`、`protocol`、`mcp_server`、`led`、`http_stream`、`aec_calib`、
  `vad`、`key_monitor`、`log_store`。
- 方法：枚举全部 `SetState/TransitionTo` 调用点逐一比对转换表；按互斥量列出"加锁函数
  → 是否调用其它加同一把锁的函数"（自锁死）；列出跨锁的获取顺序（AB-BA 死锁）。

线程模型（`App`）：主线程、`net_thread_`、`event_thread_`（唯一状态机 owner）、
`keyboard_thread_`、`encoder_thread_`、`playback_thread_`、`watchdog_thread_`、
`aec_calib_thread_`、MCP async worker、HTTP server 线程、prompt 线程、媒体 decode/output
线程、OpenSL recorder/player 回调线程。

---

## 二、状态机切换审查

### 2.1 转换表（`state_machine.cc:37`）

| from | 允许到 |
|------|--------|
| kIdle | kNotConnected, kListening, kSpeaking, kMusic, kPrompting |
| kNotConnected | kIdle, kMusic |
| kListening | kSpeaking, kMusic, kIdle, kNotConnected |
| kSpeaking | kListening, kMusic, kIdle, kNotConnected |
| kMusic | kNotConnected, kListening, kSpeaking, kIdle, kPrompting |
| kPrompting | kListening, kIdle, kNotConnected |

`TransitionTo` 对同状态是 no-op；非法转换只打印 `[state] invalid transition ... ignored`
并保持原状态（不破坏状态机）。`state_` 为原子量，只允许事件循环线程调用。

### 2.2 调用点核对（`app.cc`）

| 行 | 触发 | 目标 | 典型来源状态 | 判定 |
|----|------|------|--------------|------|
| 201 | `OnMediaState(kPlaying)` | kMusic | speaking/listening/music/idle | 合法 |
| 209 | `OnMediaState(kPaused)` | kListening | music | 合法 |
| 218 | `OnMediaState(kIdle)` | kListening | music | 合法 |
| 293 | `EndSession`（prompt 分支） | IdleOrMusic | prompting | 见 2.3 |
| 310 | `EndSession`（music 分支） | kIdle | music | 合法 |
| 335 | `EndSession` | kMusic/kIdle | speaking/listening/idle | 合法 |
| 487 | `HandleDisconnected` | kNotConnected | 任意 | 合法（安全网） |
| 750 | `tts:start` | kSpeaking | listening/music/idle | 合法 |
| 780 | `tts:stop`（恢复音乐） | kMusic | speaking | 合法 |
| 785 | `tts:stop` | kListening | speaking | 合法 |
| 1498 | `HandleStartListening` | kListening | idle/speaking/music/prompting | 合法 |
| 1541/1554 | `HandleWakeWord` | kPrompting | idle/music | 合法 |
| 1602 | `HandlePromptDone` | kNotConnected | prompting | 合法 |
| 1668 | `kLinkUp` | IdleOrMusic | not_connected | 合法 |

所有 `SetState` 都只在事件循环线程执行（回调统一 `PostEvent` 后再到事件循环处理；媒体
状态观察者 `IsEventThread()` 判定内联或入队），符合"仅事件循环拥有状态机"的约定。

### 2.3 边角问题：`kPrompting` 的部分出边缺失

`kPrompting` 只允许 → kListening / kIdle / kNotConnected。以下路径在竞态下会命中非法转换，
被拒绝后停留原状态（有日志，不会崩）：

- **kPrompting → kMusic**：`EndSession`（`app.cc:293`）在 prompt 分支用 `IdleOrMusic()`；
  若此时恰有曲目在播（`IdleOrMusic()` 返回 kMusic），转换被拒。
  `OnMediaState(kPlaying)`（`app.cc:201`）在 kPrompting 期间收到也会被拒。
- **kPrompting → kSpeaking**：`tts:start`（`app.cc:750`）在 kPrompting 期间到达会被拒，
  助手回复可能卡住。正常流程下 kPrompting 不上行麦克风，服务端不应发 tts，属竞态。

影响有限（有日志、不损坏状态），但**是潜在的"卡在 prompting"来源**。建议：把
kPrompting → kMusic / kSpeaking 加入转换表，或在 `EndSession`/`OnMediaState` 中先退出
prompting 再切换。

---

## 三、锁审查

### 3.1 互斥量清单与保护对象

| 互斥量 | 位置 | 主要访问线程 |
|--------|------|--------------|
| `play_mutex_` | audio_io_opensl.h / audio_io_respeaker.h | 播放线程、OpenSL 回调、事件循环、watchdog |
| `ring_mutex_` / `url_mutex_` | media_player_impl.h | decode/output 线程、事件循环、HTTP |
| `send_mutex_` | websocket.h | 所有发送方（网络/编码/事件循环/MCP/HTTP） |
| `session_mutex_` | protocol.h | 网络线程、状态页读取 |
| `async_mutex_` | mcp_server.h | 事件循环入队、worker、停机 |
| `mutex_` | led.cc(SysfsLedController) | LED 线程、事件循环、HTTP |
| `fd_mutex_` | http_stream.h | 媒体线程、Shutdown/Close |
| `mutex_` | aec_calib.h / vad.h / key_monitor.h / log_store.h / state_machine.h | 各自模块 |
| `config_mutex_` `wake_mutex_` `render_mutex_` `pcm_mutex_` `playback_mutex_` `event_mutex_` `provision_mutex_` `server_json_mutex_` `net_mutex_` `chat_mutex_` `aec_calib_mutex_` | app.h | 事件循环/采集/编码/网络/HTTP 等 |

### 3.2 【严重·已修复】`KeepPlaybackAlive` 自锁死

`src/audio_io_opensl.cc`：

```cpp
void OpenSlAudioIO::KeepPlaybackAlive() {
    std::lock_guard<std::mutex> lock(play_mutex_);   // 已持有 play_mutex_
    ...
    if (!queued_idx_.empty() && c == last_consume_count_) {
        ...
        PumpPlayback();        // 旧代码：PumpPlayback 内部再次 lock(play_mutex_) → 自锁死
        ...
    }
}
```

`play_mutex_` 是非递归 `std::mutex`，同线程二次加锁即死锁。该分支正是"R1 OpenSL 设备停止
消费缓冲"时触发的（本意是复位队列）。死锁发生在**事件循环线程**（每 2s 调一次
`KeepPlaybackAlive`），于是：播放线程、OpenSL 回调线程、watchdog 全部阻塞在 `play_mutex_`，
事件循环再也处理不了后续的 `tts:stop` → 状态停在 `speaking`（"播报中"），`kWakeWord` 事件
永远不被消费（唤醒无反应）。真机 `debuggerd -b` 观察到 `AudioTrack` 线程卡在
`pthread_mutex_lock`，watchdog 亦停止输出，与推断一致。

修复：拆出 `PumpPlaybackLocked()`（假定已持锁），`PumpPlayback()` 只负责加锁后调用它，
`KeepPlaybackAlive()` 改调 `PumpPlaybackLocked()`。（`audio_io_opensl.{h,cc}`）

### 3.3 锁序依赖（当前无环，但脆弱）

全部跨锁获取中，只有一处非"叶子"顺序需要显式约定：

- **`wake_mutex_ → config_mutex_`**：采集线程在持有 `wake_mutex_` 时调用
  `AppendKwsPreroll()`，后者短暂 `lock(config_mutex_)`（`app.cc:1254` → `1291`）。
  因此**任何路径都不得先持 `config_mutex_` 再取 `wake_mutex_`**。
  `RestartWakeWord()`（`app.cc:872`）已刻意先快照并释放 `config_mutex_` 再取
  `wake_mutex_`，正确。后续改动需保持这一顺序。

其余互斥量都表现为叶子锁（加锁后不再获取其它同类锁），包括：
`config_mutex_`（`EnterProvisioning`/`FeedAecRender` 都是先取 config、释放后再取
provision/render）、`render_mutex_`、`pcm_mutex_`、`playback_mutex_`、`play_mutex_`、
`provision_mutex_`、`chat_mutex_`、`aec_calib_mutex_`、`event_mutex_`、
`server_json_mutex_`、`net_mutex_`。

子模块自锁死复查（逐一确认"加锁方法不再调用会加同一把锁的方法"）：

- `media_player_impl`：`ring_mutex_` 仅 `RingFill/RingPush/RingPop/Stop` 各自加锁，
  `OutputLoop` 在 `RingPop` 返回后再调 `RingFill`，无嵌套。
- `led`：`RefreshTargetLocked()` 明确"调用者需持锁"，`Run()` 在释放锁后再做
  `WriteSysfs/SendDriver`（阻塞 I/O 不在锁内），正确。
- `mcp_server`：`StopAsyncWorker()` 释放 `async_mutex_` 后再 `join()`，不构成
  join-while-locked。
- `http_stream`：`recv()` 在释放 `fd_mutex_` 后执行，`Shutdown/Close` 才能中断它。
- `websocket`：仅 `SendFrame` 加 `send_mutex_`，无重入。
- `state_machine`：`NotifyStateChange` 在**释放** `mutex_` 后才回调监听器。
- `aec_calib`：`Run()` 与 `Compute()` 的加锁区间互不嵌套；`WaitResult` 用 `cv_` 配套
  `mutex_`，正确。

### 3.4 低风险 / 值得记录

1. **OpenSL 队列 API 在锁内调用**：`PumpPlaybackLocked()`/`FlushPlayback()`/`KeepPlaybackAlive()`
   在持 `play_mutex_` 时调用 `Enqueue/Clear/SetPlayState`。当前 Android 实现不会在调用
   栈内同步回调 `PlayerCallback`，故安全；但若某实现同步回调，`PlayerCallback` 会再次
   取 `play_mutex_` → 自锁死。建议在注释中固化这一前提。
2. **事件循环内的网络发送**：`McpServer::HandleMessage`（`mcp_server.cc:274`）在事件循环上
   执行，`SendResult` 会走 `websocket SendFrame`（持 `send_mutex_` 做 socket 发送）。若
   TCP 发送阻塞（对端不收），事件循环会被拖住。建议发送侧设非阻塞/超时。
3. **编码线程每样本加锁**：`RunEncoderLoop`（`app.cc:1327`）逐个样本加/解 `pcm_mutex_`，
   且队列为空时**持锁** `sleep_for(5ms)`。功能正确但锁开销与对采集线程的偶发阻塞偏高，
   可改为整帧批量取。非死锁问题。
4. **`RestartWakeWord` 与慢 KWS 的耦合**：事件循环在 `wake_mutex_` 上可能等待采集线程完成
   一次（R1 上较慢的）MNN KWS 推理；仅发生在 Web 保存配置时，属延迟而非死锁。
5. 其余模块（`key_monitor`/`log_store`/`vad`/`protocol`）加锁区间短、无嵌套，未见问题。

---

## 四、结论与建议

1. 卡死根因是 `KeepPlaybackAlive` 的 `play_mutex_` 自锁死，**已修复**；这正是
   "播报中 + 唤醒失败"的直接原因，与状态机转换表无关。
2. 状态机转换表整体自洽；唯一需要注意的是 `kPrompting` 缺失到 `kMusic/kSpeaking` 的出边，
   建议补齐或在这些路径先退出 prompting。
3. 锁序：全项目唯一需要遵守的非叶顺序是 `wake_mutex_ → config_mutex_`，现有代码已遵守；
   其余均为叶子锁，风险低。
4. 建议补充：给 `wake_mutex_ → config_mutex_` 这一约定加静态注释；为 `KeepPlaybackAlive`
   路径增加一条回归测试（可用 host 后端模拟"设备不消费"）以防再次引入自锁死。

---

## 五、修复记录

| 编号 | 问题 | 处理 |
|------|------|------|
| 1 | `KeepPlaybackAlive` 自锁死（严重） | 拆出 `PumpPlaybackLocked()`；`KeepPlaybackAlive` 改调它（`audio_io_opensl.{h,cc}`） |
| 2 | `kPrompting` 缺到 `kMusic/kSpeaking` 的出边 | 转换表补上两条边（`state_machine.cc`） |
| 3 | 编码线程逐样本加锁 + 空队列时持锁 sleep | 单次加锁整队列 `swap`，锁外处理（`app.cc` `RunEncoderLoop`） |
| 4 | OpenSL 队列 API 在锁内调用（依赖回调不同步重入） | 在 `PumpPlayback` 处补注释固化前提（`audio_io_opensl.cc`） |
| 5 | 事件循环内网络发送可能阻塞 | 已确认 `SO_SNDTIMEO=5s` 已设置，发送有界；未再改动 |
| 6 | 锁序 `wake_mutex_ → config_mutex_` | 代码已遵守（`RestartWakeWord` 先释放 config 再取 wake），保持 |

对应测试：

- `tests/state_machine_test.cc`：转换表新增 `kPrompting → kMusic/kSpeaking` 期望，并新增
  `TestPromptingEdges` 回归用例。
- `tests/opensl_lock_discipline_test.cc`（新增）：OpenSL 后端仅 Android 可用，无法在 host
  运行，故以源码静态检查守卫"`KeepPlaybackAlive` 只能调用 `PumpPlaybackLocked`、
  `PumpPlaybackLocked` 不得再取 `play_mutex_`"这一不变量，防止自锁死回归。
- 全量：`ctest --test-dir build-tests`（11 项）通过；host 与 Android ARMv7 交叉编译均通过。
