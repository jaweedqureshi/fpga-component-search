VERILATOR ?= verilator
YOSYS ?= yosys
TARGET := build/obj_dir/Vrecord_comparator
RTL := rtl/record_comparator.sv
MULTI_RTL := rtl/record_comparator.sv rtl/record_bank.sv \
	rtl/search_dispatcher.sv rtl/multi_lane_engine.sv
SIM_SOURCES := sim/tb_phase1.cpp sim/record_codec.cpp sim/data_loader.cpp \
	sim/golden_model.cpp sim/verification_report.cpp
SIM_HEADERS := sim/record_types.hpp sim/record_codec.hpp sim/data_loader.hpp \
	sim/golden_model.hpp sim/verification_report.hpp
MULTI_SIM_SOURCES := sim/tb_multi_lane.cpp sim/record_codec.cpp \
	sim/data_loader.cpp sim/golden_model.cpp \
	sim/multi_lane_boundary_tests.cpp
MULTI_HEADERS := sim/record_types.hpp sim/record_codec.hpp \
	sim/data_loader.hpp sim/golden_model.hpp \
	sim/multi_lane_boundary_tests.hpp
MULTI8_TARGET := build/obj_dir/multi8/Vmulti_lane_engine
MULTI16_TARGET := build/obj_dir/multi16/Vmulti_lane_engine
DMA_SOURCES := sim/tb_dma_dispatch.cpp sim/host_dma_sim.cpp \
	sim/record_codec.cpp sim/data_loader.cpp sim/golden_model.cpp
DMA_HEADERS := sim/host_dma_sim.hpp sim/dma_contract.h sim/record_types.hpp \
	sim/record_codec.hpp sim/data_loader.hpp sim/golden_model.hpp
DMA8_TARGET := build/obj_dir/dma8/Vmulti_lane_engine
DMA16_TARGET := build/obj_dir/dma16/Vmulti_lane_engine
DMA_ARGS ?=
DEMO_SERVER_TARGET := build/obj_dir/demo_api_server
DEMO8_TARGET := build/obj_dir/demo8/Vmulti_lane_engine
DEMO16_TARGET := build/obj_dir/demo16/Vmulti_lane_engine
DEMO_SERVER_SOURCES := sim/query_api_server.cpp sim/demo_dataset.cpp \
	sim/data_loader.cpp sim/record_codec.cpp
DEMO_SERVER_HEADERS := sim/demo_dataset.h sim/record_types.hpp \
	sim/data_loader.hpp sim/record_codec.hpp sim/dma_contract.h
DEMO_WORKER_SOURCES := sim/query_api_worker.cpp sim/host_dma_sim.cpp \
	sim/record_codec.cpp sim/data_loader.cpp sim/golden_model.cpp
DEMO_WORKER_HEADERS := sim/host_dma_sim.hpp sim/dma_contract.h \
	sim/record_types.hpp sim/record_codec.hpp sim/data_loader.hpp \
	sim/golden_model.hpp
CATALOG_SIZE ?= 50000
BENCH_CATALOG ?= data/catalog_$(if $(filter 50000,$(CATALOG_SIZE)),50k,$(CATALOG_SIZE)).json
COALESCE_BATCH_CAP ?= 8
COALESCE_WINDOW_MS ?= 3
SEARCH_QUEUE_CAP ?= 256
CXX ?= c++

.PHONY: all build build-multi8 build-multi16 build-dma8 build-dma16 lint \
	synth-check synth-ice40-check yosys-stat yosys-tech \
	test test-single test-multi8 \
	test-multi16 test-multi test-dma-sim test-scale test-scale-10k test-scale-100k \
	test-multi-scale test-multi-10k test-multi-50k build-demo-api \
	run-demo-api run-demo-api-local test-demo-api generate-bench-data \
	run-bench-suite run-bench-suite-local run-batch-bench \
	run-batch-bench-local clean

all: test

build: $(TARGET)

$(TARGET): Makefile $(RTL) $(SIM_SOURCES) $(SIM_HEADERS)
	mkdir -p build
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17" --Mdir build/obj_dir \
		--top-module record_comparator $(abspath $(RTL) $(SIM_SOURCES))

test-single: build
	./$(TARGET)

build-multi8: $(MULTI8_TARGET)

$(MULTI8_TARGET): Makefile $(MULTI_RTL) $(MULTI_SIM_SOURCES) $(MULTI_HEADERS)
	mkdir -p build/obj_dir/multi8
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=8" \
		--Mdir build/obj_dir/multi8 --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(MULTI_SIM_SOURCES))

build-multi16: $(MULTI16_TARGET)

$(MULTI16_TARGET): Makefile $(MULTI_RTL) $(MULTI_SIM_SOURCES) $(MULTI_HEADERS)
	mkdir -p build/obj_dir/multi16
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=16" \
		--Mdir build/obj_dir/multi16 --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(MULTI_SIM_SOURCES))

