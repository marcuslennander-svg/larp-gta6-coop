cmake_minimum_required(VERSION 3.20)
project(gta6coop LANGUAGES C CXX)

# Co-op 2.0 core: the in-game DLL that larp.exe loads from mods\.
# Static CRT (/MT) so the DLL needs nothing next to it.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
add_compile_options(/utf-8 /W4 /permissive- /Zc:__cplusplus)

# MinHook (BSD-2-Clause, third_party/minhook/LICENSE.txt), same copy the Rust mod used.
add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde64.c)
target_include_directories(minhook PUBLIC third_party/minhook/include)
target_compile_options(minhook PRIVATE /w)

# Pure protocol / config code: no Windows or game dependencies, unit-tested.
add_library(coopproto STATIC
    src/proto/config.cpp
    src/proto/hash.cpp
    src/proto/local_profile.cpp
    src/proto/packet.cpp
    src/proto/peer_store.cpp
    src/proto/reliable.cpp
    src/proto/world.cpp
    src/proto/world_sync.cpp)
target_include_directories(coopproto PUBLIC src)

# Session logic (handshake, state, saves): no sockets or game calls, unit-tested.
add_library(coopnet STATIC src/net/session.cpp)
target_link_libraries(coopnet PUBLIC coopproto)

# F5 menu model (pages, rows, commands): no Windows code, unit-tested.
add_library(coopui STATIC src/ui/menu.cpp)
target_link_libraries(coopui PUBLIC coopproto)

# Socket + network thread (Windows).
add_library(coopwin STATIC src/net/udp.cpp src/net/net_thread.cpp src/net/upnp.cpp)
target_link_libraries(coopwin PUBLIC coopnet ws2_32 winmm)
target_compile_options(coopwin PRIVATE /EHsc)

add_library(gta6coop SHARED
    src/dllmain.cpp
    src/util/log.cpp
    src/util/win32.cpp
    src/rage/seh.cpp
    src/rage/image.cpp
    src/rage/natives.cpp
    src/rage/wallet.cpp
    src/rage/wardrobe.cpp
    src/rage/world_scan.cpp
    src/engine/engine.cpp
    src/engine/spawner.cpp
    src/engine/player2.cpp
    src/engine/world_sync.cpp
    src/ui/overlay.cpp)
target_include_directories(gta6coop PRIVATE src)
target_link_libraries(gta6coop PRIVATE coopwin coopui minhook user32 gdi32)
set_target_properties(gta6coop PROPERTIES OUTPUT_NAME gta6coop)
target_link_options(gta6coop PRIVATE /DEBUG /OPT:REF /OPT:ICF)
target_compile_options(gta6coop PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)

add_executable(coop2_tests tests/test_main.cpp tests/test_config.cpp tests/test_hash.cpp
    tests/test_packet.cpp tests/test_playout.cpp tests/test_reliable.cpp tests/test_session.cpp tests/test_rules.cpp tests/test_profile.cpp tests/test_menu.cpp tests/test_outfit.cpp tests/test_world.cpp tests/test_upnp.cpp tests/test_world_sync.cpp)
target_link_libraries(coop2_tests PRIVATE coopwin coopui)
target_compile_definitions(coop2_tests PRIVATE "COOP_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/golden\"")
target_compile_options(coop2_tests PRIVATE /EHsc)
# Network probe: the net thread without the game, for tests against coop-bot.
add_executable(coop2_netprobe tools/netprobe.cpp)
target_link_libraries(coop2_netprobe PRIVATE coopwin)
target_compile_options(coop2_netprobe PRIVATE /EHsc)

# Overlay preview: draws the F5 menu, HUD badge and debug panel to BMP files.
add_executable(coop2_overlay_preview tools/overlay_preview.cpp src/ui/overlay.cpp)
target_include_directories(coop2_overlay_preview PRIVATE src)
target_link_libraries(coop2_overlay_preview PRIVATE coopui user32 gdi32)
target_compile_options(coop2_overlay_preview PRIVATE /EHsc)

enable_testing()
add_test(NAME coop2_tests COMMAND coop2_tests)
