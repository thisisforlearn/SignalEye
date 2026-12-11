# SignalEye - Copyright (C) 2026 Vaibhav - GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(SignalEye VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -O2)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_options(-march=native)
endif()

find_package(Threads REQUIRED)

# ONNX Runtime: vendored under third_party/onnxruntime (downloaded by the
# installer / tools/fetch_deps.* into the project dir only; never system-wide).
set(ORT_DIR ${CMAKE_SOURCE_DIR}/third_party/onnxruntime)
if(WIN32)
  set(ORT_LIB ${ORT_DIR}/lib/onnxruntime.lib)
  set(ORT_DLL ${ORT_DIR}/lib/onnxruntime.dll)
elseif(UNIX)
  set(ORT_LIB ${ORT_DIR}/lib/libonnxruntime.so)
  set(ORT_DLL ${ORT_LIB})
else()
  set(ORT_LIB ${ORT_DIR}/lib/libonnxruntime.so)
  set(ORT_DLL ${ORT_LIB})
endif()

add_executable(signaleye
  src/main.cpp
  src/config.cpp
  src/tracker.cpp
  src/signal.cpp
  src/detector.cpp
  src/engine.cpp
  src/alerts.cpp
  src/lights.cpp
  src/sources.cpp
  src/server.cpp
  src/stb_impl.cpp
  src/sim/sim_scene.cpp
)
target_include_directories(signaleye PRIVATE
  src src/sim third_party third_party/onnxruntime/include)
target_link_libraries(signaleye PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(signaleye PRIVATE ws2_32)
endif()
if(EXISTS ${ORT_LIB})
  target_link_libraries(signaleye PRIVATE ${ORT_LIB})
  target_compile_definitions(signaleye PRIVATE SIGNALEYE_HAS_ONNX=1)
  if(WIN32)
    add_custom_command(TARGET signaleye POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ORT_DLL} $<TARGET_FILE_DIR:signaleye>)
  endif()
  if(UNIX AND NOT APPLE)
    set_target_properties(signaleye PROPERTIES BUILD_RPATH "$ORIGIN/../onnxruntime/lib;$ORIGIN/lib")
  endif()
else()
  target_compile_definitions(signaleye PRIVATE SIGNALEYE_HAS_ONNX=0)
  message(WARNING "ONNX Runtime not found at ${ORT_LIB} - building with simulated detector only. Run tools/fetch_deps.ps1 / .sh")
endif()

# Unit tests (no external test framework; plain asserts, fast).
add_executable(signaleye_tests
  tests/unit_tests.cpp
  src/tracker.cpp src/signal.cpp src/config.cpp src/stb_impl.cpp
  src/detector.cpp src/engine.cpp
)
target_compile_definitions(signaleye_tests PRIVATE SIGNALEYE_HAS_ONNX=0)
target_include_directories(signaleye_tests PRIVATE src src/sim third_party)
