#include "encoder/codec.h"
#include "decoder/annexb.h"
#include <iostream>
#include <thread>
using namespace sher;
using namespace sher::media;
using namespace std::chrono_literals;
int main(int argc,char** argv){
    try{
        Apartment apartment; Runtime runtime;
        Device d;
        std::wcout<<L"GPU: "<<d.description.Description<<std::endl;
        demand(scale_to({3840,2160},1440)==Dims{2560,1440},"4K scale");
        demand(scale_to({1920,1080},720)==Dims{1280,720},"1080 scale");
        demand(scale_to({1080,1920},1440)==Dims{810,1440},"portrait scale");
        Dims size{argc>1?UINT(atoi(argv[1])):1280u,argc>2?UINT(atoi(argv[2])):720u};
        int count=argc>3?atoi(argv[3]):50;
        demand(argc<5||(argc==5&&std::string_view(argv[4])=="sw"),"use sw to force software or gpu_contract_test for explicit GPUs");
        bool sw=argc>4;
        Texture image=synthetic(d,size);
        Encoder enc(d,size,60,8000000,sw?Encoder::Path::Software:Encoder::Path::PreferHardware);
        std::wcout<<enc.name()<<L" HW="<<enc.hardware()<<L" GPU input="<<enc.gpu_input()<<std::endl;
        if(!enc.hardware_failure().empty())std::cout<<"hardware encoder skipped: "<<enc.hardware_failure()<<std::endl;
        if(sw)demand(!enc.hardware()&&!enc.gpu_input(),"forced software test selected hardware");
        Decoder dec(d,size,60,!sw);
        int sent=0,coded=0,received=0,idr=0;
        bool testedFlush=false;
        auto start=now();
        while(received<count&&elapsed(start)<15000){
            bool work=false;
            if(sent<count+10&&sent-coded<4&&enc.can_submit()){
                pattern(d,image.Get(),UINT(sent));
                if(enc.submit(image.Get())) {++sent;work=true;}
            }
            Packet pkt;
            while(enc.receive(pkt)){
                ++coded;if(pkt.idr)++idr;
                if(coded==1){std::cout<<"encoded="<<pkt.bytes.size()<<" idr="<<pkt.idr<<std::endl;}
                if(coded==1){
                    bool wrong=false;
                    try{(void)h264::inspect(pkt.bytes,{size.w+2,size.h},false);}catch(const std::exception&){wrong=true;}
                    demand(wrong,"mismatched SDP color dimensions");
                }
                if(coded==15&&!testedFlush){
                    testedFlush=true;
                    dec.flush();
                    enc.request_key();
                    work=true;
                    continue;
                }
                if(testedFlush&&idr<2&&!pkt.idr){work=true;continue;}
                demand(dec.submit(pkt.bytes),"decoder not accepting");
                while(auto f=dec.receive()){
                    ++received;
                    const size_t p=(size_t(f->height)*3/4*f->width+f->width/2)*4;
                    if(received==1)std::cout<<"BGR "<<int(f->bgra[p])<<','<<int(f->bgra[p+1])<<','<<int(f->bgra[p+2])<<" DXVA="<<dec.hardware()<<std::endl;
                    demand(f->bgra[p]>100&&f->bgra[p+2]<70&&f->bgra[p+1]>30,"decoded color mismatch");
                }
                work=true;
            }
            if(!work){
                if(HANDLE ev=enc.event())WaitForSingleObject(ev,2);
                else std::this_thread::sleep_for(1ms);
            }
        }
        auto ms=elapsed(start);
        std::cout<<"input="<<sent<<" encoded="<<coded<<" decoded="<<received<<" keyframes="<<idr<<" ms="<<ms<<" fps="<<1000*received/ms<<std::endl;
        demand(received>=count&&idr>=2,"round-trip deadline");return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
}
