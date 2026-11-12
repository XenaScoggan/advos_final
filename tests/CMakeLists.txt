# Host-side GoogleTest suite, run against the scheduler named by -DSCHEDULER=<dir>.
#   cmake -S tests -B build/lab3-idhibhat -DSCHEDULER=lab3-idhibhat
# or simply: tests/run.sh lab3-idhibhat
cmake_minimum_required(VERSION 3.14)
project(scheduler_tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # build/.../compile_commands.json for VS Code / clangd

set(SCHEDULER "" CACHE STRING "Directory name under scheduler/ to test")
get_filename_component(SCHED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../scheduler" ABSOLUTE)

file(GLOB _candidates RELATIVE "${SCHED_ROOT}" "${SCHED_ROOT}/*")
set(_testable "")
foreach(c ${_candidates})
  if(EXISTS "${SCHED_ROOT}/${c}/include/scheduler_policy.h")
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
if(NOT EXISTS "${SCHED_DIR}/include/scheduler_policy.h")
  message(FATAL_ERROR
    "scheduler/${SCHEDULER} has no include/scheduler_policy.h, so there is no host-testable "
    "policy yet (a pure-BPF scheduler can only be tested live in the VM). "
    "Testable schedulers: ${_testable}. See tests/README.md for the contract.")
endif()
message(STATUS "Testing scheduler: ${SCHEDULER}")

include(FetchContent)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
FetchContent_MakeAvailable(googletest)
enable_testing()
include(GoogleTest)

# Scheduler-specific tests live next to the scheduler in scheduler/<name>/tests/:
#   integration_*.cc -> integration_tests target, any other *.cc -> unit_tests target.
file(GLOB SPECIFIC CONFIGURE_DEPENDS "${SCHED_DIR}/tests/*.cc")
set(SPECIFIC_INTEGRATION ${SPECIFIC})
list(FILTER SPECIFIC_INTEGRATION INCLUDE REGEX "/integration_[^/]*\\.cc$")
list(FILTER SPECIFIC EXCLUDE REGEX "/integration_[^/]*\\.cc$")

function(sched_test target)
  add_executable(${target} ${ARGN})
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/common" "${SCHED_DIR}/include")
  target_compile_definitions(${target} PRIVATE SCHEDULER_NAME="${SCHEDULER}")
  target_compile_options(${target} PRIVATE -Wall -Wextra -fsanitize=address,undefined)
  target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${target} PRIVATE GTest::gtest_main)
endfunction()

sched_test(unit_tests common/test_policy_api.cc common/test_contract.cc ${SPECIFIC})
sched_test(integration_tests common/test_integration.cc ${SPECIFIC_INTEGRATION})

gtest_discover_tests(unit_tests        PROPERTIES LABELS unit)
gtest_discover_tests(integration_tests PROPERTIES LABELS integration)