#include "annotation/model.h"
#include <limits>

namespace sher::ink {
namespace {
constexpr bool shape(InkTool t) noexcept {
    return t == InkTool::Line || t == InkTool::Arrow || t == InkTool::Ellipse ||
           t == InkTool::Rectangle;
}
float distance_sq(Point p, Point a, Point b) noexcept {
    const float x=b.x-a.x, y=b.y-a.y, len=x*x+y*y;
    const float u=len>0 ? std::clamp(((p.x-a.x)*x+(p.y-a.y)*y)/len, 0.f, 1.f) : 0.f;
    const float dx=p.x-a.x-u*x, dy=p.y-a.y-u*y;
    return dx*dx+dy*dy;
}
// Use the same normalized plane at both endpoints, not the viewer's window aspect.
bool hits(const Mark& m, Point p, float radius) noexcept {
    if (m.points.empty()) return false;
    const Point a=m.points.front(), b=m.points.back();
    const auto t=m.style.tool;
    const float rr=radius*radius;
    if (distance_sq(p,a,a) <= rr) return true;
    if (t == InkTool::Text) {
        const float h=m.style.text_size/1080.f;
        return p.x >= a.x-radius && p.x <= a.x+h*static_cast<float>(m.style.text.size())*.65f+radius
            && p.y >= a.y-radius && p.y <= a.y+h+radius;
    }
    if (t == InkTool::Rectangle)
        return distance_sq(p,a,{a.x,b.y})<=rr || distance_sq(p,{a.x,b.y},b)<=rr ||
               distance_sq(p,a,{b.x,a.y})<=rr || distance_sq(p,{b.x,a.y},b)<=rr;
    if (t == InkTool::Ellipse) {
        const float rx=std::abs(b.x-a.x)*.5f, ry=std::abs(b.y-a.y)*.5f;
        if (rx<.00001f || ry<.00001f) return distance_sq(p,a,b)<=rr;
        const float x=(p.x-(a.x+b.x)*.5f)/rx, y=(p.y-(a.y+b.y)*.5f)/ry;
        return std::abs(std::sqrt(x*x+y*y)-1.f)*std::min(rx,ry)<=radius;
    }
    for (size_t i=1; i<m.points.size(); ++i)
        if (distance_sq(p,m.points[i-1],m.points[i])<=rr) return true;
    return false;
}
}  // namespace

void Board::clear() noexcept {
    marks_.clear(); points_=0; deadline_=0;
}
void Board::scope(uint64_t session, uint64_t monitor) noexcept {
    if (session_==session && monitor_==monitor) return;
    clear(); session_=session; monitor_=monitor; last_order_=0; serial_=0; undo_=0;
}
bool Board::empty() const noexcept {
    return std::none_of(marks_.begin(),marks_.end(),[](const Mark& m) {return m.visible();});
}
void Board::adjust_erasure(const Mark& eraser, bool restore) {
    for (const auto id:eraser.erased) {
        const auto it=std::lower_bound(marks_.begin(),marks_.end(),id,
            [](const Mark& m,uint64_t key){return m.id<key;});
        if (it==marks_.end() || it->id!=id) continue;
        if (restore) { if(it->hidden) --it->hidden; }
        else ++it->hidden;
    }
}
void Board::erase_at(Mark& eraser, Point p) {
    for (auto& m:marks_) {
        // Participants can only erase their own marks. Host ClearAll is separate.
        if (!m.finished || !m.visible() || m.style.author!=eraser.style.author) continue;
        const float radius=(std::max(16.f,eraser.style.width)+m.style.width)/2160.f;
        if (hits(m,p,radius)) { ++m.hidden; eraser.erased.push_back(m.id); }
    }
}
void Board::compact() {
    size_t n=0; deadline_=0;
    std::erase_if(marks_,[](const Mark& m){return m.discarded;});
    for (const auto& m:marks_) {
        n+=m.points.size();
        if (m.expires && (!deadline_ || m.expires<deadline_)) deadline_=m.expires;
    }
    points_=n;
}
void Board::trim() {
    if (marks_.size()<=max_marks && points_<=max_points) return;
    // Evict sealed records before touching any in-progress stroke.
    for (auto& m:marks_) {
        if (!m.finished) continue;
        m.discarded=true;
        points_-=m.points.size();
        if (points_<=max_points && marks_.size()<=max_marks+1) break;
    }
    compact();
    // Defensive cap even if a malformed sender never ends a stroke.
    if (marks_.size()>max_marks || points_>max_points) {
        if (!marks_.empty()) marks_.front().discarded=true;
        compact();
    }
}
bool Board::expire(uint64_t now) {
    if (!deadline_ || now<deadline_) return false;
    bool changed=false;
    for (auto& m:marks_) {
        if (m.expires && m.expires<=now) {
            if (!m.undo_serial && !m.erased.empty()) adjust_erasure(m,true);
            m.discarded=true; changed=true;
        }
    }
    compact(); return changed;
}
bool Board::apply(const InkEvent& e, uint64_t now) {
    if (!session_ || !monitor_ || e.session!=session_ || e.monitor!=monitor_ ||
        !e.author || !e.order || e.order<=last_order_) return false;
    if (!std::isfinite(e.x) || !std::isfinite(e.y) || e.x<0 || e.y<0 || e.x>1 || e.y>1)
        return false;
    if (e.op==InkOp::Begin && (!std::isfinite(e.width) || !std::isfinite(e.opacity) ||
        !std::isfinite(e.text_size) || e.width<=0 || e.width>128 || e.opacity<0 ||
        e.opacity>1 || e.text_size<1 || e.text_size>256 || e.text.size()>512)) return false;
    last_order_=e.order;
    if (e.op==InkOp::ClearAll) { clear(); return true; }
    if (e.op==InkOp::ClearMine) {
        for(auto& m:marks_) if(m.style.author==e.author) m.discarded=true;
        compact(); return true;
    }
    if (e.op==InkOp::Undo || e.op==InkOp::Redo) {
        Mark* target=nullptr;
        for(auto& m:marks_) {
            if (m.style.author!=e.author || !m.finished || m.style.tool==InkTool::Laser) continue;
            if (e.op==InkOp::Undo) {
                if (!m.undo_serial) target=&m;
            } else if (m.undo_serial && (!target || m.undo_serial>target->undo_serial)) target=&m;
        }
        if (!target) return false;
        const bool undo=e.op==InkOp::Undo;
        adjust_erasure(*target,undo);
        target->undo_serial=undo ? ++undo_ : 0;
        return true;
    }
    if (!e.stroke) return false;
    const Point p{e.x,e.y};
    if(e.op==InkOp::Begin) {
        for (auto& m:marks_) {
            if (m.style.author!=e.author) continue;
            if (m.style.stroke==e.stroke) return false;
        }
        bool dirty=false;
        for (auto& m:marks_) {
            if (m.style.author!=e.author) continue;
            if (!m.finished || m.undo_serial) {
                if (!m.undo_serial) adjust_erasure(m,true);
                m.discarded=true; dirty=true;
            }
        }
        if (dirty) compact();
        Mark& m=marks_.emplace_back();
        m.style=e; m.id=++serial_; m.created=now;
        m.points.push_back(p); ++points_;
        if(e.tool==InkTool::Eraser) erase_at(m,p);
        if(e.tool==InkTool::Laser) m.expires=now+900;
        else m.expires=now+30000;
        if(!deadline_ || m.expires<deadline_) deadline_=m.expires;
        trim(); return true;
    }
    if(e.op!=InkOp::Point && e.op!=InkOp::End && e.op!=InkOp::Cancel) return false;
    for(auto it=marks_.rbegin();it!=marks_.rend();++it) {
        auto& m=*it;
        if(m.style.author!=e.author || m.style.stroke!=e.stroke || m.finished) continue;
        if(e.op==InkOp::Cancel) {
            adjust_erasure(m,true); m.discarded=true; compact(); return true;
        }
        const auto tool=m.style.tool;
        if(tool==InkTool::Eraser) erase_at(m,p);
        else if(tool!=InkTool::Text && (p.x!=m.points.back().x || p.y!=m.points.back().y)) {
            if((shape(tool) && m.points.size()>=2) || m.points.size()>=max_path)
                m.points.back()=p;
            else { m.points.push_back(p); ++points_; }
            if(tool==InkTool::Laser && m.points.size()>12) {
                m.points.erase(m.points.begin()); --points_;
            }
        }
        m.finished=e.op==InkOp::End;
        const uint64_t ttl=tool==InkTool::Laser ? 900 : !m.finished ? 30000 :
            tool==InkTool::Eraser ? 0 : m.style.ttl_ms;
        m.expires=ttl?now+ttl:0;
        if(m.expires && (!deadline_ || m.expires<deadline_)) deadline_=m.expires;
        if(m.finished && tool==InkTool::Eraser && m.erased.empty()) {
            m.discarded=true; compact();
        }
        trim(); return true;
    }
    return false;
}
}  // namespace sher::ink
