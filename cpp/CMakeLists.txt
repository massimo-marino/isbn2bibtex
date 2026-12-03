cmake_minimum_required(VERSION 3.25)
project(isbn2bibtex VERSION 3.0.0 LANGUAGES CXX)

# Ubuntu 24.04+ with g++ >= 13 only.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(BUILD_TESTING "Build the GoogleTest unit tests" ON)
option(ENABLE_COVERAGE "Instrument the code for gcov (forces -O0 -g)" OFF)
option(ENABLE_SANITIZERS "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

find_package(CURL REQUIRED)
find_package(nlohmann_json 3.2 REQUIRED)

# Flags shared by every target.
add_library(i2b_options INTERFACE)
target_compile_options(i2b_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
if(ENABLE_COVERAGE)
  target_compile_options(i2b_options INTERFACE --coverage -O0 -g -fno-inline -fprofile-update=atomic)
  target_link_options(i2b_options INTERFACE --coverage)
endif()
if(ENABLE_SANITIZERS)
  target_compile_options(i2b_options INTERFACE -fsanitize=address,undefined -fno-sanitize-recover=undefined
                                              -fno-omit-frame-pointer -g)
  target_link_options(i2b_options INTERFACE -fsanitize=address,undefined)
endif()

# The program itself: a library (unit tested) plus a tiny main().
add_library(isbn2bibtex_lib STATIC src/isbn2bibtex.cpp)
target_include_directories(isbn2bibtex_lib PUBLIC src)
target_link_libraries(isbn2bibtex_lib PUBLIC CURL::libcurl nlohmann_json::nlohmann_json PRIVATE i2b_options)

add_executable(isbn2bibtex src/main.cpp)
target_link_libraries(isbn2bibtex PRIVATE isbn2bibtex_lib i2b_options)
install(TARGETS isbn2bibtex RUNTIME DESTINATION bin)

if(BUILD_TESTING)
  enable_testing()
  find_package(GTest REQUIRED)
  include(GoogleTest)
  find_package(Threads REQUIRED)

  add_executable(isbn2bibtex_tests
    tests/fake_server.cpp
    tests/test_strings.cpp
    tests/test_code_parsing.cpp
    tests/test_text_bibtex.cpp
    tests/test_parsers.cpp
    tests/test_http.cpp
    tests/test_cli.cpp
    tests/test_robustness.cpp
    tests/test_e2e.cpp)
  target_link_libraries(isbn2bibtex_tests PRIVATE isbn2bibtex_lib GTest::gtest GTest::gtest_main
                                                  Threads::Threads i2b_options)
  target_compile_definitions(isbn2bibtex_tests PRIVATE ISBN2BIBTEX_BIN="$<TARGET_FILE:isbn2bibtex>")
  add_dependencies(isbn2bibtex_tests isbn2bibtex)  # the end-to-end tests run the real binary
  gtest_discover_tests(isbn2bibtex_tests DISCOVERY_TIMEOUT 60 PROPERTIES TIMEOUT 120)

  # `cmake --build <dir> --target coverage` (configure with -DENABLE_COVERAGE=ON).
  if(ENABLE_COVERAGE)
    add_custom_target(coverage
      COMMAND ${CMAKE_SOURCE_DIR}/scripts/coverage.sh ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR}
      DEPENDS isbn2bibtex_tests isbn2bibtex
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
      COMMENT "Running the tests and collecting gcov coverage"
      VERBATIM)
  endif()
endif()