lint:
	$(VERILATOR) --lint-only -Wall --top-module record_comparator \
		$(abspath $(RTL))
	$(VERILATOR) --lint-only -Wall --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=50000 $(abspath $(MULTI_RTL))
	$(VERILATOR) --lint-only -Wall --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=50000 $(abspath $(MULTI_RTL))

synth-check:
	@if command -v "$(YOSYS)" >/dev/null 2>&1; then \
		set -e; \
		echo "Yosys generic synthesis statistics: single-lane comparator"; \
		$(YOSYS) -p 'read_verilog -sv $(RTL); hierarchy -check -top record_comparator; proc; opt; stat'; \
		echo "Yosys generic memory statistics: 8 lanes, 50,000 records"; \
		$(YOSYS) -p 'read_verilog -sv -defer $(MULTI_RTL); chparam -set NUM_LANES 8 -set MEM_DEPTH 50000 multi_lane_engine; hierarchy -check -top multi_lane_engine; proc; opt; memory_dff; memory_collect; stat'; \
		echo "Yosys generic memory statistics: 16 lanes, 50,000 records"; \
		$(YOSYS) -p 'read_verilog -sv -defer $(MULTI_RTL); chparam -set NUM_LANES 16 -set MEM_DEPTH 50000 multi_lane_engine; hierarchy -check -top multi_lane_engine; proc; opt; memory_dff; memory_collect; stat'; \
	else \
		echo "SKIP: Yosys is unavailable; no synthesis/resource metrics were generated."; \
		echo "Run from the repository root on a host with Yosys installed:"; \
		echo "  $(YOSYS) -p 'read_verilog -sv $(RTL); hierarchy -check -top record_comparator; proc; opt; stat'"; \
		echo "  $(YOSYS) -p 'read_verilog -sv -defer $(MULTI_RTL); chparam -set NUM_LANES 8 -set MEM_DEPTH 50000 multi_lane_engine; hierarchy -check -top multi_lane_engine; proc; opt; memory_dff; memory_collect; stat'"; \
		echo "  $(YOSYS) -p 'read_verilog -sv -defer $(MULTI_RTL); chparam -set NUM_LANES 16 -set MEM_DEPTH 50000 multi_lane_engine; hierarchy -check -top multi_lane_engine; proc; opt; memory_dff; memory_collect; stat'"; \
		echo "Generic Yosys statistics are not vendor-specific BRAM mapping or timing reports."; \
	fi

yosys-stat:
	docker compose run --build --rm synth

synth-ice40-check:
	YOSYS="$(YOSYS)" sh scripts/yosys_ice40_check.sh

yosys-tech:
	docker compose run --build --rm synth make synth-ice40-check YOSYS=yosys

test-multi8: build-multi8
	./$(MULTI8_TARGET)

test-multi16: build-multi16
	./$(MULTI16_TARGET)

test-multi: test-multi8 test-multi16

build-dma8: $(DMA8_TARGET)

$(DMA8_TARGET): Makefile $(MULTI_RTL) $(DMA_SOURCES) $(DMA_HEADERS)
	mkdir -p build/obj_dir/dma8
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=8" \
		--Mdir build/obj_dir/dma8 --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(DMA_SOURCES))

build-dma16: $(DMA16_TARGET)

$(DMA16_TARGET): Makefile $(MULTI_RTL) $(DMA_SOURCES) $(DMA_HEADERS)
	mkdir -p build/obj_dir/dma16
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=16" \
		--Mdir build/obj_dir/dma16 --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(DMA_SOURCES))

test-dma-sim: $(DMA8_TARGET) $(DMA16_TARGET)
	./$(DMA8_TARGET) $(DMA_ARGS)
	./$(DMA16_TARGET) $(DMA_ARGS)

$(DEMO_SERVER_TARGET): Makefile $(DEMO_SERVER_SOURCES) $(DEMO_SERVER_HEADERS)
	mkdir -p build/obj_dir
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
		$(abspath $(DEMO_SERVER_SOURCES)) -o $(DEMO_SERVER_TARGET)

$(DEMO8_TARGET): Makefile $(MULTI_RTL) $(DEMO_WORKER_SOURCES) $(DEMO_WORKER_HEADERS)
	mkdir -p build/obj_dir/demo8
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=8" \
		--Mdir build/obj_dir/demo8 --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(DEMO_WORKER_SOURCES))

$(DEMO16_TARGET): Makefile $(MULTI_RTL) $(DEMO_WORKER_SOURCES) $(DEMO_WORKER_HEADERS)
	mkdir -p build/obj_dir/demo16
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=16" \
		--Mdir build/obj_dir/demo16 --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=100000 \
		$(abspath $(MULTI_RTL) $(DEMO_WORKER_SOURCES))

