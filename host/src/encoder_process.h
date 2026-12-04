#pragma once

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lanrd::host {

// The outcome of running a child process to completion.
struct ProcessResult {
    bool started = false;   // false: launchError says why.
    bool timedOut = false;  // Killed after the timeout.
    DWORD exitCode = 0;     // Valid when started && !timedOut.
    std::string output;     // Combined stdout and stderr (last 64 KiB).
    std::wstring launchError;

    bool succeeded() const { return started && !timedOut && exitCode == 0; }
};

// Runs a program and waits for it. Injected so the probe logic can be tested without FFmpeg.
using ProcessRunner =
    std::function<ProcessResult(const std::wstring& program, const std::vector<std::wstring>& args,
                                std::chrono::milliseconds timeout)>;

// Finds an executable: a path (containing \, / or :) is used if the file exists; a bare name
// is searched for with SearchPathW, adding ".exe". Returns the full path, or nullopt.
std::optional<std::wstring> resolveExecutable(std::wstring_view nameOrPath);

// Launches `program` (a full path) the way PLAN.md 6.1.3 requires for FFmpeg:
//   CREATE_SUSPENDED | CREATE_NO_WINDOW, stdin from NUL, stdout+stderr to a pipe, only those
//   handles inherited; assigned to a job object with KILL_ON_JOB_CLOSE (so it dies with the
//   host); EcoQoS opt-out and HIGH_PRIORITY_CLASS; then resumed.
// Waits up to `timeout`, killing the job on timeout, and returns the exit code and output.
ProcessResult runProcessToCompletion(const std::wstring& program,
                                     const std::vector<std::wstring>& args,
                                     std::chrono::milliseconds timeout);

// How one launch of an EncoderProcess ended.
struct EncoderExit {
    std::uint64_t launchId = 0;  // From start(); lets the caller ignore exits of older launches.
    DWORD exitCode = 0;
    // true if stop() (or the destructor) was called before the exit was reported. A process that
    // died on its own just as it was being stopped also counts as stopped.
    bool stopRequested = false;
};

// The long-running FFmpeg of `run` (PLAN.md 6.1.3): launched like runProcessToCompletion, with
// its output passed line by line to a log sink, and its exit reported without anyone waiting.
//
// Threads: start(), stop() and running() are called from one thread (encoder-supervisor). Each
// launch has two named threads of its own: "ffmpeg-log" reads stdout/stderr and calls onLine for
// every line; "ffmpeg-wait" waits for the process, kills anything left in its job, lets the log
// thread drain, then calls onExit exactly once. Callbacks run on those threads, so they must only
// log or post an event, and must never call back into the EncoderProcess.
class EncoderProcess {
public:
    using LineSink = std::function<void(std::string_view line)>;
    using ExitSink = std::function<void(const EncoderExit& exit)>;

    // Lines longer than this are passed on in pieces.
    static constexpr std::size_t kMaxLineBytes = 4096;

    EncoderProcess(LineSink onLine, ExitSink onExit);
    ~EncoderProcess();  // Stops the current launch.
    EncoderProcess(const EncoderProcess&) = delete;
    EncoderProcess& operator=(const EncoderProcess&) = delete;

    struct StartResult {
        bool started = false;
        std::uint64_t launchId = 0;
        std::wstring error;
    };

    // Deletes `staleFile` first if it is non-empty (the SDP file, so a previous launch's SDP is
    // never read), then launches. Fails if a launch is still running.
    StartResult start(const std::wstring& program, const std::vector<std::wstring>& args,
                      const std::filesystem::path& staleFile = {});

    // Terminates the job (asking nothing of FFmpeg) and waits up to `timeout` for the launch to
    // finish, onExit included. Returns false if it didn't finish in time; its threads are then
    // kept and joined later, so stop() never blocks for longer than `timeout`. No-op when nothing
    // was started.
    bool stop(std::chrono::milliseconds timeout);

    // True from a successful start() until the process exits or is stopped.
    bool running() const;

private:
    struct Launch;
    void reapFinished();

    LineSink onLine_;
    ExitSink onExit_;
    std::uint64_t nextLaunchId_ = 1;
    std::unique_ptr<Launch> current_;
    std::vector<std::unique_ptr<Launch>> stragglers_;  // Stopped but not yet finished.
};

}  // namespace lanrd::host
