cmake_minimum_required(VERSION 3.25)
project(dupe VERSION 0.1.0 LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "Only Windows is supported: src/platform.h has no other implementation yet.")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(dupe_warnings INTERFACE)
if(MSVC)
  target_compile_options(dupe_warnings INTERFACE /W4 /wd4200 /utf-8) # 4200: flexible array members
  target_compile_definitions(dupe_warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(dupe_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

add_subdirectory(third_party/blake3)

add_library(dupe STATIC src/scan.c src/platform_win32.c)
target_include_directories(dupe PUBLIC include PRIVATE src)
target_compile_definitions(dupe PRIVATE _WIN32_WINNT=0x0A00)
target_link_libraries(dupe PRIVATE blake3 $<BUILD_INTERFACE:dupe_warnings>)

add_executable(dupes cli/main.c)
target_compile_definitions(dupes PRIVATE _WIN32_WINNT=0x0A00)
target_link_libraries(dupes PRIVATE dupe dupe_warnings shell32)

find_package(Threads REQUIRED)
add_library(dupe_engine STATIC
  engine/src/recycle_bin_win32.cpp
  engine/src/recycle_session.cpp
  engine/src/results.cpp
  engine/src/scan_session.cpp)
target_compile_definitions(dupe_engine PRIVATE _WIN32_WINNT=0x0A00)
target_include_directories(dupe_engine PUBLIC engine/include)
target_link_libraries(dupe_engine PUBLIC dupe Threads::Threads
  PRIVATE $<BUILD_INTERFACE:dupe_warnings> ole32 shell32 uuid)

include(CTest)
if(BUILD_TESTING)
  add_executable(test_blake3 tests/test_blake3.c)
  target_link_libraries(test_blake3 PRIVATE blake3 dupe_warnings)
  add_test(NAME blake3 COMMAND test_blake3)

  add_executable(test_scan tests/test_scan.c)
  target_compile_definitions(test_scan PRIVATE _WIN32_WINNT=0x0A00)
  target_link_libraries(test_scan PRIVATE dupe dupe_warnings)
  add_test(NAME scan COMMAND test_scan)

  # The GUI shell will be C++23, so keep the header usable from it.
  add_executable(test_cpp tests/test_cpp.cpp)
  target_link_libraries(test_cpp PRIVATE dupe dupe_warnings)
  add_test(NAME cpp_header COMMAND test_cpp)

  add_executable(test_engine tests/test_engine.cpp)
  target_compile_definitions(test_engine PRIVATE _WIN32_WINNT=0x0A00)
  target_link_libraries(test_engine PRIVATE dupe_engine dupe_warnings)
  add_test(NAME engine COMMAND test_engine)

  # Moves a few temporary files to the real Recycle Bin, and removes them again.
  add_executable(test_recycle tests/test_recycle.cpp)
  target_compile_definitions(test_recycle PRIVATE _WIN32_WINNT=0x0A00)
  target_link_libraries(test_recycle PRIVATE dupe_engine dupe_warnings)
  add_test(NAME recycle COMMAND test_recycle)
  set_tests_properties(recycle PROPERTIES TIMEOUT 60) # in case Windows asks something

  # Other programs' folders on PATH can hold older copies of the MinGW runtime
  # DLLs, so make the tests find the compiler's own first.
  if(MINGW)
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH runtime_dir)
    set(dupe_test_path "PATH=path_list_prepend:${runtime_dir}")
    set_tests_properties(blake3 scan cpp_header engine recycle PROPERTIES
      ENVIRONMENT_MODIFICATION "${dupe_test_path}")
  endif()
endif()

option(DUPE_BUILD_GUI "Build the Qt 6 app" OFF)
if(DUPE_BUILD_GUI)
  add_subdirectory(gui)
  add_subdirectory(installer)
endif()
