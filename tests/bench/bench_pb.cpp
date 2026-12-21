// Official libprotobuf 3.21.12 C++ benchmark baseline for angrpc.
// Build: clang++ -O3 -march=native -std=c++17 -I$PROTOBUF/usr/include -Ibuild/cpp \
//   tests/bench/bench_pb.cpp build/cpp/benchmark.pb.cc build/cpp/complex.pb.cc \
//   -L$PROTOBUF/usr/lib/x86_64-linux-gnu -lprotobuf -lz -lpthread -o build/bench_pb
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "benchmark.pb.h"
#include "complex.pb.h"

static uint64_t now_ns() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static volatile uint64_t g_sink = 0;

// Compiler barrier that forces memory buffers to be re-read/re-written each
// iteration so the optimizer cannot hoist benchmark work out of the loop.
static inline void clobber_mem(const void* p) {
  __asm__ __volatile__("" : : "r"(p) : "memory");
}

static void report(const char* name, uint64_t iters, uint64_t ns) {
  printf("entry %s iters %llu ns %llu\n", name, (unsigned long long)iters,
         (unsigned long long)ns);
}

static uint64_t bench_sumreq_decode(uint64_t iters) {
  benchmark::SumRequest msg;
  const unsigned char data[] = {0x08, 0x01, 0x10, 0x02};
  uint64_t chk = 0;
  for (int i = 0; i < 2000; ++i) { msg.Clear(); msg.ParseFromArray(data, 4); chk += msg.a() + msg.b(); }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    msg.Clear();
    bool ok = msg.ParseFromArray(data, 4);
    chk += (uint64_t)ok + (uint64_t)msg.a() + (uint64_t)msg.b();
  }
  uint64_t t1 = now_ns();
  g_sink ^= chk;
  return t1 - t0;
}

static uint64_t bench_sumreq_encode(uint64_t iters) {
  benchmark::SumRequest msg;
  msg.set_a(1);
  msg.set_b(2);
  char buf[128];
  uint64_t chk = 0;
  for (int i = 0; i < 2000; ++i) { msg.SerializeToArray(buf, sizeof buf); chk += (unsigned char)buf[0]; }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    bool ok = msg.SerializeToArray(buf, sizeof buf);
    chk += (uint64_t)ok + (unsigned char)buf[0] + (unsigned char)buf[2];
  }
  uint64_t t1 = now_ns();
  g_sink ^= chk;
  return t1 - t0;
}

static uint64_t bench_sumreply_decode(uint64_t iters) {
  benchmark::SumReply msg;
  const unsigned char data[] = {0x08, 0x03};
  uint64_t chk = 0;
  for (int i = 0; i < 2000; ++i) { msg.Clear(); msg.ParseFromArray(data, 2); chk += msg.result(); }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    msg.Clear();
    bool ok = msg.ParseFromArray(data, 2);
    chk += (uint64_t)ok + (uint64_t)msg.result();
  }
  uint64_t t1 = now_ns();
  g_sink ^= chk;
  return t1 - t0;
}

static uint64_t bench_sumreply_encode(uint64_t iters) {
  benchmark::SumReply msg;
  msg.set_result(3);
  char buf[64];
  uint64_t chk = 0;
  for (int i = 0; i < 2000; ++i) { msg.SerializeToArray(buf, sizeof buf); chk += (unsigned char)buf[1]; }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    bool ok = msg.SerializeToArray(buf, sizeof buf);
    chk += (uint64_t)ok + (unsigned char)buf[1];
  }
  uint64_t t1 = now_ns();
  g_sink ^= chk;
  return t1 - t0;
}

