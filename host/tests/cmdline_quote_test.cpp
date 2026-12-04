#include "cmdline_quote.h"

#include <windows.h>

#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <shellapi.h>

#include "utf.h"

namespace {

using lanrd::host::buildCommandLine;
using lanrd::host::quoteArgument;

// Parses a command line with Windows' own parser, which follows the same rules as the CRT for
// everything quoteArgument produces.
std::vector<std::wstring> splitWithWindows(const std::wstring& commandLine) {
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(commandLine.c_str(), &argc);
    std::vector<std::wstring> out;
    if (argv != nullptr) {
        out.assign(argv, argv + argc);
        ::LocalFree(argv);
    }
    return out;
}

TEST(CmdlineQuote, PlainArgumentsAreUnchanged) {
    EXPECT_EQ(quoteArgument(L"-c:v"), L"-c:v");
    EXPECT_EQ(quoteArgument(L"ddagrab=output_idx=0:framerate=60"),
              L"ddagrab=output_idx=0:framerate=60");
    EXPECT_EQ(quoteArgument(L"C:\\no\\spaces\\"), L"C:\\no\\spaces\\");
}

TEST(CmdlineQuote, KnownCases) {
    EXPECT_EQ(quoteArgument(L""), L"\"\"");
    EXPECT_EQ(quoteArgument(L"a b"), L"\"a b\"");
    EXPECT_EQ(quoteArgument(L"a\"b"), L"\"a\\\"b\"");
    EXPECT_EQ(quoteArgument(L"C:\\Program Files\\"), L"\"C:\\Program Files\\\\\"");
    EXPECT_EQ(quoteArgument(L"a\\\"b c"), L"\"a\\\\\\\"b c\"");
    EXPECT_EQ(quoteArgument(L"tab\there"), L"\"tab\there\"");
}

TEST(CmdlineQuote, RoundTripsThroughCommandLineToArgvW) {
    const std::vector<std::wstring> args = {L"plain",
                                            L"",
                                            L"with space",
                                            L"quote\"inside",
                                            L"trailing\\",
                                            L"trailing space\\",
                                            L"\\\\server\\share\\x y\\",
                                            L"a\\\\\"b",
                                            L"\"",
                                            L"\\",
                                            L"\\\"",
                                            L" ",
                                            L"\t",
                                            L"rtp://127.0.0.1:5004?pkt_size=1400",
                                            L"C:\\Users\\Ünïcødé User\\stream.sdp",
                                            L"emoji 👋 and 世界"};
    const std::wstring line = buildCommandLine(L"C:\\Program Files\\FFmpeg\\ffmpeg.exe", args);
    const std::vector<std::wstring> parsed = splitWithWindows(line);
    ASSERT_EQ(parsed.size(), args.size() + 1) << lanrd::toUtf8(line);
    EXPECT_EQ(parsed[0], L"C:\\Program Files\\FFmpeg\\ffmpeg.exe");
    for (size_t i = 0; i < args.size(); ++i) {
        EXPECT_EQ(parsed[i + 1], args[i]) << "argument " << i;
    }
}

TEST(CmdlineQuote, ProgramNameRules) {
    const std::vector<std::wstring> none;
    EXPECT_EQ(buildCommandLine(L"ffmpeg", none), L"ffmpeg");
    EXPECT_EQ(buildCommandLine(L"C:\\A B\\ffmpeg.exe", none), L"\"C:\\A B\\ffmpeg.exe\"");
    EXPECT_THROW(buildCommandLine(L"", none), std::invalid_argument);
    EXPECT_THROW(buildCommandLine(L"bad\"name", none), std::invalid_argument);
}

}  // namespace
