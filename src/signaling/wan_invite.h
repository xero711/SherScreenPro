#pragma once
#include <string>
#include <string_view>
#include <optional>
#include <algorithm>
namespace sher::net::wan {
struct Invite {std::string host, bearer, key;};
inline bool base64_chars(std::string_view s){
    return std::all_of(s.begin(),s.end(),[](char c){
        return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_';
    });
}
inline std::optional<Invite> invitation(std::wstring_view raw){
    if(raw.size()>144||!raw.starts_with(L"SSP4 "))return {};
    std::string input;input.reserve(raw.size()-5);
    for(auto c:raw.substr(5)){if(c<32||c>126)return {};input.push_back(static_cast<char>(c));}
    const std::string_view whole=input;
    const auto a=whole.find(' ');
    if(a==whole.npos)return {};
    const auto b=whole.find(' ',a+1);
    if(b==whole.npos)return {};
    const auto host=whole.substr(0,a),cap=whole.substr(a+1,b-a-1),key=whole.substr(b+1);
    constexpr std::string_view suffix=".trycloudflare.com";
    if(host.size()<=suffix.size()||!host.ends_with(suffix)||host.size()>63+suffix.size()||
       cap.size()!=32||key.size()!=22||!base64_chars(cap)||!base64_chars(key)||
       std::string_view("AQgw").find(key.back())==std::string_view::npos)return {};
    const auto label=host.substr(0,host.size()-suffix.size());
    if(label.front()=='-'||label.back()=='-'||std::any_of(label.begin(),label.end(),[](char c){
        return !((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-');
    }))return {};
    return Invite{std::string(host),std::string(cap),std::string(key)};
}
}