build-demo-api: $(DEMO_SERVER_TARGET) $(DEMO8_TARGET) $(DEMO16_TARGET)

run-demo-api:
	docker compose run --rm --service-ports demo-api make run-demo-api-local

run-demo-api-local: build-demo-api
	./$(DEMO_SERVER_TARGET) --port 8080 \
		--worker8 $(abspath $(DEMO8_TARGET)) \
		--worker16 $(abspath $(DEMO16_TARGET)) \
		--coalesce-batch-cap $(COALESCE_BATCH_CAP) \
		--coalesce-window-ms $(COALESCE_WINDOW_MS) \
		--search-queue-cap $(SEARCH_QUEUE_CAP)

test-demo-api: build-demo-api
	@set -eu; \
	./$(DEMO_SERVER_TARGET) --port 18080 \
		--worker8 $(abspath $(DEMO8_TARGET)) \
		--worker16 $(abspath $(DEMO16_TARGET)) \
		--coalesce-batch-cap $(COALESCE_BATCH_CAP) \
		--coalesce-window-ms $(COALESCE_WINDOW_MS) \
		--search-queue-cap $(SEARCH_QUEUE_CAP) & \
	server_pid=$$!; \
	trap 'kill -TERM "$$server_pid" 2>/dev/null || true; wait "$$server_pid" 2>/dev/null || true' EXIT INT TERM; \
	python3 scripts/demo_api_smoke.py http://127.0.0.1:18080; \
	kill -TERM "$$server_pid"; \
	wait "$$server_pid"; \
	trap - EXIT INT TERM

generate-bench-data:
	python3 scripts/generate_bench_catalog.py \
		--count $(CATALOG_SIZE) --output $(BENCH_CATALOG)

run-bench-suite:
	docker compose run --rm sim make run-bench-suite-local

run-bench-suite-local: generate-bench-data build-demo-api
	@set -eu; \
	./$(DEMO_SERVER_TARGET) --port 18081 \
		--worker8 $(abspath $(DEMO8_TARGET)) \
		--worker16 $(abspath $(DEMO16_TARGET)) \
		--coalesce-batch-cap $(COALESCE_BATCH_CAP) \
		--coalesce-window-ms $(COALESCE_WINDOW_MS) \
		--search-queue-cap $(SEARCH_QUEUE_CAP) & \
	server_pid=$$!; \
	trap 'kill -TERM "$$server_pid" 2>/dev/null || true; wait "$$server_pid" 2>/dev/null || true' EXIT INT TERM; \
	python3 sim/run_benchmark_suite.py \
		--catalog $(BENCH_CATALOG) --expected-records $(CATALOG_SIZE); \
	kill -TERM "$$server_pid"; \
	wait "$$server_pid"; \
	trap - EXIT INT TERM

run-batch-bench:
	docker compose run --rm sim make run-batch-bench-local \
		CATALOG_SIZE=100000 COALESCE_BATCH_CAP=8 COALESCE_WINDOW_MS=5

run-batch-bench-local: generate-bench-data build-demo-api
	@set -eu; \
	./$(DEMO_SERVER_TARGET) --port 18082 \
		--worker8 $(abspath $(DEMO8_TARGET)) \
		--worker16 $(abspath $(DEMO16_TARGET)) \
		--coalesce-batch-cap $(COALESCE_BATCH_CAP) \
		--coalesce-window-ms $(COALESCE_WINDOW_MS) \
		--search-queue-cap $(SEARCH_QUEUE_CAP) & \
	server_pid=$$!; \
	trap 'kill -TERM "$$server_pid" 2>/dev/null || true; wait "$$server_pid" 2>/dev/null || true' EXIT INT TERM; \
	python3 sim/run_benchmark_suite.py \
		--base-url http://127.0.0.1:18082 \
		--catalog $(BENCH_CATALOG) --expected-records $(CATALOG_SIZE) \
		--concurrency 16 \
		--report-csv reports/query_execution_100k_concurrent.csv \
		--report-summary reports/query_execution_100k_concurrent_summary.md; \
	kill -TERM "$$server_pid"; \
	wait "$$server_pid"; \
	trap - EXIT INT TERM

test: test-single test-multi test-dma-sim

test-scale: test-scale-10k test-scale-100k

test-scale-10k: build
	./$(TARGET) --scale-gen 10000

test-scale-100k: build
	./$(TARGET) --scale-gen 100000

test-multi-10k: build-multi8 build-multi16
	./$(MULTI8_TARGET) --scale-gen 10000
	./$(MULTI16_TARGET) --scale-gen 10000

test-multi-50k: build-multi8 build-multi16
	./$(MULTI8_TARGET) --scale-gen 50000
	./$(MULTI16_TARGET) --scale-gen 50000

test-multi-scale: test-multi-10k test-multi-50k

clean:
	rm -rf build/obj_dir
