#pragma once
#include <stop_token>
#include <string>
#include <string_view>
#include <cstdint>

namespace sher::net::broker {
// Only the release build chooses an origin. No user-controlled URL, discovery,
// config file, registry, environment, DNS-SD, redirect or long-invite parsing.
enum class Status { Unconfigured, Active, Expired };
Status status() noexcept;
bool fixture() noexcept; // true only in the separately linked loopback test
std::string_view origin() noexcept;
constexpr bool legal_origin(std::string_view s) noexcept {
    if(!s.starts_with("https://"))return false;
    s.remove_prefix(8);
    if(s.empty()||s.size()>253||s.find('.')==s.npos)return false;
    for(;;){
        const auto dot=s.find('.');
        const auto part=s.substr(0,dot);
        if(part.empty()||part.size()>63||part.front()=='-'||part.back()=='-')return false;
        for(auto c:part)if(!(c>='a'&&c<='z')&&(dot==s.npos||!((c>='0'&&c<='9')||c=='-')))return false;
        if(dot==s.npos)return part.size()>=2&&part!="localhost"&&part!="local"&&part!="internal"&&part!="invalid";
        s.remove_prefix(dot+1);
    }
}
constexpr bool digits(std::string_view code) noexcept {
    return code.size()==4&&code.find_first_not_of("0123456789")==code.npos;
}
constexpr bool capability(std::string_view s) noexcept {
    // Canonical, unpadded base64url for 32 bytes: two low tail bits must be 0.
    constexpr std::string_view alphabet="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    return s.size()==43&&s.find_first_not_of(alphabet)==s.npos&&alphabet.find(s.back())%4==0;
}
class Room final {
    std::string host_,guest_;
    uint64_t expires_{};
public:
    Room()=default;
    Room(const Room&)=delete;
    Room& operator=(const Room&)=delete;
    ~Room();
    std::string create(std::string_view offer,std::stop_token stop);
    unsigned remaining_ms() const noexcept;
    std::string wait(std::stop_token stop);
    std::string claim(std::string_view pin,std::stop_token stop);
    void submit(std::string_view answer,std::stop_token stop);
    void accepted_locally() noexcept; // LAN winner: only the host closes this invitation.
    bool close() noexcept;
};
}
