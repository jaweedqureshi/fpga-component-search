VERILATOR ?= verilator
TARGET := build/obj_dir/Vrecord_comparator
RTL := rtl/record_comparator.sv
SIM_SOURCES := sim/tb_phase1.cpp sim/record_codec.cpp sim/data_loader.cpp \
	sim/golden_model.cpp sim/verification_report.cpp
SIM_HEADERS := sim/record_types.hpp sim/record_codec.hpp sim/data_loader.hpp \
	sim/golden_model.hpp sim/verification_report.hpp

.PHONY: all build test test-scale test-scale-10k test-scale-100k clean

all: test

build: $(TARGET)

$(TARGET): $(RTL) $(SIM_SOURCES) $(SIM_HEADERS)
	mkdir -p build
	$(VERILATOR) --cc --exe --build --x-assign fast --x-initial unique -Wall \
		-Wno-DECLFILENAME -O3 -CFLAGS "-std=c++17" --Mdir build/obj_dir \
		--top-module record_comparator $(abspath $(RTL) $(SIM_SOURCES))

test: build
	./$(TARGET)

test-scale: test-scale-10k test-scale-100k

test-scale-10k: build
	./$(TARGET) --scale-gen 10000

test-scale-100k: build
	./$(TARGET) --scale-gen 100000

clean:
	rm -rf build/obj_dir
