cmake_minimum_required(VERSION 3.16)

# CMP0091 (CMake 3.15+): select the MSVC runtime via
# CMAKE_MSVC_RUNTIME_LIBRARY instead of editing /MD /MT flags by hand.
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

project(model-router C CXX)

# C++17 only, no compiler extensions: builds with MSVC v142
# (Visual Studio 2019), Intel oneAPI DPC++/C++ (icx-cl / icpx),
# GCC and Clang. No SYCL is used, so no -fsycl is needed; the Intel
# compiler is used as a plain C++17 host compiler.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(MODEL_ROUTER_STATIC_RUNTIME
       "Link the static MSVC runtime (/MT) on Windows" OFF)
if(MODEL_ROUTER_STATIC_RUNTIME AND MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Warning / conformance flags per compiler family. icx-cl presents an
# MSVC-compatible front end (CMAKE_CXX_SIMULATE_ID=MSVC) and accepts
# MSVC-style flags; icpx is Clang-style.
if(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
  # /permissive- : standards-conforming mode (VS2019 default is laxer)
  # /Zc:__cplusplus : report the real __cplusplus value
  # /utf-8 : sources and execution charset are UTF-8 (Japanese text)
  add_compile_options(/W4 /permissive- /Zc:__cplusplus /utf-8)
else()
  add_compile_options(-Wall -Wextra)
endif()

# windows.h defines min/max macros unless NOMINMAX is set; they
# break std::min/std::max (e.g. src/http.cpp). Define it for every
# target so headers that pull in windows.h indirectly (winsock2.h)
# are covered too. The .cpp files that include
# windows.h/winsock2.h also define it before the include, so a
# build that does not go through this CMakeLists still works.
if(WIN32)
  add_compile_definitions(NOMINMAX)
endif()

find_package(Threads REQUIRED)

add_library(router-core
  src/json.cpp
  src/http.cpp
  src/process.cpp
  src/router_server.cpp
  src/backend.cpp
  src/switcher.cpp
  src/arc.cpp
  src/compactor.cpp
  src/config.cpp
  src/openai.cpp)
target_include_directories(router-core PUBLIC include)
# Threads are std::thread when introduced; link the platform support
# library through CMake instead of using platform thread APIs.
target_link_libraries(router-core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(router-core PUBLIC ws2_32)
endif()

# Optional SQLite: if the amalgamation sources are placed in
# third_party/sqlite3/ (sqlite3.c + sqlite3.h), build them together
# with FTS5 enabled. Without them, build without SQLite and search
# falls back to scanning. The sources themselves are not committed.
set(MODEL_ROUTER_SQLITE3_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite3")
if(EXISTS "${MODEL_ROUTER_SQLITE3_DIR}/sqlite3.c"
   AND EXISTS "${MODEL_ROUTER_SQLITE3_DIR}/sqlite3.h")
  add_library(model-router-sqlite3 STATIC
    "${MODEL_ROUTER_SQLITE3_DIR}/sqlite3.c")
  target_include_directories(model-router-sqlite3
    PUBLIC "${MODEL_ROUTER_SQLITE3_DIR}")
  target_compile_definitions(model-router-sqlite3 PUBLIC
    MODEL_ROUTER_HAVE_SQLITE3=1
    SQLITE_ENABLE_FTS5
    SQLITE_THREADSAFE=1)
  if(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
    target_compile_options(model-router-sqlite3 PRIVATE /W0)
  else()
    target_compile_options(model-router-sqlite3 PRIVATE -w)
  endif()
  if(NOT WIN32)
    target_link_libraries(model-router-sqlite3 PUBLIC ${CMAKE_DL_LIBS} m)
  endif()
  target_link_libraries(router-core PUBLIC model-router-sqlite3)
  message(STATUS "SQLite: building third_party/sqlite3/sqlite3.c (FTS5 on)")
else()
  message(STATUS "SQLite: sources not found in third_party/sqlite3/, "
                 "building without SQLite (scan fallback)")
endif()

add_executable(model-router src/main.cpp)
target_link_libraries(model-router PRIVATE router-core)

enable_testing()
add_executable(test-router tests/test_router.cpp)
target_link_libraries(test-router PRIVATE router-core)
add_test(NAME router COMMAND test-router)
