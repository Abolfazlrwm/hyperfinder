// Runs a fuzz harness over files instead of under libFuzzer, so the
// harnesses - and the properties they check - are built and exercised on every
// compiler, MSVC included, as an ordinary test over the seed corpus.
//
//   fuzz_replay_<name> <file-or-directory>...
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

int replayFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot read %s\n", file.string().c_str());
        return 1;
    }
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
    LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t replayed = 0;
    int failures = 0;
    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path target(argv[i]);
        if (std::filesystem::is_directory(target)) {
            for (const auto& entry : std::filesystem::directory_iterator(target)) {
                if (!entry.is_regular_file()) continue;
                failures += replayFile(entry.path());
                ++replayed;
            }
        } else {
            failures += replayFile(target);
            ++replayed;
        }
    }
    // The empty input is always worth one run.
    LLVMFuzzerTestOneInput(nullptr, 0);
    std::printf("replayed %zu input(s)\n", replayed + 1);
    return failures == 0 && replayed > 0 ? 0 : 1;
}