static void run_large(const char* prefix, size_t size, uint64_t iters) {
  test::Inner msg;
  msg.set_id(7);
  msg.set_label("bench");
  std::string payload(size, 'x');
  for (size_t i = 0; i < size; ++i) payload[i] = (char)(i & 0xff);
  msg.set_blob(payload);
  std::string raw;
  msg.SerializeToString(&raw);
  std::vector<char> out(raw.size() + 64);
  char name[64];

  uint64_t chk = 0;
  for (int i = 0; i < 50; ++i) { msg.SerializeToArray(out.data(), (int)out.size()); chk += (unsigned char)out[0]; }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    bool ok = msg.SerializeToArray(out.data(), (int)out.size());
    chk += (uint64_t)ok + (unsigned char)out[0];
  }
  uint64_t t1 = now_ns();
  snprintf(name, sizeof name, "%s_encode", prefix);
  report(name, iters, t1 - t0);

  test::Inner dec;
  for (int i = 0; i < 50; ++i) { dec.Clear(); dec.ParseFromArray(raw.data(), (int)raw.size()); chk += dec.blob().size(); }
  t0 = now_ns();
  for (uint64_t i = 0; i < iters; ++i) {
    dec.Clear();
    bool ok = dec.ParseFromArray(raw.data(), (int)raw.size());
    chk += (uint64_t)ok + dec.blob().size() + (uint64_t)dec.id();
  }
  t1 = now_ns();
  snprintf(name, sizeof name, "%s_decode", prefix);
  report(name, iters, t1 - t0);
  g_sink ^= chk;
}

