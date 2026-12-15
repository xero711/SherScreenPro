#include "diagnostics/gpu.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <cmath>
#include <string_view>
namespace sher {
using namespace std::chrono_literals;
namespace {
struct Query {
    PDH_HQUERY q{};
    PDH_HCOUNTER h{};
    std::wstring prefix=L"pid_"+std::to_wstring(GetCurrentProcessId())+L"_";
    std::vector<std::max_align_t> memory;
    ~Query(){if(q)PdhCloseQuery(q);}
    bool initialize(){
        auto path=L"\\GPU Engine("+prefix+L"*)\\Utilization Percentage";
        return PdhOpenQueryW(nullptr,0,&q)==ERROR_SUCCESS&&PdhAddEnglishCounterW(q,path.c_str(),0,&h)==ERROR_SUCCESS;
    }
    double measure(){
        if(PdhCollectQueryData(q)!=ERROR_SUCCESS)return -1;
        DWORD n{},count{};
        if(PdhGetFormattedCounterArrayW(h,PDH_FMT_DOUBLE,&n,&count,nullptr)!=PDH_MORE_DATA||n==0||n>4*1024*1024)return -1;
        memory.resize((size_t(n)+sizeof(std::max_align_t)-1)/sizeof(std::max_align_t));
        auto items=reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(memory.data());
        if(PdhGetFormattedCounterArrayW(h,PDH_FMT_DOUBLE,&n,&count,items)!=ERROR_SUCCESS||count>n/sizeof(*items))return -1;
        double busiest=-1;
        for(DWORD i=0;i<count;i++) {
            const auto& item=items[i];
            if(!item.szName||!std::wstring_view(item.szName).starts_with(prefix))continue;
            const auto& v=item.FmtValue;
            if((v.CStatus==PDH_CSTATUS_VALID_DATA||v.CStatus==PDH_CSTATUS_NEW_DATA)&&std::isfinite(v.doubleValue))
                busiest=std::max(busiest,std::clamp(v.doubleValue,0.,100.));
        }
        return busiest;
    }
};
}
GpuSampler::GpuSampler(RuntimeMetrics& stats):thread_([this,&stats](std::stop_token token){
    try{
        Query query;
        if(!query.initialize())return;
        while(!token.stop_requested()){
            const double value=query.measure();
            {std::lock_guard g(stats.lock);stats.values.gpu_percent=value;}
            std::unique_lock l(m_);signal_.wait_for(l,token,1s,[]{return false;});
        }
    }catch(...){}
}){}
GpuSampler::~GpuSampler(){thread_.request_stop();signal_.notify_all();}
}

