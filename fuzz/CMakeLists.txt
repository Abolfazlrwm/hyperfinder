# Fuzz harnesses for the code that reads untrusted input: the gitignore parser
# and git's wildmatch (repository content), the glob matcher and the output
# encoders (file names and file contents), and the command-line parser.
#
# Two ways to build the same sources:
#
#   * HYPERFINDER_BUILD_FUZZERS=ON (Clang only): real libFuzzer binaries,
#     instrumented together with the core library and run under ASan and
#     UBSan. CI explores with them for a fixed time on every push:
#         ./build/fuzz/fuzz_ignore -max_total_time=60 fuzz/corpus/ignore
#
#   * Otherwise, with the test suite: each harness is linked against a small
#     replay driver and registered with CTest over its seed corpus, so the
#     harnesses and the properties they assert are compiled and exercised on
#     every platform and compiler, MSVC included.
set(HYPERFINDER_FUZZ_TARGETS cli glob ignore text)

foreach(name IN LISTS HYPERFINDER_FUZZ_TARGETS)
    if(HYPERFINDER_BUILD_FUZZERS)
        add_executable(fuzz_${name} fuzz_${name}.cpp)
        target_link_libraries(fuzz_${name} PRIVATE hyperfinder::core)
        target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer,address,undefined)
    else()
        add_executable(fuzz_replay_${name} fuzz_${name}.cpp replay_main.cpp)
        target_link_libraries(fuzz_replay_${name} PRIVATE hyperfinder::core hyperfinder_runtime)
        hyperfinder_set_warnings(fuzz_replay_${name})
        add_test(NAME fuzz_replay_${name}
            COMMAND fuzz_replay_${name} ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name})
    endif()
endforeach()
