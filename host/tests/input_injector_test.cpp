#include "input_injector.h"

#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace lanrd::host;

class RecordingSink : public IInputSink {
public:
    void send(std::span<INPUT> inputs) override {
        calls.emplace_back(inputs.begin(), inputs.end());
    }
    std::vector<INPUT> all() const {
        std::vector<INPUT> v;
        for (const auto& c : calls)
            v.insert(v.end(), c.begin(), c.end());
        return v;
    }
    std::vector<std::vector<INPUT>> calls;
};

// The inverse of absoluteFromPixel, to check where SendInput would put the cursor.
double pixelFromAbsolute(int vleft, int vwidth, int a) {
    return vleft + static_cast<double>(a) * (vwidth - 1) / 65535.0;
}

TEST(CoordMapper, CornersMapExactlyAndTheCenterWithinAPixel) {
    const ScreenRect m{0, 0, 3440, 1440};
    const CoordMapper c(m, m);
    EXPECT_EQ(c.toPixel(0, 0), (std::pair{0, 0}));
    EXPECT_EQ(c.toPixel(65535, 65535), (std::pair{3439, 1439}));
    EXPECT_EQ(c.toAbsolute(0, 0), (std::pair{0, 0}));
    EXPECT_EQ(c.toAbsolute(65535, 65535), (std::pair{65535, 65535}));
    const auto [cx, cy] = c.toPixel(32768, 32768);
    EXPECT_NEAR(cx, 1719.5, 1.0);
    EXPECT_NEAR(cy, 719.5, 1.0);
}

TEST(CoordMapper, ASecondaryMonitorWithNegativeCoordinates) {
    // A 1920x1080 monitor left of a 3440x1440 primary.
    const ScreenRect monitor{-1920, 0, 1920, 1080};
    const ScreenRect virt{-1920, 0, 1920 + 3440, 1440};
    const CoordMapper c(monitor, virt);
    EXPECT_EQ(c.toPixel(0, 0), (std::pair{-1920, 0}));
    EXPECT_EQ(c.toPixel(65535, 65535), (std::pair{-1, 1079}));
    for (const auto& [x, y, px, py] :
         std::vector<std::tuple<std::uint16_t, std::uint16_t, int, int>>{
             {0, 0, -1920, 0}, {65535, 65535, -1, 1079}, {32768, 32768, -960, 540}}) {
        const auto [ax, ay] = c.toAbsolute(x, y);
        EXPECT_NEAR(pixelFromAbsolute(virt.left, virt.width, ax), px, 1.0) << x;
        EXPECT_NEAR(pixelFromAbsolute(virt.top, virt.height, ay), py, 1.0) << y;
    }
}

class InjectorTest : public ::testing::Test {
protected:
    RecordingSink sink_;
    InputInjector inj_{sink_, CoordMapper({0, 0, 1920, 1080}, {0, 0, 1920, 1080}),
                       [](std::uint16_t vk) { return static_cast<std::uint16_t>(vk + 1000); }};
};

TEST_F(InjectorTest, MoveIsAbsoluteOverTheVirtualDesktop) {
    inj_.moveAbs(65535, 0);
    ASSERT_EQ(sink_.calls.size(), 1u);
    const INPUT& in = sink_.calls[0][0];
    EXPECT_EQ(in.type, static_cast<DWORD>(INPUT_MOUSE));
    EXPECT_EQ(in.mi.dwFlags, static_cast<DWORD>(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                                                MOUSEEVENTF_VIRTUALDESK));
    EXPECT_EQ(in.mi.dx, 65535);
    EXPECT_EQ(in.mi.dy, 0);
}

TEST_F(InjectorTest, AButtonMovesThenPressesInOneCall) {
    EXPECT_TRUE(inj_.button(1, true, 0, 65535));
    ASSERT_EQ(sink_.calls.size(), 1u);
    ASSERT_EQ(sink_.calls[0].size(), 2u);
    EXPECT_TRUE(sink_.calls[0][0].mi.dwFlags & MOUSEEVENTF_MOVE);
    EXPECT_TRUE(sink_.calls[0][1].mi.dwFlags & MOUSEEVENTF_LEFTDOWN);
    EXPECT_EQ(sink_.calls[0][1].mi.dy, 65535);
    EXPECT_EQ(inj_.heldButtons(), 1u);
    EXPECT_TRUE(inj_.button(1, false, 0, 65535));
    EXPECT_TRUE(sink_.calls[1][1].mi.dwFlags & MOUSEEVENTF_LEFTUP);
    EXPECT_EQ(inj_.heldButtons(), 0u);
    EXPECT_TRUE(inj_.button(2, true, 1, 1));
    EXPECT_TRUE(sink_.calls[2][1].mi.dwFlags & MOUSEEVENTF_RIGHTDOWN);
    EXPECT_TRUE(inj_.button(3, true, 1, 1));
    EXPECT_TRUE(sink_.calls[3][1].mi.dwFlags & MOUSEEVENTF_MIDDLEDOWN);
    EXPECT_FALSE(inj_.button(4, true, 1, 1));
    EXPECT_EQ(sink_.calls.size(), 4u);
}

