#include <hyperfinder/exec_runner.h>

#include <string>
#include <vector>

namespace {

// {} becomes the path, in every token that carries it and as many times as it
// appears there; a template without the placeholder gets the path appended,
// which is what xargs does. The substitution is textual and platform-shared,
// so the Windows and Unix runners only differ in how they spawn.
std::vector<std::string> expandTemplate(const std::vector<std::string>& command_template,
                                        const std::string& path) {
    std::vector<std::string> argv;
    argv.reserve(command_template.size() + 1);
    bool substituted = false;
    for (const std::string& token : command_template) {
        if (token.find("{}") == std::string::npos) {
            argv.push_back(token);
            continue;
        }
        substituted = true;
        std::string expanded;
        std::size_t copied = 0;
        for (std::size_t hit = token.find("{}"); hit != std::string::npos;
             hit = token.find("{}", copied)) {
            expanded.append(token, copied, hit - copied);
            expanded.append(path);
            copied = hit + 2;
        }
        expanded.append(token, copied, std::string::npos);
        argv.push_back(std::move(expanded));
    }
    if (!substituted) argv.push_back(path);
    return argv;
}

}  // namespace

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

// Paths arrive as UTF-8 (that is the program's one string encoding), and
// CreateProcessW wants UTF-16, so the same conversion the command line uses at
// process start runs in reverse here.
std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    const int length =
        ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(),
                          length);
    return wide;
}

// The classic Windows quoting rule: a token holding a space, a tab or a quote
// is wrapped in quotes, backslashes that would escape the closing quote are
// doubled, and an empty token becomes "" instead of disappearing.
std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring quoted;
    quoted.reserve(arg.size() + 2);
    quoted.push_back(L'"');
    std::size_t backslashes = 0;
    for (const wchar_t character : arg) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(character);
            backslashes = 0;
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

}  // namespace

namespace hyperfinder {

ExecResult runExecPerMatch(const std::vector<std::string>& command_template,
                           const std::vector<std::string>& paths) {
    ExecResult result;
    for (const std::string& path : paths) {
        const std::vector<std::string> argv = expandTemplate(command_template, path);
        std::wstring command_line;
        for (std::size_t i = 0; i < argv.size(); ++i) {
            if (i > 0) command_line.push_back(L' ');
            command_line.append(quoteWindowsArg(utf8ToWide(argv[i])));
        }

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        // One process per path, waited on before the next starts: the output
        // of the commands stays in the order the results were found.
        if (!::CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, FALSE, 0, nullptr,
                              nullptr, &startup, &process)) {
            result.failures.push_back(argv[0] + ": could not spawn (error " +
                                      std::to_string(::GetLastError()) + ") for " + path);
            continue;
        }
        ++result.ran;
        ::WaitForSingleObject(process.hProcess, INFINITE);
        DWORD exit_code = 0;
        ::GetExitCodeProcess(process.hProcess, &exit_code);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
        if (exit_code != 0)
            result.failures.push_back(argv[0] + ": exited with status " +
                                      std::to_string(exit_code) + " for " + path);
    }
    return result;
}

}  // namespace hyperfinder

#else

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

// The environment posix_spawn passes on; declared here because it lives
// outside any header on every supported Unix.
extern char** environ;

namespace hyperfinder {

namespace {

// execve takes char*const argv[], so the expanded tokens get one const_cast
// on the way in - execve treats them as read-only, and the tokens outlive the
// call.
std::vector<char*> childArgv(const std::vector<std::string>& argv) {
    std::vector<char*> child;
    child.reserve(argv.size() + 1);
    for (const std::string& arg : argv)
        child.push_back(const_cast<char*>(arg.c_str()));
    child.push_back(nullptr);
    return child;
}

}  // namespace

ExecResult runExecPerMatch(const std::vector<std::string>& command_template,
                           const std::vector<std::string>& paths) {
    ExecResult result;
    for (const std::string& path : paths) {
        const std::vector<std::string> argv = expandTemplate(command_template, path);
        const std::vector<char*> child = childArgv(argv);
        ::pid_t process = -1;
        // posix_spawnp, never system(): the pieces never meet a shell, so a
        // path such as "x; rm -rf ~" stays one argument, while the program
        // itself is still looked up on PATH the way a shell would look for it.
        const int spawned = ::posix_spawnp(&process, argv[0].c_str(), nullptr, nullptr,
                                           const_cast<char* const*>(child.data()), environ);
        if (spawned != 0) {
            result.failures.push_back(argv[0] + ": could not spawn (" + std::strerror(spawned) +
                                      ") for " + path);
            continue;
        }
        ++result.ran;

        int status = 0;
        while (::waitpid(process, &status, 0) < 0 && errno == EINTR) {
        }
        if (WIFEXITED(status)) {
            const int code = WEXITSTATUS(status);
            if (code != 0)
                result.failures.push_back(argv[0] + ": exited with status " + std::to_string(code) +
                                          " for " + path);
        } else if (WIFSIGNALED(status)) {
            result.failures.push_back(argv[0] + ": killed by signal " +
                                      std::to_string(WTERMSIG(status)) + " for " + path);
        }
    }
    return result;
}

}  // namespace hyperfinder

#endif
