cmake_minimum_required(VERSION 3.23)
project(BedrockWgc LANGUAGES CXX)
add_executable(bedrock-wgc main.cpp)
target_compile_features(bedrock-wgc PRIVATE cxx_std_20)
target_compile_definitions(bedrock-wgc PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(bedrock-wgc PRIVATE d3d11 dwmapi windowscodecs ole32 windowsapp version)

