# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chokricheikh
# llmtap - https://github.com/Chokricheikh/llmtap
#
# Build: the llmtap_core library (proxy, protocol parsers, pricing), the headless llmtap-cli, the
# desktop app (Dear ImGui + GLFW + OpenGL 3) and the tests. Every dependency is pinned and fetched.

cmake_minimum_required(VERSION 3.20)
project(llmtap
  VERSION 0.1.0
  DESCRIPTION "See exactly what your AI coding agents send to the model, live"
  HOMEPAGE_URL "https://github.com/Chokricheikh/llmtap"
  LANGUAGES C CXX)
set(LLMTAP_AUTHOR "Chokricheikh")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(LLMTAP_BUILD_APP "Build the desktop app (Dear ImGui + GLFW + OpenGL)" ON)
option(LLMTAP_BUILD_TESTS "Build the tests" ON)

include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# --- dependencies (pinned) -------------------------------------------------------------------------------
FetchContent_Declare(nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_MakeAvailable(nlohmann_json)

FetchContent_Declare(httplib
  URL https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.66.0/httplib.h
  DOWNLOAD_NO_EXTRACT TRUE)
FetchContent_MakeAvailable(httplib)
add_library(httplib_header INTERFACE)
target_include_directories(httplib_header INTERFACE ${httplib_SOURCE_DIR})

if(WIN32)
  # libcurl with the native Windows TLS stack (Schannel): uses the system certificate store, no OpenSSL.
  set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
  set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
  set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
  set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
  set(CURL_ZLIB OFF CACHE STRING "" FORCE)
  set(CURL_BROTLI OFF CACHE STRING "" FORCE)
  set(CURL_ZSTD OFF CACHE STRING "" FORCE)
  set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
  set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
  set(USE_WIN32_IDN OFF CACHE BOOL "" FORCE)
  set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
  set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_Declare(curl URL https://github.com/curl/curl/releases/download/curl-8_23_0/curl-8.23.0.tar.xz)
  FetchContent_MakeAvailable(curl)
  set(LLMTAP_CURL CURL::libcurl)
else()
  find_package(CURL REQUIRED)
  set(LLMTAP_CURL CURL::libcurl)
endif()

find_package(Threads REQUIRED)

# --- core library: proxy, protocol parsing, pricing (no UI) ---------------------------------------------
add_library(llmtap_core STATIC
  src/core/exchange.cpp
  src/core/protocols.cpp
  src/core/pricing.cpp
  src/core/proxy.cpp
  src/core/session_file.cpp)
target_include_directories(llmtap_core PUBLIC src/core)
target_link_libraries(llmtap_core PUBLIC nlohmann_json::nlohmann_json httplib_header ${LLMTAP_CURL} Threads::Threads)
# Version and author, shown by --version and in the window title.
target_compile_definitions(llmtap_core PUBLIC
  LLMTAP_VERSION="${PROJECT_VERSION}" LLMTAP_AUTHOR="${LLMTAP_AUTHOR}" LLMTAP_HOMEPAGE="${PROJECT_HOMEPAGE_URL}")
if(WIN32)
  target_link_libraries(llmtap_core PUBLIC ws2_32)
  target_compile_definitions(llmtap_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endif()
if(MSVC)
  target_compile_options(llmtap_core PUBLIC /utf-8 /W3)
endif()

# --- headless command-line tool ---------------------------------------------------------------------------
# Windows: embed product name, version, author and copyright in the .exe (Properties > Details).
function(llmtap_add_version_resource target description)
  if(WIN32)
    set(LLMTAP_RC_NAME "${target}")
    set(LLMTAP_RC_DESCRIPTION "${description}")
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/app/version.rc.in ${CMAKE_CURRENT_BINARY_DIR}/${target}.rc @ONLY)
    target_sources(${target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/${target}.rc)
  endif()
endfunction()

add_executable(llmtap-cli src/app/cli_main.cpp)
target_link_libraries(llmtap-cli PRIVATE llmtap_core)
llmtap_add_version_resource(llmtap-cli "llmtap command line - LLM traffic inspector for AI agents")

# --- desktop app ------------------------------------------------------------------------------------------
if(LLMTAP_BUILD_APP)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glfw URL https://github.com/glfw/glfw/archive/refs/tags/3.5.1.tar.gz)
  FetchContent_MakeAvailable(glfw)

  FetchContent_Declare(imgui URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0.tar.gz)
  FetchContent_MakeAvailable(imgui)
  find_package(OpenGL REQUIRED)
  add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp)
  target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imgui_SOURCE_DIR}/misc/cpp)
  target_link_libraries(imgui PUBLIC glfw OpenGL::GL)

  add_executable(llmtap src/app/main.cpp src/app/ui.cpp)
  target_link_libraries(llmtap PRIVATE llmtap_core imgui)
  llmtap_add_version_resource(llmtap "llmtap - see what your AI coding agents send to the model")
  if(MSVC)
    target_compile_definitions(llmtap PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
  if(WIN32)
    set_target_properties(llmtap PROPERTIES WIN32_EXECUTABLE ON)
    target_link_options(llmtap PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:mainCRTStartup>)
  endif()
  if(APPLE)
    target_link_libraries(llmtap PRIVATE "-framework Cocoa" "-framework IOKit")
  endif()
endif()

# --- tests ------------------------------------------------------------------------------------------------
if(LLMTAP_BUILD_TESTS)
  enable_testing()
  add_executable(llmtap_tests tests/core_tests.cpp)
  target_link_libraries(llmtap_tests PRIVATE llmtap_core)
  add_test(NAME core COMMAND llmtap_tests)
endif()
