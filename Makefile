CXX := g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -Iinclude

.PHONY: all test clean

all: build/demo

build:
	mkdir -p build

build/demo: src/main.cpp include/ring_buffer.hpp include/codec.hpp include/watchdog.hpp | build
	$(CXX) $(CXXFLAGS) src/main.cpp -o build/demo

build/test_telemetry: tests/test_telemetry.cpp include/ring_buffer.hpp include/codec.hpp include/watchdog.hpp | build
	$(CXX) $(CXXFLAGS) tests/test_telemetry.cpp -o build/test_telemetry

test: build/test_telemetry
	./build/test_telemetry

clean:
	rm -rf build
