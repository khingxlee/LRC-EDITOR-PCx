cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(LRCEditor LANGUAGES CXX)

add_executable(LRCEditor WIN32 main.cpp)
target_compile_features(LRCEditor PRIVATE cxx_std_17)
target_compile_definitions(LRCEditor PRIVATE UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(LRCEditor PRIVATE mfplay mfuuid ole32 comctl32 comdlg32 user32 gdi32)

if(MSVC)
  target_compile_options(LRCEditor PRIVATE /W3 /utf-8)
else()
  target_link_options(LRCEditor PRIVATE -municode -static)
endif()
