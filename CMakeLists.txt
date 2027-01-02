# With cmake/qnx_aarch64.toolchain.cmake (README, "Building") this builds the
# target binary, wifi_spectrum_analyzer. Without it, it builds only the host
# unit tests, e.g. cmake -S . -B build/host, or scripts/host-test.sh.

cmake_minimum_required(VERSION 3.20)

project(wifi_spectrum_analyzer
    VERSION   2.1.1
    LANGUAGES C
    DESCRIPTION "QNX RTOS Wi-Fi Spectrum Analyzer for Raspberry Pi 4"
)

# ---------------------------------------------------------------------------
# Compiler standards and warnings
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Strict warnings. -Werror can wait until the code is stable.
add_compile_options(
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wno-unused-parameter   # Allow unused params in stubs during development
)

# ---------------------------------------------------------------------------
# Portable core: every source except main.c
# ---------------------------------------------------------------------------
# The QNX executable links this library, and on a Linux host the unit tests
# (tests/) link it with a fake libwpactrl. Code that only builds on QNX is
# already behind #ifdef __QNX__ in the sources.
add_library(wsa_core STATIC
    src/wifi_scanner.c
    src/scan_parse.c
    src/channel_table.c
    src/channel_pick.c
    src/ap_ies.c
    src/score_model.c
    src/width_cache.c
    src/schedule.c
    src/channel_analyzer.c
    src/events.c
    src/thread_manager.c
    src/logger.c
    src/regdomain.c
)
target_include_directories(wsa_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
# Single source of truth for the version: project(VERSION) above.
target_compile_definitions(wsa_core PUBLIC
    APP_VERSION="${PROJECT_VERSION}"
)

# QNX has pthreads in libc, so this adds nothing there and -lpthread elsewhere.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(wsa_core PUBLIC Threads::Threads m)

if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    # libwpactrl, from the SDP's "WPA2/WPA3/IEEE 802.1X Supplicant 2.11 for
    # io-sock" package. The Quick Start image doesn't have it, so a static
    # archive would be preferred, but the SDP ships only the shared library in
    # $QNX_TARGET/aarch64le/usr/lib, which scripts/deploy.sh copies to the Pi.
    # The header is installed versioned, wpa_ctrl-2.11.h next to
    # wpa_ctrl-2.10.h, and must match the library. A version change also needs
    # the 2.11 in src/wifi_scanner.c's include, scripts/deploy.sh and the
    # warning below.
    set(WPA_SUPPLICANT_VERSION 2.11)
    find_path(WPACTRL_INCLUDE_DIR NAMES wpa_ctrl-${WPA_SUPPLICANT_VERSION}.h)
    if(NOT WPACTRL_INCLUDE_DIR)
        message(FATAL_ERROR
            "wpa_ctrl-${WPA_SUPPLICANT_VERSION}.h not found in "
            "<root>/usr/include for roots: ${CMAKE_FIND_ROOT_PATH}\n"
            "Install \"QNX SDP 8.0 Networking - WPA2/WPA3/IEEE 802.1X Supplicant "
            "${WPA_SUPPLICANT_VERSION} for use with io-sock\" from the QNX Software Center.")
    endif()
    message(STATUS "wpa_ctrl header: ${WPACTRL_INCLUDE_DIR}/wpa_ctrl-${WPA_SUPPLICANT_VERSION}.h")
    # wifi_scanner.c includes it, so the core library needs the path.
    target_include_directories(wsa_core SYSTEM PRIVATE ${WPACTRL_INCLUDE_DIR})

    find_library(WPACTRL_LIBRARY
        NAMES libwpactrl-${WPA_SUPPLICANT_VERSION}.a wpactrl-${WPA_SUPPLICANT_VERSION})
    if(NOT WPACTRL_LIBRARY)
        message(FATAL_ERROR
            "libwpactrl-${WPA_SUPPLICANT_VERSION} not found in <root>/usr/lib or "
            "<root>/lib for roots: ${CMAKE_FIND_ROOT_PATH}\n"
            "Install \"QNX SDP 8.0 Networking - WPA2/WPA3/IEEE 802.1X Supplicant "
            "${WPA_SUPPLICANT_VERSION} for use with io-sock\" from the QNX Software Center.")
    endif()
    if(WPACTRL_LIBRARY MATCHES "\\.a$")
        message(STATUS "libwpactrl: ${WPACTRL_LIBRARY} (static)")
    else()
        message(WARNING
            "libwpactrl linked dynamically (${WPACTRL_LIBRARY}). Deploy "
            "libwpactrl-2.11.so.1 to the target unless it is already installed.")
    endif()

    # ---------------------------------------------------------------------------
    # Executable target
    # ---------------------------------------------------------------------------
    add_executable(${PROJECT_NAME} src/main.c)

    # libsocket has the BSD socket API that wpa_ctrl uses, so it must come after
    # a static libwpactrl.
    target_link_libraries(${PROJECT_NAME} PRIVATE
        wsa_core
        ${WPACTRL_LIBRARY}
        socket
    )

    # ---------------------------------------------------------------------------
    # Install target (optional - for deployment scripting)
    # ---------------------------------------------------------------------------
    # Installs to /usr/local/bin on the target filesystem by default.
    # Override with: cmake --install . --prefix /opt/wifi_analyzer
    install(TARGETS ${PROJECT_NAME}
        RUNTIME DESTINATION bin
    )

else()
    # Host build: unit tests only. The QNX executable isn't built here.
    # C11 with extensions off hides POSIX declarations on glibc.
    target_compile_definitions(wsa_core PUBLIC _POSIX_C_SOURCE=200809L)
    enable_testing()
    add_subdirectory(tests)
endif()
