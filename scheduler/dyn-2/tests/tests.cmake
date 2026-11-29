# dyn-2 host tests compile the scheduler's REAL sources (scx_dyn2.c and scx_dyn2.bpf.c) for the host, with
# libbpf / sched_ext replaced by in-memory fakes (tests/seam/). Included by tests/CMakeLists.txt.
enable_language(C)
set(DYN2_TESTS "${SCHED_DIR}/tests")

function(dyn2_seam name source stubs)
  add_library(${name} STATIC "${source}")
  set_target_properties(${name} PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  target_include_directories(${name} PRIVATE "${stubs}" "${DYN2_TESTS}/seam" "${SCHED_DIR}/include")
  # the scheduler's sources are written for clang/BPF and libbpf: keep their warnings out of this build
  target_compile_options(${name} PRIVATE -w -fsanitize=address,undefined)
endfunction()

dyn2_seam(dyn2_loader_seam "${DYN2_TESTS}/seam/loader_seam.c" "${DYN2_TESTS}/seam/stubs")
dyn2_seam(dyn2_bpf_seam "${DYN2_TESTS}/seam/bpf_seam.c" "${DYN2_TESTS}/seam/bpf_stubs")

if(TARGET unit_tests)
  target_include_directories(unit_tests PRIVATE "${DYN2_TESTS}/seam")
  target_link_libraries(unit_tests PRIVATE dyn2_loader_seam dyn2_bpf_seam)
endif()