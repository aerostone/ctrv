cmake_minimum_required(VERSION 3.18)
project(ctrv VERSION 0.1.6 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(CTRV_VERSION="${PROJECT_VERSION}")

set(CTRV_SOURCES
    src/main.cpp
    src/daemon.cpp
    src/debug_log.cpp
    src/config.cpp
    src/protocol.cpp
    src/file_transfer.cpp
    src/serial_port.cpp
)

if(WIN32)
    list(APPEND CTRV_SOURCES src/platform/windows/clipboard_win32.cpp src/platform/windows/runtime_ui_win32.cpp)
    string(REPLACE "." "," CTRV_FILEVERSION "${PROJECT_VERSION}")
    if(CTRV_FILEVERSION MATCHES "^[0-9]+,[0-9]+,[0-9]+$")
        set(CTRV_FILEVERSION "${CTRV_FILEVERSION},0")
    endif()
    # rc.in 的 StringFileInfo 引用 @CTRV_VERSION@; configure_file 只替换 CMake
    # 变量, add_compile_definitions 不会产生 CMake 变量, 所以在这里显式定义。
    set(CTRV_VERSION "${PROJECT_VERSION}")
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/ctrv.ico" CTRV_ICO_PATH)
    configure_file(resources/ctrv.rc.in ${CMAKE_CURRENT_BINARY_DIR}/ctrv.rc @ONLY)
elseif(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "macOS deployment target")
    list(APPEND CTRV_SOURCES src/platform/mac/clipboard_cocoa.mm src/platform/mac/runtime_ui_cocoa.mm)
    set_source_files_properties(src/platform/mac/clipboard_cocoa.mm src/platform/mac/runtime_ui_cocoa.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc")
else()
    find_package(X11 REQUIRED)
    find_library(XFIXES_LIBRARY Xfixes REQUIRED)
    list(APPEND CTRV_SOURCES src/platform/linux/clipboard_x11.cpp src/platform/linux/runtime_ui_x11.cpp)
endif()

add_executable(ctrv ${CTRV_SOURCES})
target_include_directories(ctrv PRIVATE include)

if(WIN32)
    # 托盘应用: 用 GUI 子系统链接 (/SUBSYSTEM:WINDOWS), 双击或登录 Run 键
    # 启动时不再弹出控制台窗口, 关窗也不会连带杀掉进程; 从终端里运行
    # 时输出仍然显示在该终端。
    set_target_properties(ctrv PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        # GUI 子系统的默认入口是 WinMainCRTStartup (需要 WinMain), 但本工程
        # 只提供 main(); 显式指定 mainCRTStartup 入口, 否则链接报
        # LNK2019 unresolved external WinMain。
        target_link_options(ctrv PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()

if(WIN32)
    target_sources(ctrv PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/ctrv.rc)
endif()

if(WIN32)
    if(MSVC)
        target_compile_options(ctrv PRIVATE /utf-8)
    endif()
    target_link_libraries(ctrv PRIVATE user32 shell32 advapi32 setupapi)
elseif(APPLE)
    target_link_libraries(ctrv PRIVATE "-framework AppKit" "-framework CoreFoundation")
else()
    target_include_directories(ctrv PRIVATE ${X11_INCLUDE_DIR})
    target_link_libraries(ctrv PRIVATE ${X11_LIBRARIES} ${XFIXES_LIBRARY} dl)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
        target_link_libraries(ctrv PRIVATE stdc++fs)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(protocol_test src/protocol.cpp tests/protocol_test.cpp)
    target_include_directories(protocol_test PRIVATE include)
    add_test(NAME protocol_test COMMAND protocol_test)

    add_executable(config_test src/config.cpp tests/config_test.cpp)
    target_include_directories(config_test PRIVATE include)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
        target_link_libraries(config_test PRIVATE stdc++fs)
    endif()
    add_test(NAME config_test COMMAND config_test)

    add_executable(file_transfer_test src/protocol.cpp src/file_transfer.cpp tests/file_transfer_test.cpp)
    target_include_directories(file_transfer_test PRIVATE include)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
        target_link_libraries(file_transfer_test PRIVATE stdc++fs)
    endif()
    add_test(NAME file_transfer_test COMMAND file_transfer_test)
    if(NOT WIN32)
        add_executable(daemon_test src/daemon.cpp tests/daemon_test.cpp)
        target_include_directories(daemon_test PRIVATE include)
        add_test(NAME daemon_test COMMAND daemon_test)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
            target_link_libraries(daemon_test PRIVATE stdc++fs)
        endif()
        set_tests_properties(daemon_test PROPERTIES TIMEOUT 60)

        add_executable(serial_port_test src/serial_port.cpp tests/serial_port_test.cpp)
        target_include_directories(serial_port_test PRIVATE include)
        target_link_libraries(serial_port_test PRIVATE util)
        add_test(NAME serial_port_test COMMAND serial_port_test)

        if(NOT APPLE)
            add_executable(autostart_test src/platform/linux/runtime_ui_x11.cpp tests/autostart_test.cpp)
            target_include_directories(autostart_test PRIVATE include ${X11_INCLUDE_DIR})
            target_link_libraries(autostart_test PRIVATE ${X11_LIBRARIES} dl)
            if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
                target_link_libraries(autostart_test PRIVATE stdc++fs)
            endif()
            add_test(NAME autostart_test COMMAND autostart_test)
        endif()
    endif()

    set_tests_properties(protocol_test config_test file_transfer_test PROPERTIES TIMEOUT 60)
    if(NOT WIN32)
        set_tests_properties(serial_port_test PROPERTIES TIMEOUT 60)
        if(NOT APPLE)
            set_tests_properties(autostart_test PROPERTIES TIMEOUT 60)
        endif()
    endif()
endif()
