#include "dxgi_outputs.h"

#include <string>

#include <gtest/gtest.h>

#include "utf.h"

namespace {

TEST(DxgiOutputs, Output0HasAPositiveSizeWhenAMonitorIsAttached) {
    std::wstring error;
    const auto rect = lanrd::host::outputDesktopRect(0, &error);
    if (!rect) {
        // CI runners have no monitor on adapter 0.
        GTEST_SKIP() << "no output 0: " << lanrd::toUtf8(error);
    }
    EXPECT_GT(rect->width(), 0);
    EXPECT_GT(rect->height(), 0);
}

TEST(DxgiOutputs, MissingOutputReportsAnError) {
    std::wstring error;
    EXPECT_FALSE(lanrd::host::outputDesktopRect(99, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(lanrd::host::outputDesktopRect(-1, &error));
}

}  // namespace
