#pragma once
#include "diagnostics/metrics.h"
#include <thread>
#include <condition_variable>
namespace sher {
// Windows WDDM GPU Engine counters are per PID *and* engine. Do not sum those
// engine percentages or claim the result describes utilization of the whole GPU.
class GpuSampler {
    std::mutex m_;
    std::condition_variable_any signal_;
    std::jthread thread_;
public:
    explicit GpuSampler(RuntimeMetrics&);
    ~GpuSampler();
};
}

