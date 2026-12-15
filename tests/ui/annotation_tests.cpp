#include "annotation/flow.h"
#include "annotation/drafts.h"
#include "annotation/model.h"
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

using namespace sher;
using namespace sher::ink;
static int checks=0;
static void check(bool ok,int at) {
    ++checks;
    if (!ok) { std::fprintf(stderr,"FAIL ink model line %d\n",at); std::exit(1); }
}
#define REQUIRE(...) check((__VA_ARGS__),__LINE__)

static void ink_flow() {
    using Result=Flow::Admission;
    Flow send,receive;
    Board a,b;
    a.scope(9,5);b.scope(9,5);
    InkEvent e{};e.session=9;e.monitor=5;e.author=2;e.stroke=19;
    e.op=InkOp::Point;
    REQUIRE(coalescible(e,e));
    for(auto op:{InkOp::Begin,InkOp::End,InkOp::Undo,InkOp::Redo,InkOp::ClearMine,
                 InkOp::ClearAll,InkOp::Cancel}) {
        auto other=e;other.op=op;
        REQUIRE(!coalescible(e,other) && !coalescible(other,e));
    }
    auto other=e;++other.author;REQUIRE(!coalescible(e,other));
    other=e;++other.stroke;REQUIRE(!coalescible(e,other));
    other=e;++other.session;REQUIRE(!coalescible(e,other));
    other=e;++other.monitor;REQUIRE(!coalescible(e,other));
    other=e;other.tool=InkTool::Arrow;REQUIRE(!coalescible(e,other));
    uint64_t seq=0,us=1;
    const auto submit=[&](InkOp op,uint64_t who,float x) {
        const auto result=send.before_order(op,who,us);
        if(result==Result::SkipSample) {REQUIRE(op==InkOp::Point);return false;}
        REQUIRE(result==Result::Accept);
        e.op=op;e.author=who;e.x=x;e.order=++seq;
        REQUIRE(receive.canonical(us));
        REQUIRE(a.apply(e,us/1000)==b.apply(e,us/1000));
        REQUIRE(a.point_count()==b.point_count() && a.marks().size()==b.marks().size());
        return true;
    };
    REQUIRE(submit(InkOp::Begin,1,.05f));
    REQUIRE(submit(InkOp::Begin,2,.10f));
    unsigned accepted{};
    for(unsigned i=0;i<8000;++i) {
        us+=125;
        if(submit(InkOp::Point,2,static_cast<float>(i)/10'000.f))++accepted;
    }
    REQUIRE(accepted>230 && accepted<=256);
    REQUIRE(submit(InkOp::Point,1,.6f)); // Independent credit for the other author.
    REQUIRE(submit(InkOp::End,1,.95f));REQUIRE(submit(InkOp::End,2,.99f));
    REQUIRE(a.marks().size()==2 && a.marks()[1].finished && b.marks()[1].finished);
    REQUIRE(a.marks()[1].points.back().x==.99f && b.marks()[1].points.back().x==.99f);
    REQUIRE(submit(InkOp::Undo,2,.1f)); REQUIRE(!b.marks()[1].visible());
    REQUIRE(submit(InkOp::Redo,2,.1f)); REQUIRE(a.marks()[1].visible());
    ++e.stroke;REQUIRE(submit(InkOp::Begin,2,.07f)); REQUIRE(submit(InkOp::Cancel,2,.07f));
    REQUIRE(a.marks().size()==2 && b.marks().size()==2);
    REQUIRE(submit(InkOp::ClearMine,2,0)); REQUIRE(a.marks().size()==1 && a.marks()[0].style.author==1);
    REQUIRE(submit(InkOp::ClearAll,1,0)); REQUIRE(a.empty() && b.empty());
    Flow hard;
    for(int i=0;i<64;++i)REQUIRE(hard.before_order(InkOp::Begin,2,us)==Result::Accept);
    REQUIRE(hard.before_order(InkOp::Cancel,2,us)==Result::Overflow);
    REQUIRE(hard.before_order(InkOp::End,1,us)==Result::Accept);
    REQUIRE(hard.before_order(InkOp::Begin,0,us)==Result::Overflow);
    REQUIRE(hard.before_order(InkOp::Begin,3,us)==Result::Overflow);
    REQUIRE(hard.before_order(InkOp::Cancel,2,us+6250)==Result::Accept);
    for(int i=0;i<1000;++i)REQUIRE(hard.canonical(us));
    REQUIRE(!hard.canonical(us) && !hard.canonical(us-1) && hard.canonical(us+1000));
}
static void viewer_drafts() {
    Drafts d;
    InkEvent e{};e.op=InkOp::Begin;e.stroke=111;e.session=33;e.monitor=4;
    REQUIRE(!d.append(e,0,1));
    REQUIRE(d.append(e,2,1));REQUIRE(!d.replaces(e));
    e.author=2;REQUIRE(d.replaces(e));
    auto old=e;old.author=1;old.op=InkOp::End;REQUIRE(!d.observe(old));
    old=e;old.monitor=5;old.op=InkOp::End;REQUIRE(!d.observe(old));
    old=e;old.session=6;old.op=InkOp::End;REQUIRE(!d.observe(old));
    e.op=InkOp::Point;e.x=.5f;
    REQUIRE(d.append(e,2,2));REQUIRE(!d.observe(e));REQUIRE(d.replaces(e));
    e.op=InkOp::End;e.x=.8f;REQUIRE(d.append(e,2,3));
    REQUIRE(!d.slots()[0].finished && d.slots()[0].points.back().x==.8f);
    REQUIRE(d.observe(e));REQUIRE(!d.replaces(e));
    e.op=InkOp::Begin;e.tool=InkTool::Eraser;REQUIRE(!d.append(e,2,1));
    e.tool=InkTool::Text;REQUIRE(!d.append(e,2,1));
    e.tool=InkTool::Laser;REQUIRE(d.append(e,2,1));REQUIRE(!d.expire(800));REQUIRE(d.expire(801));
    e.tool=InkTool::Pen;
    for(uint64_t i=1;i<=7;++i){e.stroke=i;REQUIRE(d.append(e,2,i));}
    REQUIRE(d.slots().size()==4 && d.replaces(e));
    e.op=InkOp::Point;
    for(unsigned i=1;i<=4000;++i){e.x=static_cast<float>(i)/4000;REQUIRE(d.append(e,2,10));}
    for(const auto& draft:d.slots()) {
        REQUIRE(draft.points.size()<=2048);
        if(draft.style.stroke==e.stroke)REQUIRE(draft.points.back().x==1);
    }
    old=e;old.op=InkOp::ClearMine;old.author=1;REQUIRE(!d.observe(old));
    old.op=InkOp::ClearAll;REQUIRE(d.observe(old));REQUIRE(!d.replaces(e));
    e.op=InkOp::Begin;REQUIRE(d.append(e,2,100));
    REQUIRE(!d.empty() && d.clear() && d.empty() && !d.replaces(e) && !d.clear());
}


int main() {
    ink_flow();viewer_drafts();
    auto letter=fit({0,0,1000,1000},1920,1080);
    REQUIRE(letter.l==0 && letter.r==1000 && letter.t==219);
    REQUIRE(!letter.normalize({50,118}));
    REQUIRE(!letter.normalize({1000,550}));
    REQUIRE(letter.normalize({-5,120},true)->x==0);
    REQUIRE(!letter.normalize({std::numeric_limits<float>::infinity(),.2f},true));
    REQUIRE(!fit({10,20,10,60},0,0).normalize({10,25}));
    for(auto box:{Rect{-1650,-200,-650,450},Rect{20,40,900,1100},Rect{-400,0,900,1500}}) {
        for(auto [w,h]:{std::pair{2560.f,1440.f},std::pair{1080.f,1920.f},std::pair{5120.f,1440.f}}) {
            auto r=fit(box,w,h);
            for(auto p:{Point{0,0},Point{.08f,.68f},Point{.5f,.5f},Point{1,1}}) {
                auto q=r.normalize(r.place(p));
                REQUIRE(q && std::abs(p.x-q->x)<.00001f && std::abs(p.y-q->y)<.00001f);
            }
        }
    }
    Board b; b.scope(11,44);
    InkEvent e{}; e.session=11; e.monitor=44; e.author=2; e.stroke=8;
    uint64_t n=0,now=1;
    auto send=[&](InkOp op,float x=.1f,float y=.1f) {
        e.order=++n; e.op=op; e.x=x; e.y=y; return b.apply(e,now);
    };
    REQUIRE(send(InkOp::Begin));
    REQUIRE(!b.apply(e,now));
    REQUIRE(!send(InkOp::Point,-.1f,.2f));
    REQUIRE(!send(InkOp::Point,std::numeric_limits<float>::quiet_NaN(),.2f));
    REQUIRE(send(InkOp::Point,.5f,.5f));
    REQUIRE(send(InkOp::End,.8f,.8f));
    REQUIRE(b.point_count()==3);
    e.author=3;
    REQUIRE(!send(InkOp::Undo));
    REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::End));
    e.author=2; ++e.stroke; e.tool=InkTool::Eraser;
    REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::End));
    REQUIRE(!b.marks()[0].visible() && b.marks()[1].visible());
    REQUIRE(send(InkOp::Undo)); REQUIRE(b.marks()[0].visible());
    REQUIRE(send(InkOp::Redo)); REQUIRE(!b.marks()[0].visible());
    REQUIRE(send(InkOp::ClearMine)); REQUIRE(b.marks().size()==1);
    REQUIRE(send(InkOp::ClearAll)); REQUIRE(b.empty());
    e.tool=InkTool::Arrow; ++e.stroke;
    REQUIRE(send(InkOp::Begin));
    for(int i=1;i<500;++i) REQUIRE(send(InkOp::Point,static_cast<float>(i)/500,.2f));
    REQUIRE(send(InkOp::End,.9f,.2f)); REQUIRE(b.point_count()==2);
    REQUIRE(send(InkOp::Undo)); ++e.stroke;
    REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::Cancel));
    REQUIRE(!send(InkOp::Redo)); REQUIRE(b.empty());
    e.tool=InkTool::Laser; ++e.stroke;
    REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::End));
    REQUIRE(!b.expire(500)); REQUIRE(b.expire(901)); REQUIRE(b.empty());
    e.tool=InkTool::Text; e.text.assign(513,L'x'); ++e.stroke;
    REQUIRE(!send(InkOp::Begin)); e.text=L"日本語";
    e.ttl_ms=3000;
    REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::End));
    REQUIRE(!b.expire(3000)); REQUIRE(b.expire(3001)); REQUIRE(b.empty());
    e.ttl_ms=0; e.tool=InkTool::Pen; e.text.clear();
    for(int i=0;i<1200;i++) {
        ++e.stroke; REQUIRE(send(InkOp::Begin)); REQUIRE(send(InkOp::End)); 
    }
    REQUIRE(b.marks().size()==Board::max_marks);
    REQUIRE(b.point_count()==Board::max_marks);
    b.scope(11,45); REQUIRE(b.empty()); REQUIRE(!send(InkOp::Begin));
    e.monitor=45; REQUIRE(send(InkOp::Begin));
    b.scope(12,45); REQUIRE(!send(InkOp::Point)); REQUIRE(b.empty());
    e.session=12; REQUIRE(send(InkOp::Begin)); REQUIRE(b.expire(30001));
    REQUIRE(b.empty());
    std::printf("PASS: %d annotation / geometry checks\n",checks);
}
