#pragma once
#include "core/common.h"
#include "app/api.h"
#include <psapi.h>
#include <array>
#include <bit>
#include <mutex>
namespace sher {
struct RuntimeMetrics {
    std::mutex lock;
    Stats values;
    std::array<uint64_t,4> count{};
    uint64_t bytes{},last{},cpu_last{},render_time{},render_samples{};
    uint64_t sent_frames{},lost_frames{},received_frames{},displayed_frames{};
    // Populated only by the deterministic synthetic diagnostic, never by live peers.
    std::vector<uint32_t> encode_us,video_us;
    uint64_t software_frames{},hardware_frames{},direct_frames{},peak_pending{},unmatched_pts{};
    std::string encoder_diagnostic;
    static void record(std::vector<uint32_t>& samples,uint64_t us){
        if(us<10000000&&samples.size()<110000)samples.push_back(uint32_t(us));
    }
    static uint64_t cpu(){
        FILETIME c{},e{},k{},u{};if(!GetProcessTimes(GetCurrentProcess(),&c,&e,&k,&u))return 0;
        return std::bit_cast<uint64_t>(k)+std::bit_cast<uint64_t>(u);
    }
    void sample(){
        const auto t=micros();if(last&&t-last<1000000)return;
        auto current=cpu();
        if(last&&t>last){
            const double seconds=double(t-last)/1e6;
            values.capture_fps=double(count[0])/seconds;values.encode_fps=double(count[1])/seconds;
            values.receive_fps=double(count[2])/seconds;values.render_fps=double(count[3])/seconds;
            values.mbps=double(bytes)*8e-6/seconds;
            values.cpu_percent=(current>=cpu_last&&cpu_last)?double(current-cpu_last)*1e-5/seconds/GetActiveProcessorCount(ALL_PROCESSOR_GROUPS):-1.;
            if(render_samples)values.render_ms=double(render_time)/1000./double(render_samples);
        }
        PROCESS_MEMORY_COUNTERS p{};p.cb=sizeof(p);
        if(GetProcessMemoryInfo(GetCurrentProcess(),&p,sizeof(p)))values.ram_mb=double(p.WorkingSetSize)/1048576.;
        last=t;cpu_last=current;count={};bytes=render_time=render_samples=0;
    }
    static void ema(double& value,double next){value=value<0?next:.85*value+.15*next;}
    void rendered(double ms){std::lock_guard l(lock); ++count[3];++displayed_frames;render_time+=uint64_t(std::clamp(ms,0.,10000.)*1000);++render_samples;}
};
}

