#pragma once
#include "network/peer.h"
#include <deque>

namespace sher::net::detail {
// Only one sample may enter libdatachannel while its per-lane backlog
// is observable. Leave the next point in the replaceable application slot.
// An unavailable buffered-amount query returns SIZE_MAX and fails closed.
inline constexpr bool position_writable(size_t queued,size_t size) noexcept {
    return queued==0 && size>0 && size<=256;
}
using Inbox=std::array<std::deque<Message>,lanes>;
inline constexpr std::array inbox_priority{Lane::Session,Lane::Input,Lane::Position,Lane::Health,Lane::Ink,Lane::Audio,Lane::Video};
static_assert(inbox_priority.size()==lanes);

// Caller supplies an empty, preallocated batch and holds the inbox lock.
// Re-prioritize only between batches, never within an ordered SCTP lane.
// The useable budget is limited to the already reserved storage.
inline void take_batch(Inbox& inbox,size_t& queued,std::vector<Message>& out,
                       size_t limit,DrainPolicy policy) noexcept {
    limit=std::min(limit,out.capacity());
    size_t remaining_lanes{};
    if(policy==DrainPolicy::Fair){
        for(const auto& q:inbox)remaining_lanes+=!q.empty();
        if(remaining_lanes>limit)remaining_lanes=0; // too little room: strict priority
    }
    const bool fair=remaining_lanes!=0;
    for(const auto lane:inbox_priority){
        auto& q=inbox[static_cast<size_t>(lane)];
        if(q.empty())continue;
        if(fair)--remaining_lanes;
        const size_t end=limit-remaining_lanes;
        while(!q.empty()&&out.size()<end){
            queued-=q.front().data.size();
            out.emplace_back(std::move(q.front()));
            q.pop_front();
        }
        if(out.size()==limit)break;
    }
}
}
