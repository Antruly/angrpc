// C++ libprotobuf 3.21.12 oracle for angrpc protobuf differential tests.
// Usage: pb_oracle <message-full-name> <cases-file>
// Cases file: u32le count, then repeated (u32le len, bytes).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "benchmark.pb.h"
#include "complex.pb.h"
#include "proto2.pb.h"

static bool read_file(const char* path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return true;
}

static uint32_t rd32(const unsigned char* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void print_hex(const std::string& s) {
  static const char* d = "0123456789abcdef";
  std::string h;
  h.reserve(s.size() * 2);
  for (unsigned char c : s) { h.push_back(d[c >> 4]); h.push_back(d[c & 15]); }
  fputs(h.c_str(), stdout);
}

template <typename T>
static void run_cases(const std::string& data) {
  const unsigned char* p = (const unsigned char*)data.data();
  size_t n = data.size();
  if (n < 4) return;
  uint32_t count = rd32(p);
  size_t pos = 4;
  for (uint32_t i = 0; i < count && pos + 4 <= n; ++i) {
    uint32_t len = rd32(p + pos);
    pos += 4;
    if (pos + len > n) len = (uint32_t)(n - pos);
    T msg;
    bool ok = msg.ParseFromArray(p + pos, (int)len);
    if (ok && !msg.IsInitialized()) ok = false;
    pos += len;
    printf("case %u code %d\n", i, ok ? 0 : 1);
    if (ok) {
      std::string enc;
      msg.SerializeToString(&enc);
      printf("enc ");
      print_hex(enc);
      printf(" size %zu\n", enc.size());
    }
  }
  printf("done\n");
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <message> <cases>\n", argv[0]);
    return 2;
  }
  std::string data;
  if (!read_file(argv[2], data)) {
    fprintf(stderr, "cannot read cases\n");
    return 2;
  }
  std::string m = argv[1];
  if (m == "test.Complex") run_cases<test::Complex>(data);
  else if (m == "test.Scalars") run_cases<test::Scalars>(data);
  else if (m == "test.Inner") run_cases<test::Inner>(data);
  else if (m == "test.Empty") run_cases<test::Empty>(data);
  else if (m == "test.DeepChain") run_cases<test::DeepChain>(data);
  else if (m == "t2.P2") run_cases<t2::P2>(data);
  else if (m == "benchmark.SumRequest") run_cases<benchmark::SumRequest>(data);
  else if (m == "benchmark.SumReply") run_cases<benchmark::SumReply>(data);
  else if (m == "benchmark.StreamRequest") run_cases<benchmark::StreamRequest>(data);
  else { fprintf(stderr, "unknown message %s\n", m.c_str()); return 2; }
  return 0;
}
