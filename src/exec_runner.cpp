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

// The batch twin: the command runs once, so "{}" means every path. A token
// that is exactly "{}" fans out into one argument per path; a token that only
// contains "{}" gets the paths joined by single spaces (textually - paths
// with spaces blur together there, which the exact-token form avoids); a
// template without the placeholder gets the paths appended, xargs style.
std::vector<std::string> expandBatchTemplate(const std::vector<std::string>& command_template,
                                             const std::vector<std::string>& paths) {
    std::vector<std::string> argv;
    argv.reserve(command_template.size() + paths.size());
    std::string joined;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (i > 0) joined.push_back(' ');
        joined.append(paths[i]);
    }
    bool substituted = false;
    for (const std::string& token : command_template) {
        if (token == "{}") {
            substituted = true;
            argv.insert(argv.end(), paths.begin(), paths.end());
        } else if (token.find("{}") == std::string::npos) {
            argv.push_back(token);
        } else {
            substituted = true;
            std::string expanded;
            std::size_t copied = 0;
            for (std::size_t hit = token.find("{}"); hit != std::string::npos;
                 hit = token.find("{}", copied)) {
                expanded.append(token, copied, hit - copied);
                expanded.append(joined);
                copied = hit + 2;
            }
            expanded.append(token, copied, std::string::npos);
            argv.push_back(std::move(expanded));
        }
    }
    if (!substituted) argv.insert(argv.end(), paths.begin(), paths.end());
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

#include <cwctype>

namespace {

// Paths arrive as UTF-8 (that is the program's one string encoding), and
// CreateProcessW wants UTF-16, so the same conversion the command line uses at
// process start runs in reverse here.
std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    const int length =
        ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(),
                          length);
    return wide;
}

std::wstring lowerAscii(std::wstring text) {
    for (wchar_t& c : text) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return text;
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

std::wstring environmentVariable(const wchar_t* name) {
    const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD written = ::GetEnvironmentVariableW(name, value.data(), needed);
    value.resize(written < needed ? written : 0);
    return value;
}

std::vector<std::wstring> splitList(const std::wstring& list) {
    std::vector<std::wstring> parts;
    std::size_t begin = 0;
    while (begin <= list.size()) {
        std::size_t end = list.find(L';', begin);
        if (end == std::wstring::npos) end = list.size();
        std::wstring part = list.substr(begin, end - begin);
        // PATH entries may be quoted ("C:\Program Files\x"); the quotes are
        // not part of the directory name.
        if (part.size() >= 2 && part.front() == L'"' && part.back() == L'"')
            part = part.substr(1, part.size() - 2);
        if (!part.empty()) parts.push_back(std::move(part));
        begin = end + 1;
    }
    return parts;
}

bool isRegularFile(const std::wstring& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// The extension of the last path component, lower-cased, with its dot; empty
// when there is none.
std::wstring extensionOf(const std::wstring& name) {
    const std::size_t separator = name.find_last_of(L"\\/:");
    const std::size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos) return {};
    if (separator != std::wstring::npos && dot < separator) return {};
    return lowerAscii(name.substr(dot));
}

std::wstring systemDirectory() {
    wchar_t buffer[MAX_PATH];
    const UINT length = ::GetSystemDirectoryW(buffer, MAX_PATH);
    return length > 0 && length < MAX_PATH ? std::wstring(buffer, length) : std::wstring();
}

std::wstring windowsDirectory() {
    wchar_t buffer[MAX_PATH];
    const UINT length = ::GetSystemWindowsDirectoryW(buffer, MAX_PATH);
    return length > 0 && length < MAX_PATH ? std::wstring(buffer, length) : std::wstring();
}

// The file names to try for `name` in one directory, shell style: a name
// whose extension is listed in PATHEXT is taken as it is, anything else gets
// every PATHEXT extension appended in order.
std::vector<std::wstring> candidateNames(const std::wstring& name) {
    std::vector<std::wstring> extensions;
    for (const std::wstring& extension : splitList(environmentVariable(L"PATHEXT")))
        extensions.push_back(lowerAscii(extension));
    if (extensions.empty()) extensions = {L".com", L".exe", L".bat", L".cmd"};

    const std::wstring own = extensionOf(name);
    for (const std::wstring& extension : extensions) {
        if (!own.empty() && own == extension) return {name};
    }
    std::vector<std::wstring> names;
    names.reserve(extensions.size());
    for (const std::wstring& extension : extensions)
        names.push_back(name + extension);
    return names;
}

}  // namespace

