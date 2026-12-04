#include "encoder_process.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <type_traits>
#include <vector>

#include "lanrd/constants.h"

#include "cmdline_quote.h"
#include "power.h"
#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr size_t kMaxOutput = 64 * 1024;

struct AttributeListDeleter {
    void operator()(LPPROC_THREAD_ATTRIBUTE_LIST list) const noexcept {
        ::DeleteProcThreadAttributeList(list);
    }
};

// A process launched by launchInJob, already resumed.
struct Launched {
    win::UniqueHandle process;
    win::UniqueHandle job;     // KILL_ON_JOB_CLOSE: closing this kills the process tree.
    win::UniqueHandle output;  // Read end of the stdout/stderr pipe.
};

struct LaunchOutcome {
    std::optional<Launched> launched;
    std::wstring error;
};

// Launches `program` the way PLAN.md 6.1.3 requires: CREATE_SUSPENDED | CREATE_NO_WINDOW, stdin
// from NUL, stdout and stderr to one pipe, only those two handles inherited; then a job object
// with KILL_ON_JOB_CLOSE, the EcoQoS opt-out and HIGH_PRIORITY_CLASS, and only then resumed.
LaunchOutcome launchInJob(const std::wstring& program, const std::vector<std::wstring>& args) {
    using win::UniqueHandle;
    LaunchOutcome outcome;

    std::wstring commandLine;
    try {
        commandLine = buildCommandLine(program, args);
    } catch (const std::invalid_argument&) {
        outcome.error = L"invalid program path: " + program;
        return outcome;
    }

    // Pipe for the child's stdout and stderr. Only the write end is inheritable.
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readRaw = nullptr;
    HANDLE writeRaw = nullptr;
    if (!::CreatePipe(&readRaw, &writeRaw, &inheritable, 0)) {
        outcome.error = win::lastErrorMessage(L"CreatePipe");
        return outcome;
    }
    UniqueHandle readEnd(readRaw);
    UniqueHandle writeEnd(writeRaw);
    ::SetHandleInformation(readEnd.get(), HANDLE_FLAG_INHERIT, 0);

    UniqueHandle nul =
        win::makeHandle(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      &inheritable, OPEN_EXISTING, 0, nullptr));
    if (!nul) {
        outcome.error = win::lastErrorMessage(L"opening NUL");
        return outcome;
    }

    // Inherit exactly these two handles, nothing else the host has open.
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<std::byte> attrStorage(attrSize);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
    if (!::InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
        outcome.error = win::lastErrorMessage(L"InitializeProcThreadAttributeList");
        return outcome;
    }
    std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, AttributeListDeleter>
        attrGuard(attrList);
    HANDLE inherited[2] = {nul.get(), writeEnd.get()};
    if (!::UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                     sizeof(inherited), nullptr, nullptr)) {
        outcome.error = win::lastErrorMessage(L"UpdateProcThreadAttribute");
        return outcome;
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul.get();
    si.StartupInfo.hStdOutput = writeEnd.get();
    si.StartupInfo.hStdError = writeEnd.get();
    si.lpAttributeList = attrList;

    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(program.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
                          CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                          nullptr, nullptr, &si.StartupInfo, &pi)) {
        outcome.error = win::lastErrorMessage(L"CreateProcessW");
        return outcome;
    }
    UniqueHandle process(pi.hProcess);
    UniqueHandle thread(pi.hThread);
    writeEnd.reset();  // Only the child holds the write end now, so EOF means it exited.
    nul.reset();

    UniqueHandle job(::CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job ||
        !::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits,
                                   sizeof(limits)) ||
        !::AssignProcessToJobObject(job.get(), process.get())) {
        outcome.error = win::lastErrorMessage(L"setting up the job object");
        ::TerminateProcess(process.get(), 1);
        return outcome;
    }
    disablePowerThrottling(process.get());  // Best effort.
    ::SetPriorityClass(process.get(), HIGH_PRIORITY_CLASS);

    if (::ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        outcome.error = win::lastErrorMessage(L"ResumeThread");
        ::TerminateJobObject(job.get(), 1);
        return outcome;
    }
    outcome.launched = Launched{std::move(process), std::move(job), std::move(readEnd)};
    return outcome;
}

