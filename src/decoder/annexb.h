#pragma once
#include "capture/device.h"
#include <array>
namespace sher::media {
namespace h264 {
class Bits {
    // SPS dimensions occur before VUI; no unbounded allocation or full entropy parse.
    std::array<uint8_t,1024> data_{};
    size_t size_{},pos_{};
public:
    explicit Bits(std::span<const uint8_t> encoded){
        unsigned zeros{};
        for(const uint8_t b:encoded){
            if(size_==data_.size())break;
            if(zeros>=2&&b==3){zeros=0;continue;}
            data_[size_++]=b;zeros=b==0?zeros+1:0;
        }
    }
    unsigned read(unsigned count=1){
        demand(count<=24&&pos_+count<=size_*8,"short parameter set");
        unsigned value{};
        while(count--){value=(value<<1)|((data_[pos_/8]>>(7-pos_%8))&1u);++pos_;}
        return value;
    }
    unsigned ue(){
        unsigned n{};
        while(read()==0)demand(++n<=23,"parameter integer");
        return ((1u<<n)-1u)+read(n);
    }
};
inline void dimensions(std::span<const uint8_t> bytes,Dims expected) {
    Bits b(bytes);
    auto profile=b.read(8);b.read(8);b.read(8);
    demand((profile==66||profile==77||profile==100)&&b.ue()<=31,"unsupported H.264 profile");
    if(profile==100){
        demand(b.ue()==1&&b.ue()==0&&b.ue()==0,"non-8-bit 4:2:0");
        b.read();demand(!b.read(),"custom scaling matrix");
    }
    demand(b.ue()<=12,"frame number limit");
    auto order=b.ue();demand(order<=2,"picture order");
    if(order==0)demand(b.ue()<=12,"picture order bits");
    else if(order==1){
        b.read();b.ue();b.ue();unsigned cycle=b.ue();demand(cycle<=255,"POC cycle");
        for(unsigned i=0;i<cycle;i++)b.ue();
    }
    demand(b.ue()<=16,"reference picture limit");b.read();
    auto width=b.ue(),height=b.ue();
    demand(width<160&&height<90&&b.read()==1,"unsupported frame dimensions");
    width=(width+1)*16;height=(height+1)*16;
    b.read();unsigned cropX{},cropY{};
    if(b.read()){
        auto left=b.ue();auto right=b.ue();auto top=b.ue();auto bottom=b.ue();
        demand(!left&&!top,"unexpected display offsets");
        cropX=right*2;cropY=bottom*2;
    }
    demand(cropX<width&&cropY<height&&width-cropX==expected.w&&height-cropY==expected.h,"SPS differs from grant");
}
inline bool inspect(std::span<const uint8_t> data,Dims expected,bool established){
    demand(data.size()>=5&&data.size()<=4*1024*1024,"coded sample bounds");
    size_t head=0;unsigned nals{};bool sawSps=false,sawSlice=false;
    for(size_t i=2;i<=data.size();++i){
        if(i<data.size()&&!(data[i]==1&&data[i-1]==0&&data[i-2]==0))continue;
        size_t end=i==data.size()?i:i-2;
        if(!head){
            demand(i<data.size()&&(i==2||(i==3&&data[0]==0)),"missing Annex B start code");
        }else{
            demand(head<end&&++nals<=4096,"invalid NAL count");
            const auto h=data[head];auto type=h&31;
            demand(!(h&0x80)&&((type>=1&&type<=12)),"unsupported NAL");
            if(type==7){dimensions(data.subspan(head+1,end-head-1),expected);sawSps=true;}
            if(type==1||type==5){demand(established||sawSps,"parameter set required");sawSlice=true;}
        }
        head=i+1;
    }
    demand(sawSlice,"missing H.264 picture");
    return established||sawSps;
}
}
}

