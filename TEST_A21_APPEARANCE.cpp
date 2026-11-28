#include "themes.h"
#include "workspace_geometry.h"
#include <cassert>
#include <iostream>
#include <set>
#include <tuple>

int main() {
    const auto& themes=fd::Themes();
    const auto& layouts=fd::Layouts();
    assert(themes.size()==6930 && layouts.size()==6900);
    std::set<std::pair<COLORREF,COLORREF>> colors;
    std::set<std::tuple<bool,bool,int,int,int,int>> shapes;
    for(int i=0;i<30;++i) {
        const auto& t=themes[6630+i];
        const auto& d=layouts[6600+i];
        assert(t.name.find(L"A21 ")==0 && d.name.find(L"A21 ")==0);
        colors.emplace(t.bg,t.accent);
        shapes.emplace(d.railRight,d.metricsBottom,d.sidebar,d.rowHeight,d.nameShare,d.cardOrder);
    }
    assert(colors.size()==30 && shapes.size()==30);
    for(std::size_t i=6600;i<layouts.size();++i) {
        const auto& d=layouts[i];
        for(auto width:{820,1024,1420}) for(bool show:{false,true}) for(bool composer:{false,true}) {
            auto g=fd::MeasureWorkspace(width,610,d.sidebar,d.navPitch,d.gap,d.toolbarHeight,
                d.railRight,d.metricsBottom,d.compact,show,composer);
            assert(g.listBottom-g.listTop>=100);
            assert(g.railX>=0 && g.left+g.width<=width);
            assert(g.navStart+9*g.navPitch<=g.settingsTop);
            assert(g.width>=g.searchWidth+260);
        }
    }
    std::cout<<"PASS 30 unique palettes, 30 unique layout families and 3600 geometry cases\n";
}
