<div align="center">

# angrpc

### 纯 AnLang 编写的零拷贝 protobuf 线格式编解码器与 sans-IO gRPC 协议层。

**protobuf 线格式（proto3 及常见 proto2 特性）、gRPC 消息成帧、状态/trailers、元数据、超时与调用状态机——无 socket、无 I/O、无事件循环。**

[![MIT license](https://img.shields.io/badge/license-MIT-f4c430?style=flat-square)](LICENSE)
[![CI](https://github.com/Antruly/angrpc/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Antruly/angrpc/actions/workflows/ci.yml)
[![AnLang](https://img.shields.io/badge/AnLang-1-22d3ee?style=flat-square)](https://github.com/Antruly/AnLang)
[![Status](https://img.shields.io/badge/status-pre--1.0%20%C2%B7%20in%20development-orange?style=flat-square)](#状态)

**简体中文** · [English](README.md)

[概览](#概览) · [快速开始](#快速开始) · [API](#api) · [合规性](#合规性) · [基准测试](#基准测试) · [文档](#文档)

</div>

> [!NOTE]
> angrpc 是协议库，不是传输层、HTTP/2 实现或服务器。它不打开 socket、不绑定端口、不运行事件循环、不做 TLS。与 HTTP/2 的边界是：已由 HPACK 解码的头部/trailer 列表（name/value 对）+ DATA 载荷字节。调用方提供 HTTP/2 传输层，并按网络实际切分任意方式喂入字节与头部。

## 概览

angrpc 用纯 AnLang 实现 gRPC 协议栈的线格式部分，代码精简、无第三方运行时依赖：

- **Protobuf 线格式编解码。** varint（规范最短编码、10 字节上限、溢出拒绝、负数 `int32` 10 字节编码）、zigzag、fixed32/64、float/double、length-delimited string/bytes/嵌套消息、group（start/end 匹配）、packed 与 unpacked repeated、oneof、map entry、枚举（未知值保留）、proto2 required/默认值语义、未知字段保留。`string` 字段做 UTF-8 校验；递归深度与消息大小可配（默认深度 100、大小 64 MiB）。
- **Schema 来自 `FileDescriptorSet`。** 直接加载 `protoc --descriptor_set_out` 生成的 `.pb`；解析并解析引用 message/field/enum/oneof/map/packed 元数据，字段按规范字段号排序。
- **句柄与零拷贝 span。** 解码后的消息是可复用的句柄，底层为 `std::vec` 的 `u32` 记录数组。schema 加载时会编译每个字段的 tag/kind/flag 元数据与消息快速路径标记；proto3 32 位标量消息使用紧凑记录与内联标量编解码。length-delimited 字段指向输入缓冲（pin）或内部缓冲；访问器返回偏移/长度与 `str.slice` 视图，不复制。编码写入可复用 bytes 缓冲；flat 消息使用按位置覆盖写入并通过 `llvm.memmove` 复制载荷。
- **gRPC 成帧。** 增量解析 `Compressed-Flag(1) + Length(4, 大端) + Message`，支持任意输入切分、帧/消息大小上限、压缩标志与 `grpc-encoding` 严格一致性校验，以及经 AnLang 标准库 zlib 绑定的 gzip/deflate 解压与解压后大小上限。
- **gRPC 调用语义。** unary / server-streaming / client-streaming / bidi 四类状态机（客户端与服务端角色）；请求/响应头校验（`:method`、`:path`、`:scheme`、`:authority`、`te`、`content-type`）；trailers-only 响应；状态判定规则（`grpc-status`、HTTP 状态回退、缺失 trailers）；percent-encoding 的 `grpc-message`；`grpc-status-details-bin`（base64 `google.rpc.Status`）；`grpc-timeout` 解析/格式化；元数据校验（含 `-bin` base64 检查）。
- **对拍测试。** protobuf 编解码与官方 C++ libprotobuf 3.21.12（oracle driver）及 Python `google.protobuf` 4.21.12 比对判定、字段值、重新编码字节。gRPC 语义对照独立 Python 参考逻辑、规范向量、split-invariance 用例与 fuzz/变异帧。

## 快速开始

依赖：AnLang 工具链（`anlangc` + 标准库）、`clang`/`clang++`、GNU Make，以及测试脚本用的 Python 3.12。Makefile 默认指向工作区工具链快照，可覆盖：

```sh
make check                 # 对 src 与测试驱动运行 anlangc check
make build                 # build/angrpc、logic 测试、pb/grpc driver（--cpu native）
make test                  # logic_test、logic_pb_test、pb_test.py、grpc_test.py
make build-bench           # libprotobuf C++ bench、angrpc native + baseline
make bench                 # 3 x 15 轮交替基准表
```

变量覆盖：

```make
ANLANGC ?= /home/zwy/projects/wsrpc-refs/toolchain/anlangc
ANLANG_STD ?= /home/zwy/projects/wsrpc-refs/toolchain/std
PROTOBUF_DIR ?= /home/zwy/projects/wsrpc-refs/protobuf
CC := clang
CXX := clang++
PYTHON ?= /usr/bin/python3.12
```

裁决 CLI（`build/angrpc`）可直接手工验证协议层：

```sh
build/angrpc pb-roundtrip build/schemas/benchmark.pb benchmark.SumRequest 08011002
build/angrpc pb-dump      build/schemas/benchmark.pb benchmark.SumRequest 08011002
build/angrpc frame-encode 08011002
build/angrpc frame-parse  0 000000000408011002
build/angrpc timeout      100m
```

元数据边界格式为重复的 `u32le name_len, name, u32le value_len, value` 记录；`tests/grpc_test.py` 展示了用 `grpc_meta_*` 或 Python 构造的方法。

## API

源码位于 [`src/`](src)：`wire.anl`（varint/zigzag/fixed/tag）、`pb.anl`（消息解码/编码/访问器/构造器）、`schema.anl`（`FileDescriptorSet` 加载）、`float_bits.anl`、`model.anl`（错误/类型/状态常量与结果类型）、`grpc_frame.anl`（成帧 + zlib）、`grpc_headers.anl`、`grpc_meta.anl`、`grpc_status.anl`、`grpc_call.anl`、`api.anl`（门面辅助函数）、`main.anl`（CLI）。

### Protobuf

```anl
(import "fs.anl" (only read_file))
(import "../src/hex.anl" (only hex_decode_or))
(import "../src/schema.anl"
  (only pb_schema_load_checked pb_schema_free pb_schema_find_msg))
(import "../src/pb.anl"
  (only pb_msg_new pb_msg_free pb_decode pb_encode pb_field_i64))

(let sbytes (call read_file "schema.pb"))      ; protoc --descriptor_set_out
(let sr (call pb_schema_load_checked sbytes))
(let schema (get sr handle))                   ; sr.code = 0 表示成功
(let mid (call pb_schema_find_msg schema "benchmark.SumRequest"))
(let h (call pb_msg_new schema mid))
(let r (call pb_decode h (call hex_decode_or "08011002" "")))
;; r.code, r.field_count, r.consumed
(let a (call pb_field_i64 h (const u64 0)))    ; 1
(let b (call pb_field_i64 h (const u64 1)))    ; 2
(let out (call pb_encode h))                   ; 规范编码字节
(call pb_msg_free h)
(call pb_schema_free schema)
```

解码入口：`pb_decode(h, bytes)` 与 `pb_decode_with_limits(h, bytes, max_size, max_depth)`。访问器：`pb_field_count`、`pb_field_number`、`pb_field_type`、`pb_field_is_unknown`、`pb_field_u64`、`pb_field_i64`、`pb_field_f64`、`pb_field_f32`、`pb_field_span_off`、`pb_field_span_len`、`pb_field_bytes`、`pb_field_string`、`pb_submsg`、`pb_field_find`。构造器：`pb_set_*`、`pb_add_*`、`pb_encode_to_buffer`、`pb_calc_size`。错误码定义在 `model.anl`（`pb_ok` = 0，`pb_error_message`）。

### gRPC 成帧

```anl
(import "../src/grpc_frame.anl"
  (only grpc_frames_new grpc_message_frames grpc_frames_end grpc_frames_free
        grpc_event_count grpc_event_type grpc_event_msg grpc_frame_encode))

(let p (call grpc_frames_new (const u64 4194304) (const u32 0) (const u64 4194304)))
;; 编码：0 identity、1 gzip、2 deflate；返回 0 或 grpc_err_* 错误码
(let err (call grpc_message_frames p chunk (const u64 0) (str.len chunk)))
;; 事件：1 msg_start、2 msg_complete、3 error；grpc_event_msg 返回载荷
(let n (call grpc_event_count p))
(let msg (call grpc_event_msg p (const u64 1)))
(let tail (call grpc_frames_end p))
(call grpc_frames_free p)

(let frame (call grpc_frame_encode msg))       ; 5 字节头 + 载荷
```

`grpc_frames_new_ex(max_frame, encoding, max_msg, strict)` 支持非严格混合压缩模式以便测试；`grpc_frames_reset` 可跨流复用解析器。

### gRPC 状态、元数据与调用

```anl
(import "../src/grpc_status.anl"
  (only grpc_status_parse grpc_status_resolve grpc_timeout_parse
        grpc_timeout_format grpc_message_escape grpc_message_unescape))
(import "../src/grpc_call.anl"
  (only grpc_call_new_typed grpc_call_free grpc_on_headers grpc_on_data
        grpc_on_trailers grpc_on_end_stream grpc_call_state grpc_call_final_status))

(let sr (call grpc_status_parse trailers_meta))
;; sr.code, sr.raw_code, sr.has_status, sr.message, sr.details_ok, ...
(let resolved (call grpc_status_resolve http_status saw_trailers trailers_meta))

(let h (call grpc_call_new_typed (const u32 0) (const u32 0))) ; 客户端，unary
(let rc (call grpc_on_headers h response_meta))
(let rc2 (call grpc_on_data h data (const u64 0) (str.len data) (const bool true)))
(let rc3 (call grpc_on_trailers h trailers_meta))
(let rc4 (call grpc_on_end_stream h))
(let st (call grpc_call_final_status h))
(call grpc_call_free h)
```

角色：`0` 客户端、`1` 服务端；RPC 类型：`0` unary、`1` server-streaming、`2` client-streaming、`3` bidi。事件（`grpc_call_event_*`）报告请求/响应头、消息、trailers、最终状态与错误。重复单例元数据、非法 name/value、非 base64 的 `-bin` 值、content-type/te/pseudo-header 违规都会返回 `grpc_err_*` 错误码（见 `model.anl`）。

## 合规性

功能权威为 **protobuf 3.21.12**（C++ libprotobuf 与 Python `google.protobuf`）以及 **gRPC over HTTP/2 规范 / grpc-go 语义**。

- `tests/logic_test.anl` — AnLang 单元断言：wire、float 位、gRPC 成帧/压缩、元数据、状态、超时、调用状态机。
- `tests/logic_pb_test.anl` — AnLang 单元断言：schema 加载、编解码、嵌套、map、oneof、packed、proto2。
- `tests/pb_test.py` + `tests/pb_driver.anl` + `tests/cpp/pb_oracle.cpp` — **5225 条 protobuf 用例**（1913 合法、3283 非法）：判定与 C++ libprotobuf 和 Python protobuf 对齐，解码字段值与 Python 比对，重新编码字节与 C++ 比对（约 1300–1340 条逐字节一致；约 270–300 条已分类宽松差异，主要是未规定的 map 迭代顺序，以及严格 varint 溢出 / proto2 UTF-8 规则；逐字节/宽松条数会随 libprotobuf map 顺序在运行间略有波动）。**0 不一致。**
- `tests/grpc_test.py` + `tests/grpc_driver.anl` — **962 项检查，0 失败**：成帧/gzip/deflate、逐字节/分步切分不变性、对独立 Python 参考解析器的 fuzz 帧、状态/trailers/trailers-only/status-details、超时解析、percent-encoding、元数据校验，以及两种角色下的四种 RPC 形态。

与 libprotobuf 的少量有意严格差异（varint 溢出拒绝、proto2 string 字段 UTF-8 校验）及测试方法记录在 [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md)。

## 基准测试

环境：Linux x86_64（`Intel Core Ultra 5 125H`），`taskset -c 0`，`clang++ -O3 -march=native`（libprotobuf 3.21.12 C++）对比 `anlangc --cpu native` / `--cpu baseline`（`ANLANG_CLANG=scripts/clang_o3.sh`），3 × 15 轮交替 = 每个工具/条目 45 个样本，**中位数 / 最小值 ns 每次操作**。完整口径与瓶颈分析见 [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)。

<!-- BENCH_TABLE_START -->
| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++ / native | C++ / baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 60.5 / 45.8 | 29.7 / 15.0 | 30.8 / 15.7 | 2.04x | 1.96x |
| sumreq_encode | 200000 | 27.7 / 12.3 | 12.3 / 5.5 | 10.7 / 5.5 | 2.25x | 2.60x |
| sumreply_decode | 200000 | 42.4 / 30.0 | 23.7 / 9.0 | 15.7 / 9.0 | 1.79x | 2.70x |
| sumreply_encode | 200000 | 26.4 / 11.4 | 4.3 / 3.9 | 4.5 / 3.9 | 6.21x | 5.90x |
| large64k_encode | 300 | 2165.6 / 1991.6 | 2135.0 / 1933.6 | 2080.2 / 1923.0 | 1.01x | 1.04x |
| large64k_decode | 300 | 2224.2 / 2020.0 | 114.7 / 106.6 | 117.7 / 107.4 | 19.39x | 18.90x |
| large1m_encode | 30 | 114602.5 / 42388.4 | 84090.6 / 41099.2 | 121344.5 / 41360.5 | 1.36x | 0.94x |
| large1m_decode | 30 | 48204.0 / 41537.0 | 153.0 / 119.3 | 159.2 / 131.6 | 315.13x | 302.79x |
| framing_encode | 500000 | 2.1 / 2.0 | 2.1 / 1.9 | 2.0 / 1.8 | 1.02x | 1.09x |
| framing_decode | 500000 | 0.5 / 0.4 | 41.2 / 34.8 | 38.6 / 30.5 | 0.01x | 0.01x |
| unary_pb_frame (仅 C++) | 100000 | 106.0 / 65.7 | - | - | - | - |
| unary_roundtrip (仅 angrpc) | 100000 | - | 397.9 / 362.0 | 411.9 / 364.1 | - | - |
| stream_100_messages | 1000 | 6556.0 / 3355.7 | 4781.0 / 1761.7 | 4887.7 / 1832.8 | 1.37x | 1.34x |
| timeout_parse | 500000 | - | 9.9 / 3.8 | 8.3 / 3.9 | - | - |
| status_parse | 200000 | - | 25.8 / 10.8 | 26.0 / 10.6 | - | - |
<!-- BENCH_TABLE_END -->

解读：

- `large64k_decode` / `large1m_decode` 是**零拷贝 span 解码**（angrpc 校验框架并返回指向输入 buffer 的 span，不复制 blob），而 libprotobuf 会把 `bytes` 载荷复制到 `std::string`。大倍数反映的是架构差异，而非字节复制吞吐。
- `framing_encode` / `framing_decode` 将 angrpc 完整成帧/解析事件 API 与极简的 5 字节头 + `memcpy` C++ 参考实现比较（不是 libprotobuf API）。
- `unary_pb_frame`（C++）只做成帧 + protobuf 解析/序列化；`unary_roundtrip`（angrpc）还包含请求头校验、帧事件生成、状态 trailers 解析，两行并不等价。
- **第三轮性能：**小消息解码/编码在本次记录中达到 libprotobuf C++ 的 1.8–2.4×（`sumreply_encode` 更高；负载较低的 1×5 短跑测得四个小消息条目 2.03×/2.18×/2.56×/2.90×，100 消息流 1.75×）。上表 3×15 运行期间共享主机负载约 6–7，绝对中位数噪声/膨胀较大，以最小值和倍数为主参考。大消息编码与 C++ 持平（1.01×/1.36×），因为双方都受 `memcpy` 带宽限制；`framing_decode` 对比的是仅读 5 字节头的极简参考（angrpc 还需校验标志/上限、pin 载荷并生成事件），仍远低于 1×。**第二阶段**（超过 HttpArena gRPC 榜首 30%）**未测**；榜首服务器包含完整 HTTP/2/TLS/网络栈，超出本 sans-IO 仓库范围。详见 [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)。

## 文档

- [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) — protobuf/gRPC 语义、对拍语料、已分类差异与测试命令。
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) — 基准环境、负载、原始结果与瓶颈分析。
- [`CONTRIBUTING.md`](CONTRIBUTING.md)、[`GOVERNANCE.md`](GOVERNANCE.md)、[`SECURITY.md`](SECURITY.md)、[`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md)、[`DISCLAIMER.md`](DISCLAIMER.md)、[`AGENTS.md`](AGENTS.md)、[`CHANGELOG.md`](CHANGELOG.md)、[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

## 状态

Pre-1.0，活跃开发中。protobuf 编解码、schema 加载、gRPC 成帧/状态/元数据/调用状态机及对拍套件已在 Linux x86_64 与固定 AnLang 工具链快照下通过。已知限制：protobuf C++/Python oracle 与 `protoc` 为外部开发依赖；未包含可选的 `anhttp2` HPACK/HTTP2 端到端 unary 基准集成；完整 HTTP/2、TLS 与服务器传输不在范围内；小消息与流式性能目标基本达成；大载荷编码受内存复制带宽限制，framing 解码对比极简头读取参考。

## 许可

[MIT](LICENSE) © 2026 zhuweiye。见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：protobuf（`protoc`、libprotobuf、Python protobuf/grpcio）仅作为外部测试/基准参考使用，不随本仓库分发。
