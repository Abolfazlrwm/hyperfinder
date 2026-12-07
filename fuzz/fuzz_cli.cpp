// Fuzzes the command-line parser with arbitrary argument vectors.
//
// Input layout: arguments separated by NUL bytes.
#include <hyperfinder/cli.h>

#include "fuzz_check.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    std::vector<std::string> args{"hyperfinder"};
    std::size_t begin = 0;
    while (begin <= input.size() && args.size() < 64) {
        std::size_t end = input.find('\0', begin);
        if (end == std::string_view::npos) end = input.size();
        args.emplace_back(input.substr(begin, end - begin));
        begin = end + 1;
    }

    hyperfinder::ParseResult result;
    try {
        result = hyperfinder::parseArguments(args);
    } catch (const std::exception& error) {
        // Every bad command line must become a usage error, never escape.
        std::fprintf(stderr, "parseArguments threw: %s\n", error.what());
        std::abort();
    }

    if (result.should_run) {
        FUZZ_CHECK(result.exit_code == 0);
        FUZZ_CHECK(!result.options.query.empty() || !result.options.content.empty());
        FUZZ_CHECK(result.options.threads <= 1024);
        FUZZ_CHECK(result.options.min_size <= result.options.max_size);
        FUZZ_CHECK(result.options.exec.empty() || !result.options.exec.front().empty());
        FUZZ_CHECK(result.options.exec_batch.empty() || !result.options.exec_batch.front().empty());
        FUZZ_CHECK(result.options.exec.empty() || result.options.exec_batch.empty());
    } else if (result.exit_code != 0) {
        // A refusal always says why.
        FUZZ_CHECK(result.exit_code == 2);
        FUZZ_CHECK(!result.stderr_text.empty());
    }
    return 0;
}
