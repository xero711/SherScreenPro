#pragma once
#include <windows.h>
#include <avrt.h>
#pragma comment(lib, "avrt.lib")
namespace sher {
// Scope guard for a latency-critical thread (session loop, capture/encode,
// decode): registered with MMCSS ("Games") while it runs, so other busy
// programs delay it less. MMCSS still leaves the rest of the system its share
// (SystemResponsiveness). Falls back to an above-normal priority.
class LatencyThread {
    HANDLE task_{};
    int old_{THREAD_PRIORITY_NORMAL};
    bool raised_{};
public:
    LatencyThread() noexcept {
        DWORD index = 0;
        task_ = AvSetMmThreadCharacteristicsW(L"Games", &index);
        if (task_) return;
        old_ = GetThreadPriority(GetCurrentThread());
        raised_ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL) != FALSE;
    }
    ~LatencyThread() {
        if (task_) AvRevertMmThreadCharacteristics(task_);
        else if (raised_) SetThreadPriority(GetCurrentThread(), old_);
    }
    LatencyThread(const LatencyThread&) = delete;
    LatencyThread& operator=(const LatencyThread&) = delete;
};
}
