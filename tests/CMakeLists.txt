# GoogleTest suite, run against the scheduler named by -DSCHEDULER=<dir>.
#   cmake -S tests -B build/tests-lab3-idhibhat -DSCHEDULER=lab3-idhibhat
# or simply: tests/run.sh lab3-idhibhat
#
# What gets built depends on what the scheduler offers (see tests/README.md):
#   include/scheduler_policy.h   lab3-style adapter    -> tests/common/ contract tests (unit + integration)
#   tests/*.cc                   its own host tests    -> unit_tests / integration_tests (integration_*.cc)
#   tests/live_*.cc + Makefile   real scheduler in VM  -> live_tests (+ tests/common/live_generic.cc)
#   Makefile                                           -> build check (label "build")
#   include/slo_policy.h         SLO host contract     -> tests/common/test_slo_contract.cc (unit)
#   tests/slo_traits.h           SLO live contract     -> tests/common/live_slo_contract.cc (live)
cmake_minimum_required(VERSION 3.14)
project(scheduler_tests CXX)

if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)   # silence the FetchContent timestamp warning
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # build/.../compile_commands.json for VS Code / clangd

set(SCHEDULER "" CACHE STRING "Directory name under scheduler/ to test")
option(SELFTEST_ONLY "Only build the self-tests of the live harness (no scheduler needed)" OFF)
get_filename_component(SCHED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../scheduler" ABSOLUTE)
set(COMMON "${CMAKE_CURRENT_SOURCE_DIR}/common")

set(HAS_CONTRACT OFF)
set(HAS_MAKEFILE OFF)
set(HAS_SLO_POLICY OFF)
set(HAS_SLO_TRAITS OFF)
set(SPECIFIC "")
if(NOT SELFTEST_ONLY)
  file(GLOB _candidates RELATIVE "${SCHED_ROOT}" "${SCHED_ROOT}/*")
  set(_testable "")
  foreach(c ${_candidates})
    if(IS_DIRECTORY "${SCHED_ROOT}/${c}")
      list(APPEND _testable ${c})
    endif()
  endforeach()
  if(NOT SCHEDULER)
    message(FATAL_ERROR "Pass -DSCHEDULER=<name>. Schedulers: ${_testable}")
  endif()
  set(SCHED_DIR "${SCHED_ROOT}/${SCHEDULER}")
  if(NOT IS_DIRECTORY "${SCHED_DIR}")
    message(FATAL_ERROR "scheduler/${SCHEDULER} does not exist. Schedulers: ${_testable}")
  endif()
  file(GLOB SPECIFIC CONFIGURE_DEPENDS "${SCHED_DIR}/tests/*.cc")
  if(EXISTS "${SCHED_DIR}/include/scheduler_policy.h")
    set(HAS_CONTRACT ON)
  endif()
  if(EXISTS "${SCHED_DIR}/Makefile")
    set(HAS_MAKEFILE ON)
  endif()
  if(EXISTS "${SCHED_DIR}/include/slo_policy.h")
    set(HAS_SLO_POLICY ON)
  endif()
  if(EXISTS "${SCHED_DIR}/tests/slo_traits.h")
    set(HAS_SLO_TRAITS ON)
  endif()
  if(NOT HAS_CONTRACT AND NOT HAS_MAKEFILE AND NOT SPECIFIC)
    message(FATAL_ERROR
      "scheduler/${SCHEDULER} has no include/scheduler_policy.h, no Makefile and no tests/*.cc: "
      "nothing to test yet. See tests/README.md.")
  endif()
  message(STATUS "Testing scheduler: ${SCHEDULER} (lab3 contract=${HAS_CONTRACT}, makefile=${HAS_MAKEFILE}, slo policy=${HAS_SLO_POLICY}, slo traits=${HAS_SLO_TRAITS})")
endif()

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

function(sched_test target)
  add_executable(${target} ${ARGN})
  target_include_directories(${target} PRIVATE "${COMMON}")
  if(NOT SELFTEST_ONLY)
    target_include_directories(${target} PRIVATE "${SCHED_DIR}/include" "${SCHED_DIR}")
    target_compile_definitions(${target} PRIVATE SCHEDULER_NAME="${SCHEDULER}" SCHEDULER_DIR="${SCHED_DIR}")
  endif()
  target_compile_options(${target} PRIVATE -Wall -Wextra -fsanitize=address,undefined)
  target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${target} PRIVATE GTest::gtest_main)
