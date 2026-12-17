cmake_minimum_required(VERSION 4.3)
project(BedrockMCP LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT so the payload does not depend on whatever runtime DLLs the game ships.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# The payload allocates from the game's heap (spyglass allocator.cpp), which the game may already
# have released when the payload's static destructors would run at process exit.
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/clang:-fno-c++-static-destructors>)

include(FetchContent)

set(FASTMCPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FASTMCPP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FASTMCPP_BUILD_CLI OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    fastmcpp
    GIT_REPOSITORY https://github.com/0xeb/fastmcpp.git
    GIT_TAG 3f4f9b59abb328ff943d6310b9fbc008cacc0a60 # v3.4.7
)
FetchContent_MakeAvailable(fastmcpp)

FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG c3fcafdc10146beb5919319d0683e44e3c30d537 # v1.3.4
)
FetchContent_MakeAvailable(minhook)

# Packet capture ported from spyglass (third_party/spyglass). Its headers mirror the client's
# entt 4.1 reflection layout (the commit spyglass v0.4.0 pins for the 1.26.70 line).
FetchContent_Declare(
    entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG 1dcd7aab6548786f7672ff578639188bd2f0d837
    SOURCE_SUBDIR do-not-add-subdirectory
)
FetchContent_Declare(
    expected_lite
    GIT_REPOSITORY https://github.com/martinmoene/expected-lite.git
    GIT_TAG e45e8d5f295d54efe9cace331b9e9f5efa8a84c3 # v0.9.0
    SOURCE_SUBDIR do-not-add-subdirectory
)
FetchContent_MakeAvailable(entt expected_lite)

# An object library, so allocator.cpp's operator new and delete always reach the DLL.
add_library(spyglass OBJECT
    third_party/spyglass/src/spyglass/allocator.cpp
    third_party/spyglass/src/spyglass/capture.cpp
    third_party/spyglass/src/spyglass/error.cpp
    third_party/spyglass/src/spyglass/filename.cpp
    third_party/spyglass/src/spyglass/hook.cpp
    third_party/spyglass/src/spyglass/network.cpp
    third_party/spyglass/src/spyglass/reflect.cpp
    third_party/spyglass/src/spyglass/signature.cpp
    third_party/spyglass/src/spyglass/store.cpp
)
target_include_directories(spyglass PUBLIC
    third_party/spyglass/src
    ${entt_SOURCE_DIR}/src
    ${expected_lite_SOURCE_DIR}/include)
target_link_libraries(spyglass PUBLIC nlohmann_json::nlohmann_json version)
# The client layout the bedrock/ headers are compiled for; reflection runs only on this line.
target_compile_definitions(spyglass PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX
    MINECRAFT_VERSION_MAJOR=1 MINECRAFT_VERSION_MINOR=26 MINECRAFT_VERSION_PATCH=70
    MINECRAFT_VERSION_BUILD=0 MINECRAFT_PREVIEW=0)

add_library(conduit STATIC
    third_party/conduit/src/experimental/legacy_reload.cpp
    third_party/conduit/src/core/logger.cpp
    third_party/conduit/src/minecraft/compatibility.cpp
    third_party/conduit/src/minecraft/version.cpp
    third_party/conduit/src/platform/windows/debug_overlay.cpp
    third_party/conduit/src/platform/windows/native_debug_renderer.cpp
)
target_include_directories(conduit PUBLIC third_party/conduit/src ${minhook_SOURCE_DIR}/include)
target_link_libraries(conduit PUBLIC minhook version d3d11 dxgi)
target_compile_definitions(conduit PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_library(bedrock_mcp SHARED
    src/payload/dllmain.cpp
    src/payload/config.cpp
    src/payload/game_window.cpp
    src/payload/input.cpp
    src/payload/feed.cpp
    src/payload/cursor.cpp
    src/payload/gamepad.cpp
    src/payload/sigscan.cpp
    src/payload/capture.cpp
    src/payload/swapchain_capture.cpp
    src/payload/ui.cpp
    src/payload/packets.cpp
    src/payload/options.cpp
    src/payload/chat.cpp
    src/payload/oreui.cpp
    src/payload/builds.cpp
    src/payload/tool_descriptions.cpp
    src/payload/tool_args.cpp
)
target_link_libraries(bedrock_mcp PRIVATE
    conduit
    spyglass
    fastmcpp_core
    minhook
    d3d11 d3d12 dxgi windowscodecs runtimeobject
    ole32 oleaut32 shell32 crypt32 psapi)
target_include_directories(bedrock_mcp PRIVATE ${minhook_SOURCE_DIR}/include)
# windows.h would otherwise pull in winsock.h, which conflicts with httplib's winsock2.h.
target_compile_definitions(bedrock_mcp PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

# The payload reports this version (ping, the MCP server info): git describe, or "dev".
find_package(Git QUIET)
set(BEDROCK_MCP_VERSION "dev")
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --always --dirty
                    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                    OUTPUT_VARIABLE BEDROCK_MCP_GIT_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET RESULT_VARIABLE BEDROCK_MCP_GIT_RESULT)
    if(BEDROCK_MCP_GIT_RESULT EQUAL 0 AND BEDROCK_MCP_GIT_VERSION)
        set(BEDROCK_MCP_VERSION "${BEDROCK_MCP_GIT_VERSION}")
    endif()
endif()
target_compile_definitions(bedrock_mcp PRIVATE BEDROCK_MCP_VERSION="${BEDROCK_MCP_VERSION}")

add_executable(bedrock_mcp_injector src/injector/main.cpp)
target_link_libraries(bedrock_mcp_injector PRIVATE advapi32)

# Unit tests for the parts that need no game (argument checks, schemas, quoting).
option(BEDROCK_MCP_TESTS "Build the unit tests" ON)
if(BEDROCK_MCP_TESTS)
    enable_testing()
    add_executable(bedrock_mcp_tests tests/tool_args_test.cpp src/payload/tool_args.cpp)
    target_include_directories(bedrock_mcp_tests PRIVATE src/payload)
    target_link_libraries(bedrock_mcp_tests PRIVATE nlohmann_json::nlohmann_json)
    add_test(NAME tool_args COMMAND bedrock_mcp_tests)
    add_executable(mouse_filter_tests tests/mouse_filter_test.cpp)
    target_include_directories(mouse_filter_tests PRIVATE src/payload)
    add_test(NAME mouse_filter COMMAND mouse_filter_tests)
endif()
