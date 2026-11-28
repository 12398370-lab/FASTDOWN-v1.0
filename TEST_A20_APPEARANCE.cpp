#include "themes.h"

#include <cassert>
#include <set>
#include <tuple>

int main() {
    const auto& themes = fd::Themes();
    const auto& layouts = fd::Layouts();
    assert(themes.size() >= 6630);
    assert(layouts.size() >= 6600);
    std::set<std::wstring> themeNames, layoutNames;
    for (const auto& theme : themes) assert(themeNames.insert(theme.name).second);
    for (const auto& layout : layouts) assert(layoutNames.insert(layout.name).second);
    std::set<std::tuple<int, int, int, int, int, int, bool, bool>> geometry;
    std::set<std::pair<COLORREF, COLORREF>> colors;
    for (int i = 0; i < 30; ++i) {
        const auto& theme = themes[633 + i];
        const auto& layout = layouts[630 + i];
        assert(theme.name.find(L"A20 ") == 0);
        assert(layout.name.find(L"A20 ") == 0);
        assert(layout.cardOrder >= 0 && layout.cardOrder < 6);
        colors.emplace(theme.bg, theme.accent);
        geometry.emplace(layout.sidebar, layout.rowHeight, layout.toolbarHeight,
                         layout.radius, layout.navPitch, layout.cardOrder, layout.compact, layout.wide);
    }
    assert(geometry.size() == 30 && colors.size() == 30);
}
