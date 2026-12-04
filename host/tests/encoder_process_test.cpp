#include "encoder_process.h"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/constants.h"

#include "utf.h"

namespace {

using namespace std::chrono_literals;
using lanrd::host::resolveExecutable;
using lanrd::host::runProcessToCompletion;

std::wstring cmdExe() {
    const auto cmd = resolveExecutable(L"cmd");
    EXPECT_TRUE(cmd) << "cmd.exe not found";
    return cmd.value_or(L"C:\\Windows\\System32\\cmd.exe");
}

TEST(EncoderProcess, ResolvesExecutables) {
    EXPECT_TRUE(resolveExecutable(L"cmd"));
    EXPECT_TRUE(resolveExecutable(L"cmd.exe"));
    EXPECT_FALSE(resolveExecutable(L"definitely-not-a-real-program-lanrd"));
    EXPECT_FALSE(resolveExecutable(L"C:\\no\\such\\dir\\ffmpeg.exe"));
    EXPECT_FALSE(resolveExecutable(L""));
}

TEST(EncoderProcess, CapturesExitCodeAndCombinedOutput) {
    const auto r = runProcessToCompletion(
        cmdExe(), {L"/d", L"/c", L"echo to-stdout& echo to-stderr 1>&2& exit /b 3"}, 10s);
    ASSERT_TRUE(r.started) << lanrd::toUtf8(r.launchError);
    EXPECT_FALSE(r.timedOut);
    EXPECT_EQ(r.exitCode, 3u);
    EXPECT_FALSE(r.succeeded());
    EXPECT_NE(r.output.find("to-stdout"), std::string::npos) << r.output;
    EXPECT_NE(r.output.find("to-stderr"), std::string::npos) << r.output;
}

TEST(EncoderProcess, StdinIsNul) {
    // `set /p` reads a line from stdin; with NUL it returns immediately instead of waiting.
    const auto r = runProcessToCompletion(cmdExe(), {L"/d", L"/c", L"set /p x= & exit /b 0"}, 10s);
    ASSERT_TRUE(r.started);
    EXPECT_FALSE(r.timedOut);
}

TEST(EncoderProcess, KillsTheProcessOnTimeout) {
    const auto start = std::chrono::steady_clock::now();
    const auto r =
        runProcessToCompletion(cmdExe(), {L"/d", L"/c", L"ping -n 30 127.0.0.1 >NUL"}, 500ms);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    ASSERT_TRUE(r.started);
    EXPECT_TRUE(r.timedOut);
    EXPECT_FALSE(r.succeeded());
    EXPECT_LT(elapsed, 10s);  // ping (a child of cmd, in the same job) was killed too.
}

TEST(EncoderProcess, ReportsLaunchFailure) {
    const auto r = runProcessToCompletion(L"C:\\no\\such\\program.exe", {}, 1s);
    EXPECT_FALSE(r.started);
    EXPECT_FALSE(r.launchError.empty());
}

// --- The long-running EncoderProcess ---

using lanrd::host::EncoderExit;
using lanrd::host::EncoderProcess;

// Collects what the EncoderProcess threads report. Declare it before the EncoderProcess so it
// outlives the threads.
class Recorder {
public:
    EncoderProcess::LineSink lineSink() {
        return [this](std::string_view line) {
            std::lock_guard lock(mutex_);
            lines_.emplace_back(line);
        };
    }
    EncoderProcess::ExitSink exitSink() {
        return [this](const EncoderExit& exit) {
            {
                std::lock_guard lock(mutex_);
                exits_.push_back(exit);
            }
            cv_.notify_all();
        };
    }
    bool waitForExits(std::size_t n, std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] { return exits_.size() >= n; });
    }
    std::vector<std::string> lines() {
        std::lock_guard lock(mutex_);
        return lines_;
    }
    std::vector<EncoderExit> exits() {
        std::lock_guard lock(mutex_);
        return exits_;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<std::string> lines_;
    std::vector<EncoderExit> exits_;
};

std::vector<std::wstring> cmdArgs(const std::wstring& script) {
    return {L"/d", L"/c", script};
}

const std::wstring kLongRunning = L"ping -n 30 127.0.0.1 >NUL";

TEST(EncoderProcessRun, LogsEveryLineThenReportsTheExit) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    // stdout and stderr, CRLF line ends, and a last line without one.
    const auto r =
        p.start(cmdExe(), cmdArgs(L"echo first& 1>&2 echo second& <nul set /p=partial& exit /b 7"));
    ASSERT_TRUE(r.started) << lanrd::toUtf8(r.error);
    EXPECT_EQ(r.launchId, 1u);
    ASSERT_TRUE(rec.waitForExits(1, 10s));

    // The exit is reported only after the last line was logged.
    EXPECT_EQ(rec.lines(), (std::vector<std::string>{"first", "second", "partial"}));
    const EncoderExit exit = rec.exits().at(0);
    EXPECT_EQ(exit.launchId, 1u);
    EXPECT_EQ(exit.exitCode, 7u);
    EXPECT_FALSE(exit.stopRequested);
    EXPECT_FALSE(p.running());
}