int main() {
  GOOGLE_PROTOBUF_VERIFY_VERSION;
  const uint64_t small_iters = 200000;
  const uint64_t frame_iters = 500000;
  const uint64_t unary_iters = 100000;
  const uint64_t stream_iters = 1000;

  report("sumreq_decode", small_iters, bench_sumreq_decode(small_iters));
  report("sumreq_encode", small_iters, bench_sumreq_encode(small_iters));
  report("sumreply_decode", small_iters, bench_sumreply_decode(small_iters));
  report("sumreply_encode", small_iters, bench_sumreply_encode(small_iters));
  run_large("large64k", 65536, 300);
  run_large("large1m", 1048576, 30);

  // Minimal 5-byte gRPC framing reference (not a libprotobuf API).
  benchmark::SumReply reply;
  reply.set_result(3);
  char payload[64];
  size_t plen = (size_t)reply.ByteSizeLong();
  reply.SerializeToArray(payload, (int)sizeof payload);
  unsigned char frame[5 + 64];
  frame[0] = 0;
  frame[1] = (unsigned char)(plen >> 24);
  frame[2] = (unsigned char)(plen >> 16);
  frame[3] = (unsigned char)(plen >> 8);
  frame[4] = (unsigned char)plen;
  memcpy(frame + 5, payload, plen);
  uint64_t chk = 0;
  for (int i = 0; i < 2000; ++i) {
    unsigned char* p = frame;
    p[4] = (unsigned char)plen;
    memcpy(p + 5, payload, plen);
    chk += p[4];
  }
  uint64_t t0 = now_ns();
  for (uint64_t i = 0; i < frame_iters; ++i) {
    clobber_mem(frame);
    unsigned char* p = frame;
    p[4] = (unsigned char)plen;
    memcpy(p + 5, payload, plen);
    chk += p[0] + p[4];
  }
  uint64_t t1 = now_ns();
  report("framing_encode", frame_iters, t1 - t0);

  for (int i = 0; i < 2000; ++i) {
    uint32_t n = ((uint32_t)frame[1] << 24) | ((uint32_t)frame[2] << 16) |
                 ((uint32_t)frame[3] << 8) | (uint32_t)frame[4];
    chk += n + frame[5];
  }
  t0 = now_ns();
  for (uint64_t i = 0; i < frame_iters; ++i) {
    clobber_mem(frame);
    uint32_t n = ((uint32_t)frame[0 + 1] << 24) | ((uint32_t)frame[2] << 16) |
                 ((uint32_t)frame[3] << 8) | (uint32_t)frame[4];
    chk += n + frame[5];
  }
  t1 = now_ns();
  report("framing_decode", frame_iters, t1 - t0);

  // Fair validated single-frame check: same call shape as the angrpc loop
  // (off = 0, len = str.len(frame) = runtime total), with bounds/header/flag/
  // declared-fit validation and a checked payload-byte tap; total is runtime
  // opaque and barred from being hoisted so the validation work stays inside
  // the loop. The trivial framing_decode above performs no validation and
  // reads frame[5] unchecked.
  {
    volatile size_t vtotal = 7;
    size_t total = vtotal;
    const size_t off = 0;
    for (int i = 0; i < 2000; ++i) {
      uint64_t pk = ((uint64_t)frame[0] << 32) |
                    (((uint32_t)frame[1] << 24) | ((uint32_t)frame[2] << 16) |
                     ((uint32_t)frame[3] << 8) | (uint32_t)frame[4]);
      chk ^= pk + frame[5];
    }
    t0 = now_ns();
    for (uint64_t i = 0; i < frame_iters; ++i) {
      clobber_mem(frame);
      __asm__ __volatile__("" : "+r"(total));
      size_t len = total;
      uint64_t pk;
      if (off > total || len > total - off) {
        pk = (uint64_t)-1 << 40;
      } else if (len < 5) {
        pk = (uint64_t)-4 << 40;
      } else {
        uint8_t flag = frame[off];
        uint32_t n = ((uint32_t)frame[off + 1] << 24) |
                     ((uint32_t)frame[off + 2] << 16) |
                     ((uint32_t)frame[off + 3] << 8) |
                     (uint32_t)frame[off + 4];
        if (flag > 1) {
          pk = (uint64_t)-7 << 40;
        } else if ((uint64_t)n > len - 5) {
          pk = (uint64_t)-4 << 40;
        } else {
          pk = ((uint64_t)flag << 32) | n;
        }
      }
      uint8_t pb = (off + 5 < total) ? frame[off + 5] : 0;
      chk ^= pk + pb;
    }
    t1 = now_ns();
    report("framing_decode_checked", frame_iters, t1 - t0);
  }

  // Raw same-size memcpy floor for the large encode lanes (diagnostic only).
  {
    std::vector<char> src(1024 * 1024), dst(1024 * 1024);
    for (size_t i = 0; i < src.size(); ++i) src[i] = (char)(i & 0xff);
    const size_t sizes[2] = {65536, 1048576};
    const uint64_t iters[2] = {2000, 200};
    const char* names[2] = {"raw_memcpy_64k", "raw_memcpy_1m"};
    for (int k = 0; k < 2; ++k) {
      size_t sz = sizes[k];
      for (int i = 0; i < 50; ++i) {
        clobber_mem(src.data());
        memcpy(dst.data(), src.data(), sz);
        chk += (unsigned char)dst[0];
      }
      t0 = now_ns();
      for (uint64_t i = 0; i < iters[k]; ++i) {
        clobber_mem(src.data());
        memcpy(dst.data(), src.data(), sz);
        chk += (unsigned char)dst[0];
      }
      t1 = now_ns();
      report(names[k], iters[k], t1 - t0);
    }
  }

  // Unary protobuf+framing reference (headers/trailers not included in C++).
  benchmark::SumRequest req;
  req.set_a(1);
  req.set_b(2);
  char req_payload[64];
  size_t rlen = (size_t)req.ByteSizeLong();
  req.SerializeToArray(req_payload, (int)sizeof req_payload);
  unsigned char req_frame[5 + 64];
  req_frame[0] = 0;
  req_frame[1] = (unsigned char)(rlen >> 24);
  req_frame[2] = (unsigned char)(rlen >> 16);
  req_frame[3] = (unsigned char)(rlen >> 8);
  req_frame[4] = (unsigned char)rlen;
  memcpy(req_frame + 5, req_payload, rlen);
  benchmark::SumRequest req2;
  benchmark::SumReply rep2;
  unsigned char out_frame[5 + 64];
  for (int i = 0; i < 2000; ++i) {
    req2.Clear(); req2.ParseFromArray(req_frame + 5, (int)rlen);
    rep2.set_result(req2.a() + req2.b());
    char tmp[16]; rep2.SerializeToArray(tmp, (int)sizeof tmp);
    out_frame[0] = 0; out_frame[4] = (unsigned char)rep2.ByteSizeLong();
    memcpy(out_frame + 5, tmp, out_frame[4]);
    chk += out_frame[4];
  }
  t0 = now_ns();
  for (uint64_t i = 0; i < unary_iters; ++i) {
    clobber_mem(req_frame);
    uint32_t n = ((uint32_t)req_frame[1] << 24) | ((uint32_t)req_frame[2] << 16) |
                 ((uint32_t)req_frame[3] << 8) | (uint32_t)req_frame[4];
    req2.Clear();
    req2.ParseFromArray(req_frame + 5, (int)n);
    rep2.set_result(req2.a() + req2.b());
    char tmp[16];
    rep2.SerializeToArray(tmp, (int)sizeof tmp);
    uint32_t on = (uint32_t)rep2.ByteSizeLong();
    out_frame[0] = 0;
    out_frame[1] = (unsigned char)(on >> 24); out_frame[2] = (unsigned char)(on >> 16);
    out_frame[3] = (unsigned char)(on >> 8); out_frame[4] = (unsigned char)on;
    memcpy(out_frame + 5, tmp, on);
    chk += on + out_frame[5];
  }
  t1 = now_ns();
  report("unary_pb_frame", unary_iters, t1 - t0);

  // 100 message framing+decode+encode stream.
  std::vector<std::string> frames;
  std::vector<unsigned char> stream_buf;
  for (int i = 0; i < 100; ++i) {
    benchmark::SumReply r; r.set_result((i % 9) + 1);
    std::string raw; r.SerializeToString(&raw);
    std::string f; f.push_back(0);
    uint32_t n = (uint32_t)raw.size();
    f.push_back((char)(n >> 24)); f.push_back((char)(n >> 16));
    f.push_back((char)(n >> 8)); f.push_back((char)n);
    f += raw;
    frames.push_back(f);
    stream_buf.insert(stream_buf.end(), f.begin(), f.end());
  }
  benchmark::SumReply sr;
  unsigned char sbuf[64];
  for (int i = 0; i < 100; ++i) {
    const unsigned char* p = stream_buf.data();
    const unsigned char* end = p + stream_buf.size();
    while (p + 5 <= end) {
      uint32_t n = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) |
                   ((uint32_t)p[3] << 8) | (uint32_t)p[4];
      if ((size_t)(end - (p + 5)) < n) break;
      sr.Clear(); sr.ParseFromArray(p + 5, (int)n);
      sr.SerializeToArray(sbuf, (int)sizeof sbuf);
      chk += (unsigned char)sbuf[1];
      p += 5 + n;
    }
  }
  t0 = now_ns();
  for (uint64_t it = 0; it < stream_iters; ++it) {
    clobber_mem(stream_buf.data());
    const unsigned char* p = stream_buf.data();
    const unsigned char* end = p + stream_buf.size();
    while (p + 5 <= end) {
      uint32_t n = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) |
                   ((uint32_t)p[3] << 8) | (uint32_t)p[4];
      if ((size_t)(end - (p + 5)) < n) break;
      sr.Clear();
      sr.ParseFromArray(p + 5, (int)n);
      sr.SerializeToArray(sbuf, (int)sizeof sbuf);
      chk += (unsigned char)sbuf[1];
      p += 5 + n;
    }
  }
  t1 = now_ns();
  report("stream_100_messages", stream_iters, t1 - t0);

  g_sink ^= chk;
  printf("checksum %llu\n", (unsigned long long)chk);
  google::protobuf::ShutdownProtobufLibrary();
  return 0;
}