namespace hyperfinder {
namespace detail {

std::wstring resolveWindowsProgram(const std::wstring& program) {
    if (program.empty()) return {};

    // A name with a directory part is a path the user chose deliberately,
    // relative names included (".\tool.exe"); it is used as it is.
    if (program.find_first_of(L"\\/:") != std::wstring::npos) {
        if (isRegularFile(program)) return program;
        for (const std::wstring& candidate : candidateNames(program)) {
            if (isRegularFile(candidate)) return candidate;
        }
        return {};
    }

    // A bare name is looked up on PATH and then in the system directories -
    // never in the current directory. CreateProcessW's own search would try
    // the current directory before PATH, so a hostile "git.exe" sitting in
    // the directory being searched would run instead of the real one (the
    // same class of bug as CVE-2021-3013). A user who wants the current
    // directory says so with ".\name" or by listing "." on PATH.
    std::vector<std::wstring> directories = splitList(environmentVariable(L"PATH"));
    directories.push_back(systemDirectory());
    directories.push_back(windowsDirectory());

    const std::vector<std::wstring> names = candidateNames(program);
    for (const std::wstring& directory : directories) {
        if (directory.empty()) continue;
        std::wstring base = directory;
        if (base.back() != L'\\' && base.back() != L'/') base.push_back(L'\\');
        for (const std::wstring& name : names) {
            const std::wstring candidate = base + name;
            if (isRegularFile(candidate)) return candidate;
        }
    }
    return {};
}

bool isWindowsBatchFile(const std::wstring& program) {
    const std::wstring extension = extensionOf(program);
    return extension == L".bat" || extension == L".cmd";
}

bool isSafeBatchArgument(const std::wstring& argument) {
    // Inside the double quotes this runner wraps around every batch argument,
    // cmd.exe treats & | < > ( ) ^ and spaces as plain text, and delayed
    // expansion is switched off, so ! is plain text too. What it still acts
    // on is % (variable expansion happens even inside quotes), a quote (which
    // would end the quoted region) and a line break (which ends the command).
    return argument.find_first_of(L"%\"\r\n") == std::wstring::npos;
}

}  // namespace detail
}  // namespace hyperfinder

namespace {

using hyperfinder::ExecResult;

// Spawns argv once, waits for it and records the outcome. `subject` carries
// the per-run context (" for <path>" or " with N path(s)") for the failure
// lines. Returns true when a process was actually started.
bool spawnAndWait(const std::vector<std::string>& argv, const std::string& subject,
                  ExecResult& result) {
    const std::string& program = argv[0];
    const std::wstring resolved = hyperfinder::detail::resolveWindowsProgram(utf8ToWide(program));
    if (resolved.empty()) {
        result.failures.push_back(program + ": could not spawn (not found on PATH)" + subject);
        return false;
    }

    std::wstring application = resolved;
    std::wstring command_line;
    if (hyperfinder::detail::isWindowsBatchFile(resolved)) {
        // CreateProcessW hands a .bat or .cmd to cmd.exe, which re-parses the
        // whole command line: a file named "a&calc.txt" would start calc. The
        // interpreter is invoked explicitly instead, with AutoRun disabled
        // (/d), delayed expansion off (/v:OFF) and /s so the outer quotes are
        // the only ones it strips; every argument is quoted, and the few
        // characters cmd.exe still interprets inside quotes are refused.
        std::vector<std::wstring> pieces{resolved};
        for (std::size_t i = 1; i < argv.size(); ++i)
            pieces.push_back(utf8ToWide(argv[i]));
        for (const std::wstring& piece : pieces) {
            if (!hyperfinder::detail::isSafeBatchArgument(piece)) {
                result.failures.push_back(
                    program +
                    ": refusing to run a batch script with an argument that contains %, a "
                    "quote or a line break (cmd.exe would interpret it)" +
                    subject);
                return false;
            }
        }
        const std::wstring system = systemDirectory();
        if (system.empty()) {
            result.failures.push_back(program + ": could not locate cmd.exe" + subject);
            return false;
        }
        application = system + L"\\cmd.exe";
        command_line = L"cmd.exe /d /e:ON /v:OFF /s /c \"";
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            if (i > 0) command_line.push_back(L' ');
            command_line.push_back(L'"');
            command_line.append(pieces[i]);
            command_line.push_back(L'"');
        }
        command_line.push_back(L'"');
    } else {
        for (std::size_t i = 0; i < argv.size(); ++i) {
            if (i > 0) command_line.push_back(L' ');
            command_line.append(quoteWindowsArg(utf8ToWide(argv[i])));
        }
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(application.c_str(), command_line.data(), nullptr, nullptr, FALSE, 0,
                          nullptr, nullptr, &startup, &process)) {
        result.failures.push_back(program + ": could not spawn (error " +
                                  std::to_string(::GetLastError()) + ")" + subject);
        return false;
    }
    ::CloseHandle(process.hThread);
    ::WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 0;
    const BOOL have_code = ::GetExitCodeProcess(process.hProcess, &exit_code);
    ::CloseHandle(process.hProcess);
    if (!have_code) {
        result.failures.push_back(program + ": could not read the exit status" + subject);
    } else if (exit_code != 0) {
        result.failures.push_back(program + ": exited with status " + std::to_string(exit_code) +
                                  subject);
    }
    return true;
}

}  // namespace

