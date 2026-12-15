#include "security/jwe.h"
#include "core/common.h"
#include <wincrypt.h>
#include <bcrypt.h>
#include <vector>
namespace sher::security {
namespace {
constexpr char offer_type[]=R"({"alg":"dir","enc":"A128GCM","typ":"sher-offer"})";
constexpr char answer_type[]=R"({"alg":"dir","enc":"A128GCM","typ":"sher-answer"})";
constexpr size_t max_blob=65536;
inline void status(NTSTATUS s){demand(BCRYPT_SUCCESS(s),"CNG cryptography failed");}
void random_bytes(std::span<uint8_t> out){status(BCryptGenRandom(nullptr,out.data(),ULONG(out.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG));}
std::span<const uint8_t> bytes(std::string_view s){return {reinterpret_cast<const uint8_t*>(s.data()),s.size()};}
std::string b64(std::string_view s){return base64url(bytes(s));}
std::string header(bool offer){return b64(offer?offer_type:answer_type);}
struct Algorithm {
    BCRYPT_ALG_HANDLE alg{};
    ~Algorithm(){if(alg)BCryptCloseAlgorithmProvider(alg,0);}
};
struct Key {
    BCRYPT_KEY_HANDLE key{};
    ~Key(){if(key)BCryptDestroyKey(key);}
};
bool gcm(const Secret& secret,bool encrypt,std::string_view aad,std::string_view input,
    std::span<uint8_t> iv,std::span<uint8_t> tag,std::string& result){
    demand(input.size()<=max_blob&&iv.size()==12&&tag.size()==16,"JWE size");
    Algorithm aes;Key key;
    status(BCryptOpenAlgorithmProvider(&aes.alg,BCRYPT_AES_ALGORITHM,nullptr,0));
    status(BCryptSetProperty(aes.alg,BCRYPT_CHAINING_MODE,reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),sizeof(BCRYPT_CHAIN_MODE_GCM),0));
    status(BCryptGenerateSymmetricKey(aes.alg,&key.key,nullptr,0,const_cast<PUCHAR>(secret.bytes.data()),ULONG(secret.bytes.size()),0));
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce=iv.data();info.cbNonce=ULONG(iv.size());
    info.pbAuthData=const_cast<PUCHAR>(bytes(aad).data());info.cbAuthData=ULONG(aad.size());
    info.pbTag=tag.data();info.cbTag=ULONG(tag.size());
    ULONG n{};
    std::string out(input.size(),'\0');
    const auto transform=encrypt?BCryptEncrypt:BCryptDecrypt;
    NTSTATUS rc=transform(key.key,const_cast<PUCHAR>(bytes(input).data()),ULONG(input.size()),
        &info,nullptr,0,reinterpret_cast<PUCHAR>(out.data()),ULONG(out.size()),&n,0);
    if(!BCRYPT_SUCCESS(rc)||n!=input.size()){
        SecureZeroMemory(out.data(),out.size());
        return false;
    }
    result.swap(out);
    return true;
}
}
Secret::~Secret(){SecureZeroMemory(bytes.data(),bytes.size());}
void Secret::generate(){initialized=false;random_bytes(bytes);initialized=true;}
std::string Secret::export_code()const{demand(initialized,"missing invitation key");return base64url(bytes);}
bool Secret::from_code(std::string_view s){
    initialized=false;SecureZeroMemory(bytes.data(),bytes.size());
    std::string raw;
    if(s.size()!=22||!unbase64url(s,raw)||raw.size()!=bytes.size())return false;
    memcpy(bytes.data(),raw.data(),raw.size()); SecureZeroMemory(raw.data(),raw.size());initialized=true;return true;
}
uint64_t random_id(){uint64_t n{};do{random_bytes({reinterpret_cast<uint8_t*>(&n),sizeof(n)});}while(!n);return n;}
std::string base64url(std::span<const uint8_t> data) {
    demand(!data.empty()&&data.size()<=max_blob,"base64 size");
    DWORD len{};constexpr auto flags=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
    demand(CryptBinaryToStringA(data.data(),DWORD(data.size()),flags,nullptr,&len)!=FALSE,"base64 length");
    std::string s(len,'\0');
    demand(CryptBinaryToStringA(data.data(),DWORD(data.size()),flags,s.data(),&len)!=FALSE,"base64 conversion");
    while(!s.empty()&&(s.back()=='\0'||s.back()=='='))s.pop_back();
    for(char& c:s){if(c=='+')c='-';else if(c=='/')c='_';}return s;
}
bool unbase64url(std::string_view input,std::string& result) {
    if(input.empty()||input.size()>max_blob||input.size()%4==1)return false;
    std::string s(input);
    for(char& c:s){
        if(c=='-')c='+';
        else if(c=='_')c='/';
        else if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')))return false;
    }
    while(s.size()%4)s+='=';
    DWORD n=DWORD(s.size());std::string out(n,'\0');
    if(!CryptStringToBinaryA(s.data(),DWORD(s.size()),CRYPT_STRING_BASE64|CRYPT_STRING_STRICT,reinterpret_cast<BYTE*>(out.data()),&n,nullptr,nullptr)||!n)return false;
    out.resize(n);if(b64(out)!=input)return false;
    result.swap(out);return true;
}
std::string seal(const Secret& key,bool offer,std::string_view sdp){
    demand(key.initialized&&!sdp.empty()&&sdp.size()<=35000,"SDP size");
    std::array<uint8_t,12> iv{};std::array<uint8_t,16> tag{};random_bytes(iv);
    auto h=header(offer);std::string cipher;
    demand(gcm(key,true,h,sdp,iv,tag,cipher),"JWE encryption failed");
    auto payload="sher1:"+b64(h+".."+base64url(iv)+"."+b64(cipher)+"."+base64url(tag));
    demand(payload.size()<=max_blob,"JWE length");
    return payload;
}
bool unseal(const Secret& key,bool offer,std::string_view envelope,std::string& sdp){
    sdp.clear();
    if(!key.initialized||!envelope.starts_with("sher1:")||envelope.size()>max_blob)return false;
    std::string compact,iv,tag,cipher;
    if(!unbase64url(envelope.substr(6),compact))return false;
    auto h=header(offer);std::string_view s(compact);
    if(!s.starts_with(h+".."))return false;
    s.remove_prefix(h.size()+2);
    auto dot=s.find('.');if(dot==s.npos||!unbase64url(s.substr(0,dot),iv)||iv.size()!=12)return false;
    s.remove_prefix(dot+1);
    dot=s.find('.');if(dot==s.npos||!unbase64url(s.substr(0,dot),cipher)||cipher.size()>35000)return false;
    if(!unbase64url(s.substr(dot+1),tag)||tag.size()!=16)return false;
    return gcm(key,false,h,cipher,{reinterpret_cast<uint8_t*>(iv.data()),iv.size()},
               {reinterpret_cast<uint8_t*>(tag.data()),tag.size()},sdp);
}
}