// Splits a byte stream into lines on \n or \r (FFmpeg uses \r for progress lines), dropping
// empty lines and passing on over-long lines in pieces. A throwing sink loses that line only.
class LineSplitter {
public:
    explicit LineSplitter(const EncoderProcess::LineSink& sink) : sink_(sink) {
        line_.reserve(EncoderProcess::kMaxLineBytes);
    }

    void feed(const char* data, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            const char c = data[i];
            if (c == '\n' || c == '\r') {
                flush();
            } else {
                line_.push_back(c);
                if (line_.size() == EncoderProcess::kMaxLineBytes) {
                    flush();
                }
            }
        }
    }

    void finish() { flush(); }

private:
    void flush() {
        if (line_.empty()) {
            return;
        }
        try {
            if (sink_) {
                sink_(line_);
            }
        } catch (...) {
        }
        line_.clear();
    }

    const EncoderProcess::LineSink& sink_;
    std::string line_;
};

}  // namespace

std::optional<std::wstring> resolveExecutable(std::wstring_view nameOrPath) {
    if (nameOrPath.empty()) {
        return std::nullopt;
    }
    std::error_code ec;
    if (nameOrPath.find_first_of(L"\\/:") != std::wstring_view::npos) {
        const std::filesystem::path p(nameOrPath);
        if (std::filesystem::is_regular_file(p, ec)) {
            return std::filesystem::absolute(p, ec).wstring();
        }
        return std::nullopt;
    }
    const std::wstring name(nameOrPath);
    wchar_t buffer[MAX_PATH * 4];
    const DWORD n = ::SearchPathW(nullptr, name.c_str(), L".exe",
                                  static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
    if (n == 0 || n >= std::size(buffer)) {
        return std::nullopt;
    }
    return std::wstring(buffer, n);
}

ProcessResult runProcessToCompletion(const std::wstring& program,
                                     const std::vector<std::wstring>& args,
                                     std::chrono::milliseconds timeout) {
    ProcessResult result;
    LaunchOutcome outcome = launchInJob(program, args);
    if (!outcome.launched) {
        result.launchError = std::move(outcome.error);
        return result;
    }
    Launched& child = *outcome.launched;
    result.started = true;

    std::string output;
    std::jthread reader([&output, pipe = child.output.get()] {
        try {
            char buffer[4096];
            DWORD n = 0;
            while (::ReadFile(pipe, buffer, sizeof(buffer), &n, nullptr) && n > 0) {
                output.append(buffer, n);
                if (output.size() > kMaxOutput) {
                    output.erase(0, output.size() - kMaxOutput);
                }
            }
        } catch (...) {
            // Out of memory while buffering output: stop reading; the exit code still counts.
        }
    });

    const DWORD waitMs = static_cast<DWORD>(timeout.count());
    if (::WaitForSingleObject(child.process.get(), waitMs) == WAIT_TIMEOUT) {
        result.timedOut = true;
        ::TerminateJobObject(child.job.get(), 1);
        ::WaitForSingleObject(child.process.get(), 5000);
    }
    child.job.reset();  // Kills anything still in the job, closing every copy of the pipe.
    reader.join();

    DWORD code = 0;
    ::GetExitCodeProcess(child.process.get(), &code);
    result.exitCode = code;
    result.output = std::move(output);
    return result;
}

// --- EncoderProcess ---

struct EncoderProcess::Launch {
    std::uint64_t id = 0;
    Launched child;
    win::UniqueHandle done;  // Manual-reset; set once onExit has returned.
    std::atomic<bool> stopRequested{false};
    LineSink onLine;
    ExitSink onExit;
    // Declared last, so they are joined before the handles above are closed.
    std::jthread logThread;
    std::jthread waitThread;

    bool finished() const { return ::WaitForSingleObject(done.get(), 0) == WAIT_OBJECT_0; }

    void logLoop() noexcept {
        win::setCurrentThreadName(L"ffmpeg-log");
        char buffer[4096];
        DWORD n = 0;
        try {
            LineSplitter lines(onLine);
            while (::ReadFile(child.output.get(), buffer, sizeof(buffer), &n, nullptr) && n > 0) {
                lines.feed(buffer, n);
            }
            lines.finish();
        } catch (...) {
            // Keep draining so FFmpeg never blocks on a full pipe.
            while (::ReadFile(child.output.get(), buffer, sizeof(buffer), &n, nullptr) && n > 0) {
            }
        }
    }

    void waitLoop() noexcept {
        win::setCurrentThreadName(L"ffmpeg-wait");
        ::WaitForSingleObject(child.process.get(), INFINITE);
        // Kill anything FFmpeg left in the job, so every copy of the pipe closes and the log
        // thread reaches the end; then report the exit after the last line has been logged.
        ::TerminateJobObject(child.job.get(), 1);
        logThread.join();
        EncoderExit exit;
        exit.launchId = id;
        ::GetExitCodeProcess(child.process.get(), &exit.exitCode);
        exit.stopRequested = stopRequested.load();
        try {
            if (onExit) {
                onExit(exit);
            }
        } catch (...) {
        }
        ::SetEvent(done.get());
    }
};

EncoderProcess::EncoderProcess(LineSink onLine, ExitSink onExit)
    : onLine_(std::move(onLine)), onExit_(std::move(onExit)) {}

EncoderProcess::~EncoderProcess() {
    stop(kFfmpegStopTimeout);
    stragglers_.clear();  // Joins any launch that outlived its stop() timeout.
}

void EncoderProcess::reapFinished() {
    std::erase_if(stragglers_, [](const std::unique_ptr<Launch>& l) { return l->finished(); });
}

bool EncoderProcess::running() const {
    return current_ && ::WaitForSingleObject(current_->child.process.get(), 0) == WAIT_TIMEOUT;
}

EncoderProcess::StartResult EncoderProcess::start(const std::wstring& program,
                                                  const std::vector<std::wstring>& args,
                                                  const std::filesystem::path& staleFile) {
    StartResult result;
    if (running()) {
        result.error = L"FFmpeg is already running";
        return result;
    }
    stop(kFfmpegStopTimeout);  // A previous launch that exited on its own: finish it off.

    if (!staleFile.empty()) {
        std::error_code ec;
        std::filesystem::remove(staleFile, ec);
        if (ec) {
            result.error =
                L"could not delete " + staleFile.wstring() + L": " + lanrd::fromUtf8(ec.message());
            return result;
        }
    }

    LaunchOutcome outcome = launchInJob(program, args);
    if (!outcome.launched) {
        result.error = std::move(outcome.error);
        return result;
    }

    auto launch = std::make_unique<Launch>();
    launch->id = nextLaunchId_++;
    launch->child = std::move(*outcome.launched);
    launch->onLine = onLine_;
    launch->onExit = onExit_;
    launch->done.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!launch->done) {
        result.error = win::lastErrorMessage(L"CreateEventW");
        ::TerminateJobObject(launch->child.job.get(), 1);
        return result;
    }
    try {
        launch->logThread = std::jthread([l = launch.get()] { l->logLoop(); });
        launch->waitThread = std::jthread([l = launch.get()] { l->waitLoop(); });
    } catch (const std::system_error& e) {
        // Killing the job closes the pipe, so a log thread that did start ends and is joined.
        ::TerminateJobObject(launch->child.job.get(), 1);
        result.error = L"could not start the FFmpeg threads: " + lanrd::fromUtf8(e.what());
        return result;
    }

    result.started = true;
    result.launchId = launch->id;
    current_ = std::move(launch);
    return result;
}

bool EncoderProcess::stop(std::chrono::milliseconds timeout) {
    reapFinished();
    if (!current_) {
        return true;
    }
    current_->stopRequested = true;
    ::TerminateJobObject(current_->child.job.get(), 1);
    const bool finished =
        ::WaitForSingleObject(current_->done.get(), static_cast<DWORD>(timeout.count())) ==
        WAIT_OBJECT_0;
    if (finished) {
        current_.reset();
    } else {
        stragglers_.push_back(std::move(current_));
    }
    return finished;
}

}  // namespace lanrd::host
