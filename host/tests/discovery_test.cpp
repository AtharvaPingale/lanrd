// D-066: the service announcement's names and records, and that Discovery registers once and
// removes the service when it ends.

#include "discovery.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace lanrd::host;

class FakeDnsSd : public DnsSdApi {
public:
    bool registerService(const ServiceAnnouncement& service, std::wstring& error) override {
        ++registered;
        last = service;
        if (!succeed) {
            error = L"no mDNS";
        }
        return succeed;
    }
    void unregisterService() override { ++unregistered; }

    bool succeed = true;
    int registered = 0;
    int unregistered = 0;
    ServiceAnnouncement last;
};

lanrd::pairing::HostId hostId() {
    return {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
}

TEST(Discovery, AnnouncementNamesTheHostIdAndPort) {
    const auto a = makeAnnouncement(hostId(), 9002, L"DESKTOP-ABC");
    EXPECT_EQ(a.instance, L"lanrd-0123456789abcdef._lanrd._tcp.local");
    EXPECT_EQ(a.host, L"DESKTOP-ABC.local");
    EXPECT_EQ(a.port, 9002);
    ASSERT_EQ(a.txt.size(), 2u);
    EXPECT_EQ(a.txt[0], (std::pair<std::wstring, std::wstring>{L"id", L"0123456789abcdef"}));
    EXPECT_EQ(a.txt[1], (std::pair<std::wstring, std::wstring>{L"v", L"2"}));
}

TEST(Discovery, TheHostNameIsAValidDnsLabel) {
    EXPECT_EQ(makeAnnouncement(hostId(), 1, L"my pc_1").host, L"my-pc-1.local");
    EXPECT_EQ(makeAnnouncement(hostId(), 1, L"").host, L"lanrd-host.local");
    EXPECT_EQ(makeAnnouncement(hostId(), 1, std::wstring(100, L'a')).host.size(),
              63u + std::wstring(L".local").size());
}

TEST(Discovery, RegistersOnStartAndUnregistersOnEnd) {
    FakeDnsSd api;
    {
        Discovery d(api, hostId(), 9002, L"pc");
        std::wstring error;
        EXPECT_TRUE(d.start(error));
        EXPECT_EQ(api.registered, 1);
        EXPECT_EQ(api.last.port, 9002);
        EXPECT_EQ(api.unregistered, 0);
    }
    EXPECT_EQ(api.unregistered, 1);
}

TEST(Discovery, AFailedRegistrationReportsTheErrorAndHasNothingToRemove) {
    FakeDnsSd api;
    api.succeed = false;
    {
        Discovery d(api, hostId(), 9002, L"pc");
        std::wstring error;
        EXPECT_FALSE(d.start(error));
        EXPECT_EQ(error, L"no mDNS");
    }
    EXPECT_EQ(api.unregistered, 0);
}

TEST(Discovery, TheComputerNameIsNeverEmpty) {
    EXPECT_FALSE(localComputerName().empty());
}

}  // namespace
