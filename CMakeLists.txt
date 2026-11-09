cmake_minimum_required(VERSION 3.20)
project(blackbox VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN 1)

# RPATH configuration
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH "/usr/local/lib")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

option(BLACKBOX_BUILD_TESTS "Build unit tests and benchmarks" ON)

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    /usr/local/include
)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(SentinelCenturyPillars QUIET PATHS /usr/local/lib/cmake/SentinelCenturyPillars)
message(STATUS "[blackbox] Century Pillars SDK Found: ${SentinelCenturyPillars_FOUND}")
find_library(XINFER_LIB xinfer REQUIRED PATHS /usr/local/lib /usr/lib)
find_library(SQLITE3_LIB sqlite3 REQUIRED)
find_library(XDP_LIB xdp PATHS /usr/local/lib /usr/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu REQUIRED)

find_package(OpenVINO QUIET)
if(OpenVINO_FOUND)
    message(STATUS "[blackbox] OpenVINO found: ${OpenVINO_VERSION}")
    include_directories(${OpenVINO_INCLUDE_DIRS})
endif()

set(LIBBLACKBOX_SOURCES
    src/engine_instance.cpp
    src/hardware/hardware_identity.cpp
    src/ai/ai_manager.cpp
    src/ai/network_detector.cpp
    src/ai/vision_detector.cpp
    src/correlator/rules_engine.cpp
    src/correlator/threat_scorer.cpp
    src/mitigation/ebpf_blocker.cpp
    src/mitigation/process_killer.cpp
    src/mitigation/gpio_relay.cpp
    src/storage/ring_buffer.cpp
    src/storage/database.cpp
    src/ingest/network_ingest.cpp
    src/ingest/log_ingest.cpp
    src/ingest/vision_ingest.cpp
    src/api/http_server.cpp
    src/api/websocket.cpp
    src/ingest/af_xdp_engine.cpp
)

add_library(blackbox SHARED ${LIBBLACKBOX_SOURCES})
add_library(blackbox::blackbox ALIAS blackbox)
target_compile_definitions(blackbox PRIVATE BLACKBOX_EXPORTS)

target_link_libraries(blackbox PUBLIC
    bpf
    elf
    z
    ${XDP_LIB}
    Threads::Threads
    ${XINFER_LIB}
    ${SQLITE3_LIB}
    OpenSSL::Crypto
)

if(OpenVINO_FOUND)
    target_link_libraries(blackbox PUBLIC openvino::runtime)
endif()

set_target_properties(blackbox PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION 1
    OUTPUT_NAME "blackbox"
)

add_executable(blackbox_daemon src/main.cpp)
target_link_libraries(blackbox_daemon PRIVATE
    blackbox::blackbox
    bpf
    elf
    ${XDP_LIB}
)

if(BLACKBOX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)

    add_executable(test_xdp_offload_p01 examples/test_xdp_offload_p01.cpp)
    add_test(NAME TestXdpOffloadP01 COMMAND test_xdp_offload_p01)

    add_executable(test_core_pillars_p08_p11 examples/test_core_pillars_p08_p11.cpp)
    if(SentinelCenturyPillars_FOUND)
        target_link_libraries(test_core_pillars_p08_p11 PRIVATE SentinelCenturyPillars::sentinel_century_pillars)
        target_compile_definitions(test_core_pillars_p08_p11 PRIVATE SENTINEL_HAS_CENTURY_PILLARS=1)
    endif()
    add_test(NAME TestCorePillarsP08P11 COMMAND test_core_pillars_p08_p11)
endif()

install(TARGETS blackbox DESTINATION /usr/local/lib)
install(DIRECTORY include/blackbox DESTINATION /usr/local/include)

add_executable(test_af_xdp examples/test_af_xdp.cpp)
target_link_libraries(test_af_xdp PRIVATE
    blackbox::blackbox
    ${XDP_LIB}
    bpf
    Threads::Threads
)

add_executable(test_af_xdp_live examples/test_af_xdp_live.cpp)
target_link_libraries(test_af_xdp_live PRIVATE
    blackbox::blackbox
    ${XDP_LIB}
    bpf
    Threads::Threads
)

# ===================================================================
# IN-KERNEL eBPF COMPILATION PIPELINE (xdp_drop.o & live_sbom.o)
# ===================================================================
find_program(CLANG_EXECUTABLE clang REQUIRED)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(BPF_TARGET_ARCH "arm64")
    set(MULTIARCH_INCLUDE "/usr/include/aarch64-linux-gnu")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")
    set(BPF_TARGET_ARCH "x86")
    set(MULTIARCH_INCLUDE "/usr/include/x86_64-linux-gnu")
else()
    set(BPF_TARGET_ARCH "x86")
    set(MULTIARCH_INCLUDE "/usr/include/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
endif()

set(BPF_CFLAGS -O2 -g -target bpf -D__TARGET_ARCH_${BPF_TARGET_ARCH} -I${CMAKE_CURRENT_SOURCE_DIR}/src/mitigation)
if(EXISTS "${MULTIARCH_INCLUDE}")
    list(APPEND BPF_CFLAGS -I${MULTIARCH_INCLUDE})
endif()

set(XDP_DROP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/mitigation/xdp_drop.c)
set(XDP_DROP_OBJ ${CMAKE_CURRENT_BINARY_DIR}/xdp_drop.o)

add_custom_command(
    OUTPUT ${XDP_DROP_OBJ}
    COMMAND ${CLANG_EXECUTABLE} ${BPF_CFLAGS} -c ${XDP_DROP_SRC} -o ${XDP_DROP_OBJ}
    DEPENDS ${XDP_DROP_SRC}
    COMMENT "[eBPF Pipeline] Compiling in-kernel XDP filter (${BPF_TARGET_ARCH}): xdp_drop.o"
)

set(LIVE_SBOM_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/mitigation/live_sbom.c)
set(LIVE_SBOM_OBJ ${CMAKE_CURRENT_BINARY_DIR}/live_sbom.o)

if(EXISTS ${LIVE_SBOM_SRC})
    add_custom_command(
        OUTPUT ${LIVE_SBOM_OBJ}
        COMMAND ${CLANG_EXECUTABLE} ${BPF_CFLAGS} -c ${LIVE_SBOM_SRC} -o ${LIVE_SBOM_OBJ}
        DEPENDS ${LIVE_SBOM_SRC}
        COMMENT "[eBPF Pipeline] Compiling in-kernel Live-SBOM tracepoint (${BPF_TARGET_ARCH}): live_sbom.o"
    )
    add_custom_target(ebpf_all ALL DEPENDS ${XDP_DROP_OBJ} ${LIVE_SBOM_OBJ})
    install(FILES ${LIVE_SBOM_OBJ} DESTINATION /etc/sentinel)
    install(FILES ${LIVE_SBOM_OBJ} DESTINATION /usr/local/lib/blackbox)
else()
    add_custom_target(ebpf_all ALL DEPENDS ${XDP_DROP_OBJ})
endif()

install(FILES ${XDP_DROP_OBJ} DESTINATION /etc/sentinel)
install(FILES ${XDP_DROP_OBJ} DESTINATION /usr/local/lib/blackbox)