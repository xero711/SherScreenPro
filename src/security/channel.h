#pragma once
#include "core/common.h"
#include <memory>
#include <stop_token>
namespace sher::security {
// One fresh TCP socket, one full TLS 1.3 connection, one pairing attempt.
// Certificate identity is ephemeral: nothing authorizes a peer until users
// compare this channel's binding in person or via an independent trusted call.
class PairingChannel final {
    struct Impl;
    std::unique_ptr<Impl> p_;
public:
    PairingChannel(uintptr_t fd,bool server,std::stop_token,Clock::time_point until);
    ~PairingChannel();
    PairingChannel(const PairingChannel&)=delete;
    PairingChannel& operator=(const PairingChannel&)=delete;
    std::wstring comparison()const;
    bool readable(unsigned milliseconds)const;
    void send(std::string_view data,Clock::time_point until);
    std::string read(size_t limit,Clock::time_point until);
};
}
