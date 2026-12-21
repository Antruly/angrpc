ANLANGC ?= /home/zwy/projects/wsrpc-refs/toolchain/anlangc
ANLANG_STD ?= /home/zwy/projects/wsrpc-refs/toolchain/std
ANLANG_CLANG ?= $(CURDIR)/scripts/clang_o3.sh
ANLANG_RT ?= /home/zwy/projects/AnLangCode/build/libanlangrt.a
PROTOBUF_DIR ?= /home/zwy/projects/wsrpc-refs/protobuf
PROTOC ?= $(PROTOBUF_DIR)/usr/bin/protoc
PROTO_LIB := $(PROTOBUF_DIR)/usr/lib/x86_64-linux-gnu
PROTO_PY := $(PROTOBUF_DIR)/usr/lib/python3/dist-packages
CC := clang
CXX := clang++
PYTHON ?= /usr/bin/python3.12
ANHTTP2_DIR ?= /home/zwy/projects/anhttp2
ANHTTP2_INC := $(ANHTTP2_DIR)/include
ANHTTP2_LIBDIR := $(ANHTTP2_DIR)/build

export ANLANG_INCLUDE_PATH := $(ANLANG_STD)
export ANLANG_CLANG

BUILD := build
JOBS ?= 2
LIBSRC := src/capi.anl src/model.anl src/wire.anl src/grpc_meta.anl \
          src/grpc_status.anl src/grpc_headers.anl src/grpc_frame.anl \
          src/grpc_call.anl src/pb.anl src/schema.anl src/float_bits.anl

.PHONY: all prepare build build-baseline schemas pb-oracle build-bench check fmt test pb-test grpc-test logic-test bench lib transport-lib capi-smoke capi-test capi-full-test h2-test bench-capi bench-full clean

all: build

prepare:
	@mkdir -p $(BUILD)
	@if [ ! -f $(BUILD)/libanlangrt.a ] && [ -f "$(ANLANG_RT)" ]; then cp "$(ANLANG_RT)" $(BUILD)/libanlangrt.a; fi

build: prepare
	$(ANLANGC) build --cpu native src/main.anl -o $(BUILD)/angrpc
	$(ANLANGC) build --cpu native tests/logic_test.anl -o $(BUILD)/logic_test
	$(ANLANGC) build --cpu native tests/logic_pb_test.anl -o $(BUILD)/logic_pb_test
	$(ANLANGC) build --cpu native tests/pb_driver.anl -o $(BUILD)/pb_driver
	$(ANLANGC) build --cpu native tests/grpc_driver.anl -o $(BUILD)/grpc_driver

build-baseline: prepare
	$(ANLANGC) build --cpu baseline src/main.anl -o $(BUILD)/angrpc_baseline
	$(ANLANGC) build --cpu baseline tests/bench/bench_angrpc.anl -o $(BUILD)/bench_angrpc_baseline

