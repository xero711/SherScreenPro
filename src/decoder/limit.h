#pragma once
#include "core/common.h"
#include <mferror.h>

namespace sher::media {
// Distinguish a local codec negotiation/capacity limit from malformed input,
// capture denial, device removal, resource exhaustion or an arbitrary error.
// Only a typed failure of all decode attempts may request a lower profile.
struct DecoderLimit final:std::runtime_error {
    using std::runtime_error::runtime_error;
};
inline void check_decoder_format(HRESULT hr,const char* stage){
    if(hr==MF_E_INVALIDMEDIATYPE || hr==MF_E_UNSUPPORTED_FORMAT || hr==MF_E_UNSUPPORTED_D3D_TYPE)
        throw DecoderLimit(stage);
    check(hr,stage);
}
}
