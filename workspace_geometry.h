#pragma once
#include <algorithm>
#include <array>
#include <numeric>

namespace fd {
// All inputs and coordinates are in device-independent pixels. The window
// converts edges to physical pixels once at placement and paint time.
struct WorkspaceGeometry {
    int rail, railX, left, width, searchWidth, settingsTop, navStart, navPitch;
    int toolbarY, buttonHeight, composerTop, metricsTop, listTop, listBottom;
    bool wrap;
};
inline constexpr std::array<int, 6> ActionWidths{{105, 74, 68, 64, 66, 72}};
inline WorkspaceGeometry MeasureWorkspace(int width, int height, int sidebar, int pitch,
        int gap, int toolbarHeight, bool railRight, bool metricsBottom, bool compact,
        bool metrics, bool composer) {
    WorkspaceGeometry d{};
    d.rail = width < 1050 ? std::min(sidebar, 176) : sidebar;
    d.railX = railRight ? width - d.rail : 0;
    d.left = (railRight ? 0 : d.rail) + 18;
    d.width = std::max(1, width - d.rail - 36);
    d.searchWidth = std::min(276, d.width / 3);
    d.settingsTop = height - 180;
    d.navStart = 104;
    d.navPitch = std::clamp((d.settingsTop - d.navStart - 20) / 9, 22, pitch);
    d.toolbarY = 78;
    d.buttonHeight = std::clamp(toolbarHeight - 15, 32, height < 650 ? 36 : 46);
    const int allWidths = std::accumulate(ActionWidths.begin(), ActionWidths.end(), 0);
    d.wrap = allWidths + gap * 5 > d.width;
    d.composerTop = d.toolbarY + d.buttonHeight + (d.wrap ? d.buttonHeight + gap : 0) + 12;
    const int contentTop = d.composerTop + (composer ? 148 : 0);
    const int cardHeight = compact ? 70 : 87;
    const int bottom = height - 55;
    d.metricsTop = metricsBottom ? bottom - cardHeight : contentTop;
    d.listTop = contentTop + (metrics && !metricsBottom ? cardHeight + 8 : 0) + 30;
    d.listBottom = metrics && metricsBottom ? d.metricsTop - 10 : bottom;
    return d;
}
}