TEST_F(InjectorTest, ScrollSendsVerticalAndHorizontalWheels) {
    inj_.scroll(-120, 240);
    ASSERT_EQ(sink_.calls.at(0).size(), 2u);
    EXPECT_EQ(sink_.calls[0][0].mi.dwFlags, static_cast<DWORD>(MOUSEEVENTF_WHEEL));
    EXPECT_EQ(static_cast<LONG>(sink_.calls[0][0].mi.mouseData), 240);
    EXPECT_EQ(sink_.calls[0][1].mi.dwFlags, static_cast<DWORD>(MOUSEEVENTF_HWHEEL));
    EXPECT_EQ(static_cast<LONG>(sink_.calls[0][1].mi.mouseData), -120);
    inj_.scroll(0, 0);
    EXPECT_EQ(sink_.calls.size(), 1u);
}

TEST_F(InjectorTest, KeysDeriveTheScanCodeAndCarryFlags) {
    inj_.key(VK_DELETE, 0, true, true);
    const INPUT& down = sink_.calls[0][0];
    EXPECT_EQ(down.ki.wVk, VK_DELETE);
    EXPECT_EQ(down.ki.wScan, VK_DELETE + 1000);  // From vkToScan.
    EXPECT_EQ(down.ki.dwFlags, static_cast<DWORD>(KEYEVENTF_EXTENDEDKEY));
    inj_.key(VK_DELETE, 0x53, false, true);
    EXPECT_EQ(sink_.calls[1][0].ki.wScan, 0x53);
    EXPECT_EQ(sink_.calls[1][0].ki.dwFlags,
              static_cast<DWORD>(KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP));
    EXPECT_EQ(inj_.heldKeys(), 0u);
}

TEST_F(InjectorTest, TextUsesUnicodeUnitsSurrogatePairsAndEnterForNewline) {
    // "a\n" + U+1F44B (waving hand, a surrogate pair)
    EXPECT_TRUE(inj_.text("a\n\xF0\x9F\x91\x8B"));
    const auto e = sink_.all();
    ASSERT_EQ(e.size(), 8u);  // a, Enter, high surrogate, low surrogate: down + up each.
    EXPECT_EQ(e[0].ki.wScan, L'a');
    EXPECT_EQ(e[0].ki.dwFlags, static_cast<DWORD>(KEYEVENTF_UNICODE));
    EXPECT_EQ(e[1].ki.dwFlags, static_cast<DWORD>(KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
    EXPECT_EQ(e[2].ki.wVk, VK_RETURN);
    EXPECT_EQ(e[3].ki.dwFlags, static_cast<DWORD>(KEYEVENTF_KEYUP));
    EXPECT_EQ(e[4].ki.wScan, 0xD83D);
    EXPECT_EQ(e[6].ki.wScan, 0xDC4B);
    EXPECT_EQ(inj_.heldKeys(), 0u);  // TEXT never leaves keys down.
}

TEST_F(InjectorTest, InvalidUtf8SendsNothingAndLongTextIsBatched) {
    EXPECT_FALSE(inj_.text("ab\xC3"));
    EXPECT_FALSE(inj_.text("\xFF"));
    EXPECT_TRUE(sink_.calls.empty());
    EXPECT_TRUE(inj_.text(std::string(200, 'x')));  // 400 events
    ASSERT_EQ(sink_.calls.size(), 2u);
    EXPECT_EQ(sink_.calls[0].size(), InputInjector::kMaxBatch);
    EXPECT_EQ(sink_.calls[1].size(), 400u - InputInjector::kMaxBatch);
}

TEST_F(InjectorTest, ReleaseAllLetsGoOfEverythingHeld) {
    inj_.key(VK_CONTROL, 0x1D, true, false);
    inj_.key(VK_RMENU, 0x38, true, true);
    inj_.button(1, true, 100, 200);
    inj_.button(3, true, 100, 200);
    sink_.calls.clear();
    inj_.releaseAll();
    ASSERT_EQ(sink_.calls.size(), 1u);
    const auto& e = sink_.calls[0];
    ASSERT_EQ(e.size(), 4u);
    int keyUps = 0;
    int buttonUps = 0;
    for (const INPUT& in : e) {
        if (in.type == INPUT_KEYBOARD) {
            EXPECT_TRUE(in.ki.dwFlags & KEYEVENTF_KEYUP);
            if (in.ki.wVk == VK_RMENU) {
                EXPECT_TRUE(in.ki.dwFlags & KEYEVENTF_EXTENDEDKEY);
                EXPECT_EQ(in.ki.wScan, 0x38);
            }
            ++keyUps;
        } else {
            EXPECT_TRUE(in.mi.dwFlags & (MOUSEEVENTF_LEFTUP | MOUSEEVENTF_MIDDLEUP));
            ++buttonUps;
        }
    }
    EXPECT_EQ(keyUps, 2);
    EXPECT_EQ(buttonUps, 2);
    EXPECT_EQ(inj_.heldKeys(), 0u);
    EXPECT_EQ(inj_.heldButtons(), 0u);
    inj_.releaseAll();
    EXPECT_EQ(sink_.calls.size(), 1u);  // Nothing held: nothing sent.
}

}  // namespace