schemas: prepare
	@mkdir -p $(BUILD)/schemas $(BUILD)/cpp
	@for p in tests/proto/*.proto; do \
	  n=$$(basename $$p .proto); \
	  LD_LIBRARY_PATH=$(PROTO_LIB):$$LD_LIBRARY_PATH $(PROTOC) -Itests/proto --include_imports \
	    --descriptor_set_out=$(BUILD)/schemas/$$n.pb $$p || exit 1; \
	  LD_LIBRARY_PATH=$(PROTO_LIB):$$LD_LIBRARY_PATH $(PROTOC) -Itests/proto \
	    --cpp_out=$(BUILD)/cpp $$p || exit 1; \
	done

pb-oracle: schemas
	$(CXX) -O2 -std=c++17 -I$(PROTOBUF_DIR)/usr/include -I$(BUILD)/cpp \
	  tests/cpp/pb_oracle.cpp $(BUILD)/cpp/benchmark.pb.cc \
	  $(BUILD)/cpp/complex.pb.cc $(BUILD)/cpp/proto2.pb.cc \
	  -L$(PROTO_LIB) -lprotobuf -lz -lpthread -o $(BUILD)/pb_oracle

build-bench: schemas prepare
	$(CXX) -O3 -march=native -std=c++17 -I$(PROTOBUF_DIR)/usr/include -I$(BUILD)/cpp \
	  tests/bench/bench_pb.cpp $(BUILD)/cpp/benchmark.pb.cc $(BUILD)/cpp/complex.pb.cc \
	  -L$(PROTO_LIB) -lprotobuf -lz -lpthread -o $(BUILD)/bench_pb
	$(ANLANGC) build --cpu native tests/bench/bench_angrpc.anl -o $(BUILD)/bench_angrpc
	$(ANLANGC) build --cpu baseline tests/bench/bench_angrpc.anl -o $(BUILD)/bench_angrpc_baseline

check:
	$(ANLANGC) check src/main.anl
	$(ANLANGC) check tests/logic_test.anl
	$(ANLANGC) check tests/logic_pb_test.anl
	$(ANLANGC) check tests/pb_driver.anl
	$(ANLANGC) check tests/grpc_driver.anl
	$(ANLANGC) check tests/bench/bench_angrpc.anl
	$(ANLANGC) check src/capi.anl

fmt: prepare
	@for f in src/*.anl tests/*.anl tests/bench/*.anl; do \
	  $(ANLANGC) fmt "$$f" "$(BUILD)/fmt_$$(basename $$f)" || exit 1; \
	done

logic-test: build schemas
	ulimit -S -v 4194304 2>/dev/null || true; timeout 30 ./$(BUILD)/logic_test
	ulimit -S -v 4194304 2>/dev/null || true; timeout 30 ./$(BUILD)/logic_pb_test

pb-test: build schemas
	ulimit -S -v 4194304 2>/dev/null || true; timeout 180 $(PYTHON) tests/pb_test.py

grpc-test: build schemas
	ulimit -S -v 4194304 2>/dev/null || true; timeout 180 $(PYTHON) tests/grpc_test.py

test: logic-test pb-test grpc-test

lib: $(BUILD)/libangrpc.so

$(BUILD)/libangrpc.so: $(LIBSRC) include/angrpc.h | prepare
	$(ANLANGC) build --shared --cpu native src/capi.anl -o $@

capi-smoke: lib
	ulimit -S -v 2000000 2>/dev/null || true; timeout 60 $(PYTHON) tests/capi_smoke.py

capi-test: lib capi-smoke
	@if command -v $(CC) >/dev/null 2>&1; then \
		$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests/capi_c_smoke.c \
			-L$(BUILD) -langrpc -Wl,-rpath,'$$ORIGIN' -o $(BUILD)/capi_c_smoke && \
		(ulimit -S -v 2000000 2>/dev/null || true; timeout 60 ./$(BUILD)/capi_c_smoke); \
	else \
		echo "capi-test: C compiler '$(CC)' not found; skipped C smoke"; \
	fi

capi-full-test: lib schemas
	ulimit -S -v 2000000 2>/dev/null || true; timeout 120 $(PYTHON) tests/capi_full_smoke.py
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests/capi_full_c_smoke.c \
		-L$(BUILD) -langrpc -Wl,-rpath,'$$ORIGIN' -o $(BUILD)/capi_full_c_smoke && \
		(ulimit -S -v 2000000 2>/dev/null || true; timeout 60 ./$(BUILD)/capi_full_c_smoke)

TRANSPORT_SRC := src/transport/angrpc_transport.cpp src/transport/angrpc_grpc_h2.cpp
transport-lib: $(BUILD)/libangrpc_transport.so

$(BUILD)/libangrpc_transport.so: $(TRANSPORT_SRC) include/angrpc_transport.h include/angrpc_h2.h $(BUILD)/libangrpc.so | prepare
	@test -f $(ANHTTP2_LIBDIR)/libanhttp2.so || { echo "missing $(ANHTTP2_LIBDIR)/libanhttp2.so; build anhttp2 first"; exit 1; }
	$(CXX) -O2 -std=c++17 -fPIC -shared -Iinclude -I$(ANHTTP2_INC) $(TRANSPORT_SRC) \
		-L$(BUILD) -langrpc -L$(ANHTTP2_LIBDIR) -lanhttp2 \
		-Wl,-rpath,'$$ORIGIN:$(ANHTTP2_LIBDIR)' -o $@

H2_SERVER_BIN := $(BUILD)/h2_server
$(H2_SERVER_BIN): tests/h2/h2_server.cpp $(BUILD)/libangrpc_transport.so $(BUILD)/libangrpc.so include/angrpc.h include/angrpc_h2.h include/angrpc_transport.h | prepare
	$(CXX) -O2 -std=c++17 -Iinclude tests/h2/h2_server.cpp \
		-L$(BUILD) -langrpc_transport -langrpc -lssl -lcrypto -Wl,-rpath,'$$ORIGIN' -o $@

H2_BIN := $(BUILD)/h2_e2e
$(H2_BIN): tests/h2/h2_e2e.cpp $(BUILD)/libangrpc_transport.so $(BUILD)/libangrpc.so include/angrpc.h include/angrpc_h2.h include/angrpc_transport.h | prepare
	$(CXX) -O2 -std=c++17 -Iinclude tests/h2/h2_e2e.cpp \
		-L$(BUILD) -langrpc_transport -langrpc -lssl -lcrypto -Wl,-rpath,'$$ORIGIN' -o $@

h2-test: $(H2_BIN) $(H2_SERVER_BIN) schemas
	ulimit -S -v 2000000 2>/dev/null || true; timeout 120 ./$(H2_BIN)
	ulimit -S -v 2000000 2>/dev/null || true; timeout 120 $(PYTHON) tests/h2/curl_h2_test.py

BENCH_FULL_BIN := $(BUILD)/bench_full
$(BENCH_FULL_BIN): tests/bench/bench_full.cpp $(BUILD)/libangrpc_transport.so $(BUILD)/libangrpc.so include/angrpc.h include/angrpc_h2.h include/angrpc_transport.h | prepare
	$(CXX) -O3 -march=native -std=c++17 -Iinclude tests/bench/bench_full.cpp \
		-L$(BUILD) -langrpc_transport -langrpc -Wl,-rpath,'$$ORIGIN' -o $@

bench-full: $(BENCH_FULL_BIN)
	ulimit -S -v 2000000 2>/dev/null || true; timeout 300 $(PYTHON) tests/bench/run_full_bench.py

bench: build build-bench
	./tests/bench/run_bench.sh

bench-capi: lib $(BUILD)/bench_capi
	ulimit -S -v 2000000 2>/dev/null || true; timeout 120 $(PYTHON) tests/bench/bench_capi.py

$(BUILD)/libbench_callfloor.so: tests/bench/capi_callfloor.c | prepare
	$(CC) -std=c11 -O3 -march=native -fPIC -shared tests/bench/capi_callfloor.c -o $@

$(BUILD)/bench_capi: include/angrpc.h tests/bench/bench_capi.c $(BUILD)/libangrpc.so $(BUILD)/libbench_callfloor.so
	$(CC) -std=c11 -O3 -march=native -Iinclude tests/bench/bench_capi.c \
		-L$(BUILD) -langrpc -lbench_callfloor -Wl,-rpath,'$$ORIGIN' -o $@

clean:
	rm -rf $(BUILD)
