#include "cli.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "utf.h"

namespace {

using lanrd::host::CliCommand;
using lanrd::host::CliResult;

CliResult parse(std::initializer_list<std::wstring_view> args) {
    const std::vector<std::wstring_view> v(args);
    return lanrd::host::parseCommandLine(v);
}

void expectError(const CliResult& r, std::wstring_view mentions) {
    EXPECT_EQ(r.command, CliCommand::Error);
    EXPECT_NE(r.error.find(mentions), std::wstring::npos)
        << "error was: " << lanrd::toUtf8(r.error);
}

TEST(Cli, VersionFlag) {
    const CliResult r = parse({L"--version"});
    EXPECT_EQ(r.command, CliCommand::Version);
    EXPECT_TRUE(r.error.empty());
}

TEST(Cli, NoArgumentsShowsHelp) {
    EXPECT_EQ(parse({}).command, CliCommand::Help);
}

TEST(Cli, HelpFlags) {
    EXPECT_EQ(parse({L"--help"}).command, CliCommand::Help);
    EXPECT_EQ(parse({L"-h"}).command, CliCommand::Help);
}

TEST(Cli, Commands) {
    EXPECT_EQ(parse({L"run"}).command, CliCommand::Run);
    EXPECT_EQ(parse({L"probe"}).command, CliCommand::Probe);
    const CliResult pair = parse({L"pair"});
    EXPECT_EQ(pair.command, CliCommand::Pair);
    EXPECT_FALSE(pair.ip);
    EXPECT_FALSE(pair.yes);
    EXPECT_FALSE(pair.waitSeconds);
}

TEST(Cli, DataDirBeforeOrAfterCommand) {
    for (const CliResult& r : {parse({L"--data-dir", L"C:\\x y", L"probe"}),
                               parse({L"probe", L"--data-dir", L"C:\\x y"})}) {
        EXPECT_EQ(r.command, CliCommand::Probe);
        ASSERT_TRUE(r.dataDir);
        EXPECT_EQ(*r.dataDir, L"C:\\x y");
    }
}

TEST(Cli, PairWithIpWaitAndYes) {
    const CliResult r = parse({L"pair", L"--yes", L"--wait", L"30", L"--ip", L"192.168.1.20"});
    EXPECT_EQ(r.command, CliCommand::Pair);
    EXPECT_TRUE(r.yes);
    EXPECT_EQ(r.waitSeconds, 30);
    ASSERT_TRUE(r.ip);
    EXPECT_EQ(*r.ip, L"192.168.1.20");
}

TEST(Cli, PlanE2eInvocationParses) {
    // PLAN.md 9.3: lanrd-host --data-dir tests\e2e\data pair --ip 127.0.0.1
    const CliResult r = parse({L"--data-dir", L"tests\\e2e\\data", L"pair", L"--ip", L"127.0.0.1"});
    EXPECT_EQ(r.command, CliCommand::Pair);
    EXPECT_EQ(r.dataDir.value_or(L""), L"tests\\e2e\\data");
    EXPECT_EQ(r.ip.value_or(L""), L"127.0.0.1");
}

TEST(Cli, Errors) {
    expectError(parse({L"--bogus"}), L"--bogus");
    expectError(parse({L"bogus"}), L"bogus");
    expectError(parse({L"--version", L"extra"}), L"extra");
    expectError(parse({L"run", L"probe"}), L"probe");
    expectError(parse({L"--data-dir"}), L"--data-dir");
    expectError(parse({L"--data-dir", L""}), L"--data-dir");
    expectError(parse({L"--data-dir", L"a", L"--data-dir", L"b", L"run"}), L"more than once");
    expectError(parse({L"run", L"--ip", L"1.2.3.4"}), L"--ip");
    expectError(parse({L"probe", L"--yes"}), L"--yes");
    expectError(parse({L"run", L"--wait", L"5"}), L"--wait");
    expectError(parse({L"pair", L"--wait", L"0"}), L"--wait");
    expectError(parse({L"pair", L"--wait", L"5s"}), L"--wait");
    expectError(parse({L"pair", L"--show"}), L"--show");
    expectError(parse({L"--version", L"run"}), L"--version");
    expectError(parse({L"--version", L"--help"}), L"combined");
    expectError(parse({L"pair", L"--ip"}), L"--ip");
}

TEST(Cli, VersionStringIsProgramNameAndVersion) {
    EXPECT_EQ(lanrd::host::versionString(), std::string("lanrd-host ") + LANRD_VERSION);
}

}  // namespace
