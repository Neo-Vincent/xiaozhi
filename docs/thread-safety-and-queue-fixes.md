# 线程安全 / 编码队列 / AEC 打断修复（2026-10）

本文档记录一次代码审查后落地的三项修复及其单元测试。审查结论见仓库上级的
`xz_findings.md`（累积发现清单）。本次只处理其中的第 2、3、5 项，其余问题
仍待后续处理（见文末「仍待处理」）。

## 1. 跨线程共享状态（对应发现 H4 / H5 / H8 / M3 / M5）

问题：多个对象被不同线程无锁读写，属未定义行为。修复方式是让共享状态要么
原子化，要么用同一把互斥量串行化。

| 组件 | 问题 | 修复 | 文件 |
|------|------|------|------|
| VAD | `Reset()`（事件循环）与 `Process()`（采集线程）竞争 LSTM/计数器 | 加 `mutex_`，`Process()`/`Reset()` 串行；`speaking_`/`level_` 保持原子 | `src/vad.{h,cc}` |
| MediaPlayer | `abort_` 普通 `bool` 跨线程；`current_url_` 普通 `std::string` 被 HTTP/decode 线程读 | `abort_` 改 `std::atomic<bool>`；新增 `url_mutex_` 保护 `current_url_` | `src/mcp/media_player_impl.{h,cc}` |
| Protocol | `connected_/error_occurred_/handshake_ok_/version_` 跨线程读写；`session_id_` 跨线程 | 前四者改 `std::atomic`；`session_id()` 改为加 `session_mutex_` 返回拷贝 | `src/protocol.{h,cc}` |
| App::config_ | HTTP 线程写、事件循环/采集/编码/MCP 线程读 | 新增 `config_mutex_` + `SnapshotConfig()`；所有跨线程读走加锁快照或短临界区 | `src/app.{h,cc}` |
| ConfigServer | 直接改 `App::config_` | 新增 `SetConfigMutex()`，与 App 共用同一把 `config_mutex_` | `src/config_server.{h,cc}` |

要点：

- **锁顺序**：`config_mutex_` 从不与 `provision_mutex_`、`wake_mutex_`、`render_mutex_`
  嵌套持有（读配置一律先取快照、释放后再取其它锁），避免 ABBA。
- `ConfigServer` 的 `POST /config` 在锁内改 `cfg_` 并复制快照，**解锁后**才落盘和回调
  （回调会 `PostEvent`，磁盘 I/O 也不在锁内）。`POST /api/wifi/connect` 同理，解锁后
  才调用可能阻塞的 JNI 连接。
- 唤醒词热重载：`OnConfigSaved` 不再在 HTTP 线程读事件循环拥有的
  `wake_engine_word_/model_`，而是无条件投递 `kRestartWake`，由事件循环在
  `RestartWakeWord()` 里比较后再决定是否重建模型。

## 2. 编码队列 O(n²)（对应发现 H6）

`RunEncoderLoop` 原来每取一个样本执行 `pcm_queue_.erase(begin())`，backlog 达
10 万样本级时是 O(n) memmove 且每样本加锁，会拖住采集线程。

修复：`pcm_queue_` 由 `std::vector` 改为 `std::deque`，编码线程用
`front() + pop_front()` O(1) 取出（`src/app.h`、`src/app.cc`）。整帧丢弃路径
仍用一次区间 `erase`。

## 3. AEC 打断后「幽灵远场」（对应发现 H7）

从 `kSpeaking` 唤醒打断（以及 `tts:stop`）时，若只清播放缓冲而不清 AEC 的
render 参考队列，队列里残留的约 670ms 远场样本会让回声消除器继续压制用户接下
来 1–2 秒的人声。

修复：

- 打断时清空 `render_queue_`（`render_mutex_` 保护）。
- `aec_->Reset()` 不能在事件循环直接调用（WebRTC APM 非线程安全，Render/Capture
  都在采集线程）。改为 `aec_reset_pending_` 标志，由 `AudioCaptureHandler` 在采集
  线程 `exchange` 后执行；`tts:stop` 路径也统一走该机制。
- 文件：`src/app.{h,cc}`。

## 4. 附带的既有竞态修复（TSan 发现）

新增的并发测试在 ThreadSanitizer 下暴露了 `HttpServer::Stop()` 写 `listen_fd_`
与监听线程 `accept()` 读 `listen_fd_` 的数据竞态。修复：

- `listen_fd_` 改为 `std::atomic<int>`；
- `Start()` 先 `store(fd)` 再启动监听线程；
- `Stop()` 用 `exchange(-1)` 取走 fd 再 `shutdown/close`。

文件：`src/http_server.{h,cc}`。

## 5. 单元测试

新增/扩展的测试：

| 测试 | 覆盖 |
|------|------|
| `tests/vad_test.cc` | 能量回退判决/迟滞、电平表；`Process()` 与 `Reset()` 并发压测（H4） |
| `tests/media_player_url_test.cc` | `CurrentUrl()` 正确性；`Play/Stop` 写者与多读者并发（M3/H5） |
| `tests/config_server_concurrency_test.cc` | 真起 `HttpServer`，`POST /config`（HTTP 线程写）与持同一把 `config_mutex_` 的读线程并发（H8） |
| `tests/protocol_boundary_test.cc`（扩展） | 协议 getter 默认值 + 并发读取（M5）；保留原 v2 边界回归 |

运行：

```sh
cmake -B build-tests -S tests && cmake --build build-tests && ctest --test-dir build-tests
```

并发测试的**竞态**只有在 ThreadSanitizer 下才会被判定为失败，故提供可选开关：

```sh
cmake -B build-tests-tsan -S tests -DXZ_TEST_TSAN=ON
cmake --build build-tests-tsan
# 部分内核/ASLR 配置下 TSan 需要关闭地址随机化：
setarch "$(uname -m)" -R ./build-tests-tsan/vad_test
setarch "$(uname -m)" -R ./build-tests-tsan/media_player_url_test
setarch "$(uname -m)" -R ./build-tests-tsan/config_server_concurrency_test
```

四个并发测试在 TSan 下均为零 data race。

> 说明：H6（编码队列）与 H7（AEC 延迟复位）位于 `App` 内部，没有可注入接口，
> 无法直接做纯单元测试，目前靠编译验证与代码审查保证。若需覆盖，应先把队列/
> 复位抽象为可测组件，或补一个端到端集成测试。

## 6. 仍待处理

本次未动的审查发现（按建议顺序）：

- **H1** wss 不校验证书（`websocket.cc` `SSL_VERIFY_NONE`）；
- **H2/M7/M16** 无鉴权 HTTP 配置服务 / 开放热点配网 / 配置页存储型 XSS / token 回显；
- **H3** `http_stream` SSRF 与 CRLF 请求头注入、大小写敏感头、相对重定向；
- **M1** TTS 解码+`Play()` 在事件循环执行；
- **M2** 重连在事件循环阻塞且无指数退避、DNS 无超时；
- **M6** JSON-RPC 字符串 id 被丢弃；
- **M9-M11** KWS 特征越界保护、`std::stof` 异常、Silero 硬编码尺寸等；
- Android 层（targetSdk 36 缺前台服务麦克风权限/运行时权限/蓝牙新权限等）。
