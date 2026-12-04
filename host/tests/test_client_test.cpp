#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "drop_sim.h"
#include "options.h"

namespace {

using namespace lanrd::testclient;
using Args = std::vector<std::wstring_view>;

ParseResult parse(Args a) {
    return parseOptions(a);
}

TEST(TestClientOptions, ParsesEveryOption) {
    const auto r = parse({L"--device", L"d.txt", L"--seconds", L"30", L"--out", L"o.h264",
                          L"--drop-pct", L"5", L"--drop-burst", L"4", L"--drop-frame-pct", L"1.5",
                          L"--no-nack", L"--replace-test", L"--seed", L"42"});
    ASSERT_TRUE(r.options) << r.error;
    const Options& o = *r.options;
    EXPECT_EQ(o.device, L"d.txt");
    EXPECT_EQ(o.seconds, 30);
    EXPECT_EQ(o.out, L"o.h264");
    EXPECT_EQ(o.dropPct, 5.0);
    EXPECT_EQ(o.dropBurst, 4);
    EXPECT_EQ(o.dropFramePct, 1.5);
    EXPECT_TRUE(o.noNack);
    EXPECT_EQ(o.scenario, Scenario::Replace);
    EXPECT_EQ(o.seed, 42u);

    const auto d = parse({L"--device", L"d"});
    ASSERT_TRUE(d.options);
    EXPECT_EQ(d.options->seconds, 10);
    EXPECT_EQ(d.options->scenario, Scenario::Plain);
    EXPECT_EQ(d.options->dropBurst, 1);
}

TEST(TestClientOptions, RejectsBadInput) {
    for (const Args& a : std::vector<Args>{
             {},
             {L"--seconds", L"5"},
             {L"--device"},
             {L"--uri", L"u"},           // pairing needs --pair-out
             {L"--pair-out", L"c.txt"},  // ...and --uri
             {L"--uri", L"u", L"--pair-out", L"c", L"--device", L"d"},
             {L"--device", L"d", L"--seconds", L"0"},
             {L"--device", L"d", L"--seconds", L"abc"},
             {L"--device", L"d", L"--drop-pct", L"101"},
             {L"--device", L"d", L"--drop-burst", L"3"},  // without --drop-pct
             {L"--device", L"d", L"--restart-test", L"--replace-test"},
             {L"--device", L"d", L"--input-test", L"--restart-test"},
             {L"--device", L"d", L"--bogus"},
         }) {
        EXPECT_FALSE(parse(a).options) << a.size();
    }
    EXPECT_EQ(parse({L"--help"}).error, "help");
    EXPECT_EQ(parse({L"--device", L"d", L"--input-test"}).options->scenario, Scenario::Input);
}

TEST(DropSimulator, NoLossByDefaultAndAllAtHundredPercent) {
    DropSimulator none(0, 1, 0, 1);
    DropSimulator all(100, 1, 0, 1);
    for (std::uint64_t i = 0; i < 1000; ++i) {
        EXPECT_FALSE(none.shouldDrop(std::pair{std::uint8_t{1}, std::uint32_t(i)}, i, i));
        EXPECT_TRUE(all.shouldDrop(std::nullopt, i, i));
    }
    EXPECT_EQ(none.dropped(), 0u);
    EXPECT_EQ(all.dropped(), 1000u);
}

TEST(DropSimulator, RandomLossRateAndBursts) {
    DropSimulator one(1, 1, 0, 7);
    for (std::uint64_t i = 0; i < 200000; ++i) {
        one.shouldDrop(std::nullopt, i, i * 10);
    }
    EXPECT_NEAR(static_cast<double>(one.dropped()), 2000.0, 300.0);

    // Bursts: the same overall rate, in events of exactly B consecutive datagrams.
    DropSimulator burst(5, 4, 0, 7);
    int run = 0;
    std::vector<int> runs;
    for (std::uint64_t i = 0; i < 200000; ++i) {
        if (burst.shouldDrop(std::nullopt, i, i * 10)) {  // Back to back.
            ++run;
        } else if (run > 0) {
            runs.push_back(run);
            run = 0;
        }
    }
    ASSERT_FALSE(runs.empty());
    EXPECT_NEAR(static_cast<double>(burst.dropped()), 10000.0, 1000.0);  // 5% of 200000
    for (const int r : runs) {
        EXPECT_EQ(r % 4, 0) << r;  // Back-to-back events can join into a longer run.
    }
}

TEST(DropSimulator, ABurstEndsWhenDatagramsStopArriving) {
    // Datagrams 5 ms apart: a burst can never continue, so only fresh events (P/B = 12.5%
    // each) drop anything.
    DropSimulator e(50, 4, 0, 2);
    std::uint64_t t = 0;
    int longest = 0;
    int run = 0;
    for (std::uint64_t i = 0; i < 20000; ++i) {
        t += 5000;  // 5 ms between datagrams: no burst can continue.
        if (e.shouldDrop(std::nullopt, i, t)) {
            ++run;
            longest = std::max(longest, run);
        } else {
            run = 0;
        }
    }
    // Only fresh events (12.5% each) drop: runs of consecutive events are short.
    EXPECT_NEAR(static_cast<double>(e.dropped()), 2500.0, 300.0);
    EXPECT_LT(longest, 8);
}

TEST(DropSimulator, ChosenFramesLoseTheirFirstTwoCopiesOfEachPacket) {
    DropSimulator d(0, 1, 100, 3);  // Every frame chosen.
    const auto f = std::pair{std::uint8_t{1}, std::uint32_t{9}};
    EXPECT_TRUE(d.shouldDrop(f, 100, 0));  // Original
    EXPECT_TRUE(d.shouldDrop(f, 101, 0));
    EXPECT_TRUE(d.shouldDrop(f, 100, 0));   // First retransmission
    EXPECT_FALSE(d.shouldDrop(f, 100, 0));  // Second retransmission gets through.
    EXPECT_TRUE(d.shouldDrop(f, 101, 0));
    EXPECT_FALSE(d.shouldDrop(f, 101, 0));
    EXPECT_EQ(d.droppedFrames().size(), 1u);

    DropSimulator some(0, 1, 10, 5);
    for (std::uint32_t id = 0; id < 10000; ++id) {
        some.shouldDrop(std::pair{std::uint8_t{1}, id}, id, id);
    }
    EXPECT_NEAR(static_cast<double>(some.droppedFrames().size()), 1000.0, 150.0);
}

}  // namespace
