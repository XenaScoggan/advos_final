# Host-side GoogleTest suite, run against the scheduler named by -DSCHEDULER=<dir>.
#   cmake -S tests -B build/lab3-idhibhat -DSCHEDULER=lab3-idhibhat
# or simply: tests/run.sh lab3-idhibhat
cmake_minimum_required(VERSION 3.14)
project(scheduler_tests CXX)

if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)   # silence the FetchContent timestamp warning
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # build/.../compile_commands.json for VS Code / clangd

set(SCHEDULER "" CACHE STRING "Directory name under scheduler/ to test")
get_filename_component(SCHED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../scheduler" ABSOLUTE)

file(GLOB _candidates RELATIVE "${SCHED_ROOT}" "${SCHED_ROOT}/*")
set(_testable "")
foreach(c ${_candidates})
  file(GLOB _own "${SCHED_ROOT}/${c}/tests/*.cc")
  if(EXISTS "${SCHED_ROOT}/${c}/include/scheduler_policy.h" OR _own)
    list(APPEND _testable ${c})
  endif()
endforeach()

if(NOT SCHEDULER)
  message(FATAL_ERROR "Pass -DSCHEDULER=<name>. Testable schedulers: ${_testable}")
endif()
set(SCHED_DIR "${SCHED_ROOT}/${SCHEDULER}")
if(NOT IS_DIRECTORY "${SCHED_DIR}")
  message(FATAL_ERROR "scheduler/${SCHEDULER} does not exist. Testable schedulers: ${_testable}")
endif()
# Two ways for a scheduler to be testable on the host:
#  - it provides the lab3-style adapter include/scheduler_policy.h -> tests/common/ also run on it;
#  - it only has its own tests in scheduler/<name>/tests/*.cc (e.g. a scheduler written directly
#    in sched_ext whose pure decision logic lives in a header shared with the .bpf.c).
file(GLOB SPECIFIC CONFIGURE_DEPENDS "${SCHED_DIR}/tests/*.cc")
if(EXISTS "${SCHED_DIR}/include/scheduler_policy.h")
  set(HAS_CONTRACT ON)
elseif(NOT SPECIFIC)
  message(FATAL_ERROR
    "scheduler/${SCHEDULER} has neither include/scheduler_policy.h nor tests in "
    "scheduler/${SCHEDULER}/tests/*.cc: nothing to build yet. "
    "Testable schedulers: ${_testable}. See tests/README.md.")
endif()
message(STATUS "Testing scheduler: ${SCHEDULER}")

# GoogleTest, in order of preference:
#   1. -DGTEST_SRC=/path/to/googletest   (e.g. /usr/src/googletest from the libgtest-dev package)
#   2. a GoogleTest already installed on the system (find_package)
#   3. downloaded with FetchContent (needs network + free disk space)
set(GTEST_SRC "" CACHE PATH "Path to a googletest source tree (optional)")
if(GTEST_SRC)
  message(STATUS "GoogleTest: building from ${GTEST_SRC}")
  add_subdirectory("${GTEST_SRC}" googletest-build EXCLUDE_FROM_ALL)
else()
  find_package(GTest QUIET)
  if(GTest_FOUND)
    message(STATUS "GoogleTest: using the system installation")
  else()
    message(STATUS "GoogleTest: not installed, downloading it")
    include(FetchContent)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
    FetchContent_MakeAvailable(googletest)
  endif()
endif()
enable_testing()
include(GoogleTest)

# Scheduler-specific tests live next to the scheduler in scheduler/<name>/tests/:
#   live_*.cc        -> live_tests (needs root + a sched_ext kernel, see tests/common/live_support.h)
#   integration_*.cc -> integration_tests,  any other *.cc -> unit_tests
set(SPECIFIC_LIVE ${SPECIFIC})
list(FILTER SPECIFIC_LIVE INCLUDE REGEX "/live_[^/]*\\.cc$")
list(FILTER SPECIFIC EXCLUDE REGEX "/live_[^/]*\\.cc$")
set(SPECIFIC_INTEGRATION ${SPECIFIC})
list(FILTER SPECIFIC_INTEGRATION INCLUDE REGEX "/integration_[^/]*\\.cc$")
list(FILTER SPECIFIC EXCLUDE REGEX "/integration_[^/]*\\.cc$")
set(COMMON_UNIT "")
set(COMMON_INTEGRATION "")
if(HAS_CONTRACT)
  set(COMMON_UNIT common/test_policy_api.cc common/test_contract.cc common/test_contract_behavior.cc)
  set(COMMON_INTEGRATION common/test_integration.cc)
endif()

function(sched_test target)
  add_executable(${target} ${ARGN})
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/common" "${SCHED_DIR}/include" "${SCHED_DIR}")
  target_compile_definitions(${target} PRIVATE SCHEDULER_NAME="${SCHEDULER}")
  target_compile_options(${target} PRIVATE -Wall -Wextra -fsanitize=address,undefined)
  target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${target} PRIVATE GTest::gtest_main)
endfunction()

if(COMMON_UNIT OR SPECIFIC)
  sched_test(unit_tests ${COMMON_UNIT} ${SPECIFIC})
  gtest_discover_tests(unit_tests PROPERTIES LABELS unit)
endif()
if(COMMON_INTEGRATION OR SPECIFIC_INTEGRATION)
  sched_test(integration_tests ${COMMON_INTEGRATION} ${SPECIFIC_INTEGRATION})
  gtest_discover_tests(integration_tests PROPERTIES LABELS integration)
endif()
if(SPECIFIC_LIVE)
  sched_test(live_tests ${SPECIFIC_LIVE})
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(LIBBPF QUIET libbpf)
    if(LIBBPF_FOUND)
      target_link_libraries(live_tests PRIVATE ${LIBBPF_LIBRARIES})
      target_include_directories(live_tests PRIVATE ${LIBBPF_INCLUDE_DIRS})
    endif()
  endif()
  gtest_discover_tests(live_tests PROPERTIES LABELS live TIMEOUT 600)
endif()