namespace hyperfinder {

ExecResult runExecPerMatch(const std::vector<std::string>& command_template,
                           const std::vector<std::string>& paths) {
    ExecResult result;
    if (command_template.empty()) return result;
    for (const std::string& path : paths) {
        // One process per path, waited on before the next starts: the output
        // of the commands stays in the order the results were found.
        if (spawnAndWait(expandTemplate(command_template, path), " for " + path, result))
            ++result.ran;
    }
    return result;
}

ExecResult runExecBatch(const std::vector<std::string>& command_template,
                        const std::vector<std::string>& paths) {
    ExecResult result;
    if (paths.empty() || command_template.empty()) return result;
    // One process for every path at once; when the command line outgrows the
    // Windows limit the spawn fails and the reason is reported like any
    // other failure.
    if (spawnAndWait(expandBatchTemplate(command_template, paths),
                     " with " + std::to_string(paths.size()) + " path(s)", result))
        result.ran = 1;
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

// Shared by the two runners: waits for the child once (restarting when a
// signal interrupts the wait) and records what came back. `subject` carries
// the per-path context (" for <path>"); the batch form passes an empty
// string because there is no single path to blame.
void collectOutcome(::pid_t process, const std::string& program, const std::string& subject,
                    ExecResult& result) {
    int status = 0;
    while (::waitpid(process, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) {
        const int code = WEXITSTATUS(status);
        if (code != 0)
            result.failures.push_back(program + ": exited with status " + std::to_string(code) +
                                      subject);
    } else if (WIFSIGNALED(status)) {
        result.failures.push_back(program + ": killed by signal " +
                                  std::to_string(WTERMSIG(status)) + subject);
    }
}

}  // namespace

ExecResult runExecPerMatch(const std::vector<std::string>& command_template,
                           const std::vector<std::string>& paths) {
    ExecResult result;
    // Without a template the path itself would become the program to run.
    if (command_template.empty()) return result;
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
        collectOutcome(process, argv[0], " for " + path, result);
    }
    return result;
}

ExecResult runExecBatch(const std::vector<std::string>& command_template,
                        const std::vector<std::string>& paths) {
    ExecResult result;
    if (paths.empty() || command_template.empty()) return result;
    const std::vector<std::string> argv = expandBatchTemplate(command_template, paths);
    const std::vector<char*> child = childArgv(argv);
    ::pid_t process = -1;
    // Same contract as the per-match runner: posix_spawnp, no shell, PATH
    // lookup for the program itself. When the argument list outgrows the
    // kernel's limit the spawn fails with E2BIG and that is reported, not
    // hidden.
    const int spawned = ::posix_spawnp(&process, argv[0].c_str(), nullptr, nullptr,
                                       const_cast<char* const*>(child.data()), environ);
    if (spawned != 0) {
        result.failures.push_back(argv[0] + ": could not spawn (" + std::strerror(spawned) +
                                  ") with " + std::to_string(paths.size()) + " path(s)");
        return result;
    }
    result.ran = 1;
    collectOutcome(process, argv[0], "", result);
    return result;
}

}  // namespace hyperfinder

#endif
