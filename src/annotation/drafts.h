#pragma once
#include "annotation/model.h"
#include <array>

namespace sher::ink {
// A short, local-only visual prediction. Never sent, never part of Board's
// history, never used by a host overlay, and never cached as a finished path.
class Drafts {
    static constexpr size_t slot_limit=4, sample_limit=2048;
    std::array<Mark,slot_limit> slots_{};
    static bool same_scope(const InkEvent& a,const InkEvent& b) noexcept {
        return a.session==b.session && a.monitor==b.monitor;
    }
    static bool same(const InkEvent& a,const InkEvent& b) noexcept {
        return a.stroke && a.stroke==b.stroke && a.author==b.author && same_scope(a,b);
    }
    static void drop(Mark& m) noexcept {
        m.style.stroke=0; m.points.clear(); m.expires=0;
    }
public:
    bool empty()const noexcept {
        return std::none_of(slots_.begin(),slots_.end(),[](const auto& m){return m.style.stroke!=0;});
    }
    bool clear() noexcept {
        bool dirty=false;
        for(auto& m:slots_)if(m.style.stroke){drop(m);dirty=true;}
        return dirty;
    }
    bool expire(uint64_t now) noexcept {
        bool dirty=false;
        for(auto& m:slots_)if(m.style.stroke && now>=m.expires){drop(m);dirty=true;}
        return dirty;
    }
    bool observe(const InkEvent& e) noexcept {
        bool dirty=false;
        for(auto& m:slots_) {
            const auto& s=m.style;
            if(!s.stroke || !same_scope(s,e))continue;
            if(e.op==InkOp::ClearAll ||
               (s.author==e.author && (e.op==InkOp::ClearMine || e.op==InkOp::Undo || e.op==InkOp::Redo)) ||
               ((e.op==InkOp::End || e.op==InkOp::Cancel) && same(s,e))) {
                drop(m);dirty=true;
            }
        }
        return dirty;
    }
    bool append(const InkEvent& src,uint64_t author,uint64_t now) {
        if(!author || !src.session || !src.monitor || !src.stroke ||
           src.tool==InkTool::Eraser || src.tool==InkTool::Text ||
           !std::isfinite(src.x) || !std::isfinite(src.y) ||
           src.x<0 || src.x>1 || src.y<0 || src.y>1)return false;
        auto e=src;e.author=author;
        auto it=std::find_if(slots_.begin(),slots_.end(),[&](const auto& m){return same(m.style,e);});
        if(e.op==InkOp::Begin) {
            if(it==slots_.end())it=std::min_element(slots_.begin(),slots_.end(),
                [](const Mark& a,const Mark& b){return a.expires<b.expires;});
            drop(*it);
            it->style=e;
        }else if(it==slots_.end() || (e.op!=InkOp::Point && e.op!=InkOp::End))return false;
        auto& pts=it->points;
        const Point p{e.x,e.y};
        const bool shape=e.tool==InkTool::Line || e.tool==InkTool::Arrow ||
                         e.tool==InkTool::Ellipse || e.tool==InkTool::Rectangle;
        if(pts.empty() || pts.back().x!=e.x || pts.back().y!=e.y) {
            if((shape && pts.size()>=2) || pts.size()>=sample_limit)pts.back()=p;
            else pts.push_back(p);
            if(e.tool==InkTool::Laser && pts.size()>12)pts.erase(pts.begin());
        }
        it->expires=now+(e.tool==InkTool::Laser ? 800u : 1250u);
        return true;
    }
    bool replaces(const InkEvent& e)const noexcept {
        return std::any_of(slots_.begin(),slots_.end(),[&](const auto& m){return same(m.style,e);});
    }
    const auto& slots()const noexcept{return slots_;}
};
} // namespace sher::ink