endfunction()

# Harness self-test: needs no scheduler, no root, no sched_ext.
sched_test(harness_selftests "${CMAKE_CURRENT_SOURCE_DIR}/selftest/test_live_harness.cc")
gtest_discover_tests(harness_selftests PROPERTIES LABELS selftest)

if(NOT SELFTEST_ONLY)
  # Scheduler-specific tests live next to the scheduler in scheduler/<name>/tests/:
  #   live_*.cc        -> live_tests          (needs root + a sched_ext kernel + the built loader)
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
  if(HAS_SLO_POLICY)
    list(APPEND COMMON_UNIT common/test_slo_contract.cc)
  endif()

  if(COMMON_UNIT OR SPECIFIC)
    sched_test(unit_tests ${COMMON_UNIT} ${SPECIFIC})
    gtest_discover_tests(unit_tests PROPERTIES LABELS unit)
  endif()
  if(COMMON_INTEGRATION OR SPECIFIC_INTEGRATION)
    sched_test(integration_tests ${COMMON_INTEGRATION} ${SPECIFIC_INTEGRATION})
    gtest_discover_tests(integration_tests PROPERTIES LABELS integration)
  endif()
  # A scheduler written directly for sched_ext (no lab3 adapter): its host tests include its own
  # plain-C headers, which may use kernel typedefs (u64, s32, time_before...). Provide them.
  if(NOT HAS_CONTRACT)
    foreach(t unit_tests integration_tests)
      if(TARGET ${t})
        target_compile_options(${t} PRIVATE -include "${COMMON}/host_bpf_compat.h")
      endif()
    endforeach()
  endif()

  # Live tests: the generic ones apply to any scheduler with a Makefile (=> a loader to run).
  if(HAS_MAKEFILE OR SPECIFIC_LIVE)
    set(COMMON_LIVE common/live_generic.cc)
    if(HAS_SLO_TRAITS)
      list(APPEND COMMON_LIVE common/live_slo_contract.cc)
    endif()
    sched_test(live_tests ${COMMON_LIVE} ${SPECIFIC_LIVE})
    target_include_directories(live_tests PRIVATE "${SCHED_DIR}/tests")   # slo_traits.h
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

  # Per-scheduler extension point: scheduler/<name>/tests/tests.cmake is included last, with every target
  # above already defined (unit_tests, integration_tests, live_tests) and SCHED_DIR / COMMON set. Use it for
  # what the glob cannot express, e.g. a C library that compiles the scheduler's own sources for the host.
  if(EXISTS "${SCHED_DIR}/tests/tests.cmake")
    include("${SCHED_DIR}/tests/tests.cmake")
  endif()

  # Build check: does the scheduler's Makefile build (BPF object + skeleton + loader)?
  # Reported as SKIPPED when clang or the kernel tree is missing (exit code 77).
  if(HAS_MAKEFILE)
    add_test(NAME build_check.${SCHEDULER}
             COMMAND bash "${COMMON}/build_check.sh" "${SCHED_DIR}")
    set_tests_properties(build_check.${SCHEDULER} PROPERTIES
      LABELS build SKIP_RETURN_CODE 77 TIMEOUT 900)
  endif()
endif()

# Self-test of the SLO host contract (tests/run.sh --selftest): the reference policy must pass it and
# each deliberately broken variant (-DSLO_MUTANT=n) must be REJECTED, so the contract has teeth.
if(SELFTEST_ONLY)
  foreach(m RANGE 0 6)
    sched_test(slo_contract_m${m} "${COMMON}/test_slo_contract.cc")
    target_compile_definitions(slo_contract_m${m} PRIVATE SLO_MUTANT=${m})
    target_include_directories(slo_contract_m${m} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/selftest")
    target_compile_options(slo_contract_m${m} PRIVATE -include "${COMMON}/host_bpf_compat.h")
    add_test(NAME slo_contract.mutant_${m} COMMAND slo_contract_m${m})
    set_tests_properties(slo_contract.mutant_${m} PROPERTIES LABELS selftest)
    if(NOT m EQUAL 0)
      set_tests_properties(slo_contract.mutant_${m} PROPERTIES WILL_FAIL TRUE)
    endif()
  endforeach()
endif()