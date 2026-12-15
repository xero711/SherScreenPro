#pragma once
#include <iosfwd>
namespace sher {
struct ControlledTest final {
    static bool run(std::ostream&,bool benchmark,unsigned seconds=10,bool requireGpu=false,unsigned fps=60,unsigned height=1440,int requestedMode=-1);
};
}

