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
- **C ABI 共享库。** `make lib` 生成 `build/libangrpc.so` 与 `include/angrpc.h`（C11 / `extern "C"`，仅依赖 libc）：非压缩 unary gRPC 帧编码/peek/解码、protobuf varint 与 int32/int64/uint64/string/bytes 字段读写、状态/message/timeout 辅助、元数据构造器与扁平头部校验。输出采用调用方缓冲区的两段式 size query / buffer-too-small / NUL 语义；所有权、错误码与单线程运行时规则见 [`docs/C_API.md`](docs/C_API.md)。

## 快速开始

依赖：AnLang 工具链（`anlangc` + 标准库）、`clang`/`clang++`、GNU Make，以及测试脚本用的 Python 3.12。Makefile 默认指向工作区工具链快照，可覆盖：

```sh
make check                 # 对 src 与测试驱动运行 anlangc check
make build                 # build/angrpc、logic 测试、pb/grpc driver（--cpu native）
make test                  # logic_test、logic_pb_test、pb_test.py、grpc_test.py
make build-bench           # libprotobuf C++ bench、angrpc native + baseline
make bench                 # 3 x 15 轮交替基准表
make lib                   # 由 src/capi.anl 构建 build/libangrpc.so + include/angrpc.h
make capi-test             # C ABI 冒烟：ctypes（424 项）+ C11（96 项）
make capi-full-test        # 全量 C ABI：ctypes（211 项）+ C11（90 项）
make h2-test               # HTTP/2 端到端（643，h2c + TLS 1.3/ALPN h2）+ curl/nghttp2 互操作（36，h2c + HTTPS）
make bench-capi            # C ABI 本地微基准（对比极简 C 参考）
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

源码位于 [`src/`](src)：`wire.anl`（varint/zigzag/fixed/tag）、`pb.anl`（消息解码/编码/访问器/构造器）、`schema.anl`（`FileDescriptorSet` 加载）、`float_bits.anl`、`model.anl`（错误/类型/状态常量与结果类型）、`grpc_frame.anl`（成帧 + zlib）、`grpc_headers.anl`、`grpc_meta.anl`、`grpc_status.anl`、`grpc_call.anl`、`api.anl`（门面辅助函数）、`capi.anl`（C ABI 导出，对应 `include/angrpc.h`）、`main.anl`（CLI）。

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
        grpc_event_count grpc_event_type grpc_event_msg grpc_frame_encode
        grpc_frame_peek grpc_frame_peek_status grpc_frame_peek_len))

(let p (call grpc_frames_new (const u64 4194304) (const u32 0) (const u64 4194304)))
;; 编码：0 identity、1 gzip、2 deflate；返回 0 或 grpc_err_* 错误码
(let err (call grpc_message_frames p chunk (const u64 0) (str.len chunk)))
;; 事件：1 msg_start、2 msg_complete、3 error；grpc_event_msg 返回载荷
(let n (call grpc_event_count p))
(let msg (call grpc_event_msg p (const u64 1)))
(let tail (call grpc_frames_end p))
(call grpc_frames_free p)

(let frame (call grpc_frame_encode msg))       ; 5 字节头 + 载荷

;; 无状态单帧检查（不分配、无解析器状态）：
;; 打包结果 (status << 40) | (flag << 32) | msg_len
(let pk (call grpc_frame_peek frame (const u64 0) (str.len frame)))
(let st (call grpc_frame_peek_status pk))      ; 0 表示成功，否则 grpc_err_*
(let n (call grpc_frame_peek_len pk))          ; 声明的消息长度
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

### C ABI

`include/angrpc.h` 与 `build/libangrpc.so` 向 C11 / C++ 调用方暴露原有 31 个 unary 符号以及完整扩展（共 134 个 `angrpc_*` 导出符号：全 wire 字段、压缩、status/details、四类调用 handle 与 deadline/cancel/RST、schema 消息 handle；`ldd` 仅依赖 libc/运行时）。另有可选的 C++ 适配库 `build/libangrpc_transport.so`，基于 `libanhttp2.so` 实现传输无关 C ABI 与 gRPC-over-H2 客户端/服务端辅助（见 [`docs/TRANSPORT.md`](docs/TRANSPORT.md)）。以下原有示例保持兼容：

```c
#include "angrpc.h"
uint8_t msg[16], frame[32], out[16], reply_msg[8], reply[32];
size_t n1 = 0, n2 = 0, flen = 0, rlen = 0, rn = 0, rflen = 0;
angrpc_field_put_int32(msg, sizeof msg, 1, 3, &n1);
angrpc_field_put_int32(msg + n1, sizeof msg - n1, 2, 4, &n2);
angrpc_frame_encode(msg, n1 + n2, ANGRPC_DEFAULT_MAX_MESSAGE, frame, sizeof frame, &flen);
int64_t fail = -1;
angrpc_parse_unary_body(frame, flen, ANGRPC_DEFAULT_MAX_MESSAGE, out, sizeof out, &rlen, &fail);
int32_t a = 0, b = 0;
bool fa = false, fb = false;
angrpc_field_get_int32(out, rlen, 1, &a, &fa);
angrpc_field_get_int32(out, rlen, 2, &b, &fb);
angrpc_field_put_int32(reply_msg, sizeof reply_msg, 1, a + b, &rn);
angrpc_frame_encode(reply_msg, rn, ANGRPC_DEFAULT_MAX_MESSAGE, reply, sizeof reply, &rflen);
```

所有函数返回 `ANGRPC_OK`（0）或负的 `ANGRPC_ERR_*` 错误码（头部校验返回正的 `grpc_err_*`，状态判定返回 0..16）；`angrpc_*_free` 释放不透明元数据/调用/schema/消息句柄。完整缓冲契约、错误码、所有权/线程规则、新增 API 家族、与 libuvcpp `grpc_*` helper 的语义对照及本地微基准见 [`docs/C_API.md`](docs/C_API.md)。

## 合规性

功能权威为 **protobuf 3.21.12**（C++ libprotobuf 与 Python `google.protobuf`）以及 **gRPC over HTTP/2 规范 / grpc-go 语义**。

- `tests/logic_test.anl` — AnLang 单元断言：wire、float 位、gRPC 成帧/压缩、元数据、状态、超时、调用状态机。
- `tests/logic_pb_test.anl` — AnLang 单元断言：schema 加载、编解码、嵌套、map、oneof、packed、proto2。
- `tests/pb_test.py` + `tests/pb_driver.anl` + `tests/cpp/pb_oracle.cpp` — **5225 条 protobuf 用例**（1913 合法、3283 非法）：判定与 C++ libprotobuf 和 Python protobuf 对齐，解码字段值与 Python 比对，重新编码字节与 C++ 比对（约 1300–1340 条逐字节一致；约 270–300 条已分类宽松差异，主要是未规定的 map 迭代顺序，以及严格 varint 溢出 / proto2 UTF-8 规则；逐字节/宽松条数会随 libprotobuf map 顺序在运行间略有波动）。**0 不一致。**
- `tests/grpc_test.py` + `tests/grpc_driver.anl` — **962 项检查，0 失败**：成帧/gzip/deflate、逐字节/分步切分不变性、对独立 Python 参考解析器的 fuzz 帧、状态/trailers/trailers-only/status-details、超时解析、percent-encoding、元数据校验，以及两种角色下的四种 RPC 形态。
- `tests/capi_smoke.py`（ctypes）+ `tests/capi_c_smoke.c`（C11） — **424 + 96 项检查，0 失败**：原 C ABI varint/字段/帧边界与错误向量、sum 请求/响应字节（`3+4 → 7` 与 `150+1 → 151`）、string/bytes 与字段扫描规则、buffer-too-small/size-query/NUL 语义、元数据构造器/校验、头部校验、状态/超时/转义向量以及句柄/free 规则。
- `tests/capi_full_smoke.py`（ctypes）+ `tests/capi_full_c_smoke.c`（C11） — **211 + 90 项检查，0 失败**：全量 C ABI 扩展（全 wire 字段、gzip/deflate 帧与炸弹上限、status/details、四类调用 + deadline/cancel/RST/交错、schema 消息嵌套/packed/map/oneof/proto3 optional/unknown 保留/proto2 required 对 Python protobuf 对拍，以及 150 例变异/随机 fuzz）。
- `make h2-test` — HTTP/2 适配层端到端 **643 项检查**：全部场景（unary、client/server/bidi streaming、metadata、压缩、trailers-only/status details、deadline/cancel RST_STREAM、300 KiB 流控、8 路多路复用、keepalive PING）在内存 h2c pump 与 OpenSSL TLS 1.3 memory-BIO pump（证书校验 + ALPN `h2`）各跑一遍；另有独立 `curl 8.5.0` / `nghttp2 1.59.0` 的 HTTP/2 互操作 **36 项检查**（21 项 POSIX socket h2c + 15 项 HTTPS/ALPN h2，对 `--tls` 服务端 harness）。本机未安装独立 gRPC C++/Python/Go 对端，因此不宣称 gRPC 对 gRPC 线级互操作（见 `docs/TRANSPORT.md`）。

与 libprotobuf 的少量有意严格差异（varint 溢出拒绝、proto2 string 字段 UTF-8 校验）及测试方法记录在 [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md)。

## 基准测试

环境：Linux x86_64（`Intel Core Ultra 5 125H`），`taskset -c 0`，`clang++ -O3 -march=native`（libprotobuf 3.21.12 C++）对比 `anlangc --cpu native` / `--cpu baseline`（`ANLANG_CLANG=scripts/clang_o3.sh`），3 × 15 轮交替 = 每个工具/条目 45 个样本，**中位数 / 最小值 ns 每次操作**。完整口径与瓶颈分析见 [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)。

<!-- BENCH_TABLE_START -->
| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/angrpc native | C++/angrpc baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 33.3 / 27.9 | 16.2 / 14.2 | 16.3 / 15.2 | 2.05x | 2.04x |
| sumreq_encode | 200000 | 13.4 / 11.8 | 6.5 / 5.5 | 9.3 / 8.1 | 2.07x | 1.44x |
| sumreply_decode | 200000 | 25.8 / 21.8 | 9.7 / 8.5 | 9.9 / 8.9 | 2.67x | 2.61x |
| sumreply_encode | 200000 | 12.0 / 10.4 | 4.7 / 3.9 | 4.5 / 3.9 | 2.55x | 2.68x |
| large64k_encode | 300 | 2232.9 / 1977.3 | 2099.4 / 1910.0 | 2119.9 / 1920.6 | 1.06x | 1.05x |
| large64k_decode | 300 | 2280.5 / 2030.9 | 117.3 / 105.6 | 128.7 / 108.9 | 19.45x | 17.72x |
| large1m_encode | 30 | 50816.7 / 41116.1 | 50907.6 / 42461.0 | 50330.5 / 42343.6 | 1.00x | 1.01x |
| large1m_decode | 30 | 49764.3 / 42089.8 | 188.8 / 128.3 | 183.8 / 134.1 | 263.54x | 270.75x |
| framing_encode | 500000 | 2.1 / 1.9 | 1.7 / 1.4 | 1.6 / 1.4 | 1.29x | 1.31x |
| framing_decode | 500000 | 0.5 / 0.4 | 1.0 / 0.8 | 1.1 / 1.0 | 0.47x | 0.44x |
| framing_decode_checked | 500000 | 1.5 / 1.3 | - | - | - | - |
| raw_memcpy_64k | 2000 | 2222.5 / 2008.7 | - | - | - | - |
| raw_memcpy_1m | 200 | 51127.2 / 41514.8 | - | - | - | - |
| unary_pb_frame | 100000 | 49.4 / 43.8 | - | - | - | - |
| stream_100_messages | 1000 | 3587.5 / 3067.0 | 2062.8 / 1773.3 | 2140.6 / 1891.0 | 1.74x | 1.68x |
| framing_stream_parse | 500000 | - | 21.1 / 18.3 | 20.3 / 17.7 | - | - |
| unary_roundtrip | 100000 | - | 133.9 / 118.9 | 135.0 / 122.8 | - | - |
| timeout_parse | 500000 | - | 4.9 / 4.3 | 4.1 / 3.8 | - | - |
| status_parse | 200000 | - | 9.8 / 8.4 | 9.6 / 8.4 | - | - |
<!-- BENCH_TABLE_END -->

解读：

- `large64k_decode` / `large1m_decode` 是**零拷贝 span 解码**（angrpc 校验框架并返回指向输入 buffer 的 span，不复制 blob），而 libprotobuf 会把 `bytes` 载荷复制到 `std::string`。大倍数反映的是架构差异，而非字节复制吞吐。
- `framing_encode` 将 angrpc 小帧编码快路径（`grpc_frame_encode_to_buffer`，两次 `store_u32_le` 写入）与极简的 5 字节头 + `memcpy` C++ 参考实现比较（不是 libprotobuf API）。
- `framing_decode` 将无状态单帧 `grpc_frame_peek`（边界/标志/长度校验、打包返回、不分配事件记录）与同样的极简 5 字节头读取比较。`framing_stream_parse`（仅 angrpc）保留原 `grpc_message_frames` + 事件访问负载，用于前后对照。
- `unary_pb_frame`（C++）只做成帧 + protobuf 解析/序列化；`unary_roundtrip`（angrpc）还包含请求头校验、帧事件生成、状态 trailers 解析，两行并不等价。
- **第八轮性能：**共享主机（load 约 11–12；绝对值偏高，比值/最小值与 Ir 更稳定）下 3 × 15 轮交替测量。小消息 protobuf 解码/编码为 libprotobuf C++ 的 2.05–2.67×，100 消息流 1.74×，framing 编码 1.29×（最小值比 1.36×）；`framing_decode` 相对无校验极简参考为 0.47×，但相对公平校验参考 `framing_decode_checked` 快 **1.5×**（1.5/1.3 ns 对 1.0/0.8 ns，最小值 1.6×）；`large64k_encode` 1.06× / `large1m_encode` 1.00× 处于同尺寸裸 `memcpy` 地板（2222.5 ns / 51.1 µs），一次必须的载荷复制，callgrind 中编码 99% 时间在复制例程，libprotobuf 97% 在 glibc memcpy。C ABI：`capi_varint_roundtrip` 1.42×，`capi_sum_roundtrip` 1.00×（持平；5 个空导出调用地板 14.2 ns 中位），`capi_sum_encode` 0.24×（3 个空导出调用本身即 9.7 ns 中位 / 8.5 ns 最小，高于内联参考约 2.7 ns），大帧 0.94–1.01×（一次复制，裸 `memcpy` 地板 2047 ns / 49.0 µs；angrpc 2205–2241 ns / 49.4–50.5 µs）。全量 ABI/H2 基线显著改善（unary 调用 1.72 µs、流批量 36.7 µs、64 KiB 调用发送 3.13 µs、metadata 280 ns、status/details 281 ns、H2 unary 27.4 µs、H2 64 KiB echo 398 µs），全部 ABI/H2 测试通过；原始样本见 `results/round8/`（`results/baseline_r8/` 为改动前 3 × 5 基线）。**第二阶段**（超过 HttpArena gRPC 榜首 30%）**未测**。

## 文档

- [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) — protobuf/gRPC 语义、对拍语料、已分类差异与测试命令。
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) — 基准环境、负载、原始结果与瓶颈分析。
- [`docs/C_API.md`](docs/C_API.md) — C ABI 共享库：构建、缓冲/所有权/线程规则、错误码、134 个导出函数（原 31 个 + 调用/流式/schema/压缩扩展）、兼容性说明、测试与本地微基准。
- [`docs/TRANSPORT.md`](docs/TRANSPORT.md) — 传输无关 C ABI、libanhttp2 适配层、gRPC-over-H2 辅助、端到端测试与 curl/nghttp2 互操作状态。
- [`CONTRIBUTING.md`](CONTRIBUTING.md)、[`GOVERNANCE.md`](GOVERNANCE.md)、[`SECURITY.md`](SECURITY.md)、[`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md)、[`DISCLAIMER.md`](DISCLAIMER.md)、[`AGENTS.md`](AGENTS.md)、[`CHANGELOG.md`](CHANGELOG.md)、[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

## 状态

Pre-1.0，活跃开发中。protobuf 编解码、schema 加载、gRPC 成帧/状态/元数据/调用状态机、全量 C ABI、传输无关 HTTP/2 适配层及对拍套件已在 Linux x86_64 与固定 AnLang 工具链快照下通过。已知限制：protobuf C++/Python oracle 与 `protoc` 为外部开发依赖；测试/示例 anhttp2 适配层仅 h2c（TLS 与事件循环在核心库外；测试 harness 另含 OpenSSL TLS 1.3 pump 与 `--tls` socket 服务端，由 curl HTTPS 校验），且本机无独立 gRPC 对端，不宣称 gRPC 对 gRPC 互操作；重试/拦截器/负载均衡/health/reflection/生成 stub 不在范围内；小消息、流式与 framing 编码参考目标达成；大载荷编码受复制带宽限制（一次必须复制，位于主机 `memcpy` 地板），framing 解码为无校验极简参考的 0.47× 但快于公平校验参考，C ABI 小调用/大复制受导出调用地板与一次必须复制限制（详见 `docs/BENCHMARKS.md` 与 `results/round8/`）。

## 许可

[MIT](LICENSE) © 2026 zhuweiye。见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：protobuf（`protoc`、libprotobuf、Python protobuf/grpcio）仅作为外部测试/基准参考使用，不随本仓库分发。
