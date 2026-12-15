#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
namespace sher::security {
struct Secret {
    std::array<uint8_t,16> bytes{};
    bool initialized{};
    ~Secret();
    void generate();
    std::string export_code() const;
    bool from_code(std::string_view);
};
uint64_t random_id();
std::string base64url(std::span<const uint8_t>);
bool unbase64url(std::string_view,std::string&);
std::string seal(const Secret&,bool offer,std::string_view sdp);
bool unseal(const Secret&,bool offer,std::string_view envelope,std::string& sdp);
}

