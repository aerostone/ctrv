CXX ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -Iinclude -DCTRV_VERSION=\"0.1.6\"

ifeq ($(OS),Windows_NT)
PLATFORM_SOURCE := src/platform/windows/clipboard_win32.cpp
PLATFORM_LIBS := -luser32 -lshell32
RUNTIME_SOURCE := src/platform/windows/runtime_ui_win32.cpp
RUNTIME_LIBS := -ladvapi32 -lshell32 -luser32 -lsetupapi
FS_LIBS :=
OBJCXXFLAGS :=
else
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
PLATFORM_SOURCE := src/platform/mac/clipboard_cocoa.mm
PLATFORM_LIBS := -framework AppKit -framework CoreFoundation
RUNTIME_SOURCE := src/platform/mac/runtime_ui_cocoa.mm
RUNTIME_LIBS :=
FS_LIBS :=
OBJCXXFLAGS := -fobjc-arc
else
PLATFORM_SOURCE := src/platform/linux/clipboard_x11.cpp
CPPFLAGS += $(shell pkg-config --cflags x11 xfixes)
PLATFORM_LIBS := $(shell pkg-config --libs x11 xfixes) -lstdc++fs
RUNTIME_SOURCE := src/platform/linux/runtime_ui_x11.cpp
RUNTIME_LIBS := $(shell pkg-config --libs x11) -ldl
FS_LIBS := -lstdc++fs
OBJCXXFLAGS :=
endif
endif

APP_SOURCES := src/main.cpp src/daemon.cpp src/debug_log.cpp src/config.cpp src/protocol.cpp src/file_transfer.cpp src/serial_port.cpp $(PLATFORM_SOURCE) $(RUNTIME_SOURCE)

.PHONY: all test clean

all: build/ctrv build/protocol_test build/file_transfer_test build/config_test

build:
	mkdir -p $@

build/protocol_test: src/protocol.cpp tests/protocol_test.cpp include/ctrv/protocol.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/protocol.cpp tests/protocol_test.cpp -o $@

build/file_transfer_test: src/protocol.cpp src/file_transfer.cpp tests/file_transfer_test.cpp include/ctrv/file_transfer.hpp include/ctrv/protocol.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/protocol.cpp src/file_transfer.cpp tests/file_transfer_test.cpp $(PLATFORM_LIBS) -o $@

build/config_test: src/config.cpp src/serial_port.cpp tests/config_test.cpp include/ctrv/config.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/config.cpp src/serial_port.cpp tests/config_test.cpp $(FS_LIBS) -o $@

ifneq ($(OS),Windows_NT)
all: build/serial_port_test build/daemon_test
build/daemon_test: src/daemon.cpp tests/daemon_test.cpp include/ctrv/daemon.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/daemon.cpp tests/daemon_test.cpp $(FS_LIBS) -o $@
build/serial_port_test: src/serial_port.cpp tests/serial_port_test.cpp include/ctrv/serial_port.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/serial_port.cpp tests/serial_port_test.cpp -lutil $(FS_LIBS) -o $@
ifeq ($(UNAME_S),Linux)
all: build/autostart_test
build/autostart_test: src/platform/linux/runtime_ui_x11.cpp tests/autostart_test.cpp include/ctrv/runtime_ui.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/platform/linux/runtime_ui_x11.cpp tests/autostart_test.cpp $(RUNTIME_LIBS) $(PLATFORM_LIBS) $(FS_LIBS) -o $@
endif
endif

build/ctrv: $(APP_SOURCES) include/ctrv/protocol.hpp include/ctrv/serial_port.hpp include/ctrv/clipboard.hpp include/ctrv/file_transfer.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(OBJCXXFLAGS) $(APP_SOURCES) $(PLATFORM_LIBS) $(RUNTIME_LIBS) -o $@

test: build/protocol_test build/file_transfer_test build/config_test
	./build/protocol_test
	./build/file_transfer_test
	./build/config_test
	if [ -x build/serial_port_test ]; then ./build/serial_port_test; fi
	if [ -x build/daemon_test ]; then ./build/daemon_test; fi
	if [ -x build/autostart_test ]; then ./build/autostart_test; fi

clean:
	rm -rf build
