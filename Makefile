VERILATOR ?= verilator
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

.PHONY: all build build-multi8 build-multi16 lint test test-single test-multi8 \
	test-multi16 test-multi test-scale test-scale-10k test-scale-100k \
	test-multi-scale test-multi-10k test-multi-50k clean

all: test

build: $(TARGET)

$(TARGET): $(RTL) $(SIM_SOURCES) $(SIM_HEADERS)
	mkdir -p build
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17" --Mdir build/obj_dir \
		--top-module record_comparator $(abspath $(RTL) $(SIM_SOURCES))

test-single: build
	./$(TARGET)

build-multi8: $(MULTI8_TARGET)

$(MULTI8_TARGET): $(MULTI_RTL) $(MULTI_SIM_SOURCES) $(MULTI_HEADERS)
	mkdir -p build/obj_dir/multi8
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=8" \
		--Mdir build/obj_dir/multi8 --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=50000 \
		$(abspath $(MULTI_RTL) $(MULTI_SIM_SOURCES))

build-multi16: $(MULTI16_TARGET)

$(MULTI16_TARGET): $(MULTI_RTL) $(MULTI_SIM_SOURCES) $(MULTI_HEADERS)
	mkdir -p build/obj_dir/multi16
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17 -DMULTI_LANES=16" \
		--Mdir build/obj_dir/multi16 --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=50000 \
		$(abspath $(MULTI_RTL) $(MULTI_SIM_SOURCES))

lint:
	$(VERILATOR) --lint-only -Wall --top-module record_comparator \
		$(abspath $(RTL))
	$(VERILATOR) --lint-only -Wall --top-module multi_lane_engine \
		-GNUM_LANES=8 -GMEM_DEPTH=50000 $(abspath $(MULTI_RTL))
	$(VERILATOR) --lint-only -Wall --top-module multi_lane_engine \
		-GNUM_LANES=16 -GMEM_DEPTH=50000 $(abspath $(MULTI_RTL))

test-multi8: build-multi8
	./$(MULTI8_TARGET)

test-multi16: build-multi16
	./$(MULTI16_TARGET)

test-multi: test-multi8 test-multi16

test: test-single test-multi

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