TEST(EncoderProcessRun, StopTerminatesAndReportsAStoppedExit) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(kLongRunning)).started);
    EXPECT_TRUE(p.running());

    const auto begin = std::chrono::steady_clock::now();
    EXPECT_TRUE(p.stop(lanrd::kFfmpegStopTimeout));
    EXPECT_LT(std::chrono::steady_clock::now() - begin, lanrd::kFfmpegStopTimeout);
    EXPECT_FALSE(p.running());

    // stop() returns after onExit did, so the exit is already recorded.
    ASSERT_EQ(rec.exits().size(), 1u);
    EXPECT_TRUE(rec.exits()[0].stopRequested);

    EXPECT_TRUE(p.stop(lanrd::kFfmpegStopTimeout));  // Nothing to stop: no second report.
    EXPECT_EQ(rec.exits().size(), 1u);
}

TEST(EncoderProcessRun, RefusesASecondStartAndNumbersLaunches) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(kLongRunning)).started);
    const auto second = p.start(cmdExe(), cmdArgs(kLongRunning));
    EXPECT_FALSE(second.started);
    EXPECT_FALSE(second.error.empty());

    ASSERT_TRUE(p.stop(lanrd::kFfmpegStopTimeout));
    const auto third = p.start(cmdExe(), cmdArgs(L"exit /b 0"));
    ASSERT_TRUE(third.started);
    EXPECT_EQ(third.launchId, 2u);
    ASSERT_TRUE(rec.waitForExits(2, 10s));
    EXPECT_EQ(rec.exits()[1].launchId, 2u);
    EXPECT_FALSE(rec.exits()[1].stopRequested);

    // A launch that ended on its own doesn't block the next start.
    const auto fourth = p.start(cmdExe(), cmdArgs(L"exit /b 0"));
    ASSERT_TRUE(fourth.started) << lanrd::toUtf8(fourth.error);
    EXPECT_EQ(fourth.launchId, 3u);
    ASSERT_TRUE(rec.waitForExits(3, 10s));
}

TEST(EncoderProcessRun, DeletesTheStaleFileBeforeLaunching) {
    const auto stale = std::filesystem::temp_directory_path() /
                       (L"lanrd-stale-" + std::to_wstring(::GetCurrentProcessId()) + L".sdp");
    {
        std::ofstream(stale) << "v=0\n";
    }
    ASSERT_TRUE(std::filesystem::exists(stale));

    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    // The child checks for the file itself: exit code 1 means it was already gone at launch.
    const std::wstring script =
        L"if exist \"" + stale.wstring() + L"\" (exit /b 0) else (exit /b 1)";
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(script), stale).started);
    ASSERT_TRUE(rec.waitForExits(1, 10s));
    EXPECT_EQ(rec.exits()[0].exitCode, 1u);
    EXPECT_FALSE(std::filesystem::exists(stale));

    // A missing stale file is fine.
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(L"exit /b 0"), stale).started);
    ASSERT_TRUE(rec.waitForExits(2, 10s));
}

TEST(EncoderProcessRun, LaunchFailureReportsAnErrorAndNoExit) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    const auto r = p.start(L"C:\\no\\such\\program.exe", {});
    EXPECT_FALSE(r.started);
    EXPECT_FALSE(r.error.empty());
    EXPECT_FALSE(p.running());
    EXPECT_TRUE(p.stop(lanrd::kFfmpegStopTimeout));
    EXPECT_TRUE(rec.exits().empty());
}

TEST(EncoderProcessRun, DestructorStopsTheProcess) {
    Recorder rec;
    const auto begin = std::chrono::steady_clock::now();
    {
        EncoderProcess p(rec.lineSink(), rec.exitSink());
        ASSERT_TRUE(p.start(cmdExe(), cmdArgs(kLongRunning)).started);
    }
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 5s);
    ASSERT_EQ(rec.exits().size(), 1u);
    EXPECT_TRUE(rec.exits()[0].stopRequested);
}

TEST(EncoderProcessRun, ExitIsReportedWhenALeftoverChildHoldsThePipe) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    // cmd exits at once, but the ping it started in the background still has the pipe open.
    // Killing the job's leftovers lets the exit be reported now instead of after ~30 s.
    const auto begin = std::chrono::steady_clock::now();
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(L"start /b ping -n 30 127.0.0.1& exit /b 0")).started);
    ASSERT_TRUE(rec.waitForExits(1, 10s));
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 10s);
    EXPECT_FALSE(rec.exits()[0].stopRequested);
}

TEST(EncoderProcessRun, LongLinesArePassedOnInPieces) {
    Recorder rec;
    EncoderProcess p(rec.lineSink(), rec.exitSink());
    const std::size_t total = EncoderProcess::kMaxLineBytes + 904;
    ASSERT_TRUE(p.start(cmdExe(), cmdArgs(L"echo " + std::wstring(total, L'x'))).started);
    ASSERT_TRUE(rec.waitForExits(1, 10s));
    const auto lines = rec.lines();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], std::string(EncoderProcess::kMaxLineBytes, 'x'));
    EXPECT_EQ(lines[1], std::string(904, 'x'));
}

}  // namespace
