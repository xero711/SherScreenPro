#include "app/update.h"
#include "app/update_key.h"
#include <bcrypt.h>
#include <winhttp.h>
#include <shlobj.h>
#include <shellapi.h>
#include <charconv>
#include <chrono>
#include <cstring>
#include <span>
#include <vector>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace sher::update {
namespace {
constexpr std::uint64_t min_package=1024, max_package=64*1024*1024;
constexpr std::wstring_view github=L"https://github.com/xero711/SherScreenPro/releases/";
constexpr std::wstring_view manifest_url=L"https://github.com/xero711/SherScreenPro/releases/latest/download/SherScreenPro-update-v1.txt";

struct Algo { BCRYPT_ALG_HANDLE h{}; ~Algo(){if(h)BCryptCloseAlgorithmProvider(h,0);} };
struct Key { BCRYPT_KEY_HANDLE h{}; ~Key(){if(h)BCryptDestroyKey(h);} };
struct Hash {
    Algo alg;
    BCRYPT_HASH_HANDLE h{};
    ~Hash(){if(h)BCryptDestroyHash(h);}
    bool init(){return BCryptOpenAlgorithmProvider(&alg.h,BCRYPT_SHA256_ALGORITHM,nullptr,0)==0 &&
                       BCryptCreateHash(alg.h,&h,nullptr,0,nullptr,0,0)==0;}
    bool add(const void* p,DWORD n){return BCryptHashData(h,const_cast<PUCHAR>(static_cast<const unsigned char*>(p)),n,0)==0;}
    bool finish(Digest& d){return BCryptFinishHash(h,d.data(),static_cast<ULONG>(d.size()),0)==0;}
};
struct Http {
    HINTERNET h{};
    ~Http(){if(h)WinHttpCloseHandle(h);}
};
struct File {
    HANDLE h{INVALID_HANDLE_VALUE};
    ~File(){close();}
    void close(){if(h!=INVALID_HANDLE_VALUE){CloseHandle(h);h=INVALID_HANDLE_VALUE;}}
    explicit operator bool() const{return h!=INVALID_HANDLE_VALUE;}
};
struct Scratch {
    std::filesystem::path dir, file;
    bool keep{};
    ~Scratch(){
        if(!keep){
            if(!file.empty())DeleteFileW(file.c_str());
            if(!dir.empty())RemoveDirectoryW(dir.c_str());
        }
    }
};
template<class UInt> bool number(std::string_view s, UInt& out){
    if(s.empty() || (s.size()>1 && s[0]=='0'))return false;
    const auto [end,err]=std::from_chars(s.data(),s.data()+s.size(),out);
    return err==std::errc{} && end==s.data()+s.size();
}
bool hex(std::string_view s,std::span<unsigned char> bytes){
    if(s.size()!=bytes.size()*2)return false;
    auto digit=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;return -1;};
    for(size_t i=0;i<bytes.size();++i){
        const auto a=digit(s[2*i]), b=digit(s[2*i+1]);
        if(a<0 || b<0)return false;
        bytes[i]=static_cast<unsigned char>(a*16+b);
    }
    return true;
}
bool signature(std::string_view msg,std::string_view sig,std::string_view pub){
    std::array<unsigned char,72> blob{};
    std::array<unsigned char,64> raw{};
    if(!hex(pub,blob) || !hex(sig,raw))return false;
    Hash hash;
    Digest d{};
    Algo alg;
    Key key;
    return hash.init() && hash.add(msg.data(),static_cast<DWORD>(msg.size())) && hash.finish(d) &&
        BCryptOpenAlgorithmProvider(&alg.h,BCRYPT_ECDSA_P256_ALGORITHM,nullptr,0)==0 &&
        BCryptImportKeyPair(alg.h,nullptr,BCRYPT_ECCPUBLIC_BLOB,&key.h,blob.data(),static_cast<ULONG>(blob.size()),0)==0 &&
        BCryptVerifySignature(key.h,nullptr,d.data(),static_cast<ULONG>(d.size()),raw.data(),static_cast<ULONG>(raw.size()),0)==0;
}
bool asset(std::string_view line,std::string_view prefix,Asset& a){
    if(!line.starts_with(prefix))return false;
    line.remove_prefix(prefix.size());
    const auto space=line.find(' ');
    return space!=line.npos && number(line.substr(0,space),a.size) && a.size>=min_package &&
           a.size<=max_package && hex(line.substr(space+1),a.sha);
}
struct Url { std::wstring host,path; };
std::optional<Url> url(std::wstring_view s){
    if(!s.starts_with(L"https://") || s.size()>8192)return {};
    for(wchar_t c:s)if(c<33 || c>126 || c==L'\\' || c==L'#')return {};
    s.remove_prefix(8);
    const auto slash=s.find(L'/');
    if(slash==s.npos)return {};
    const auto host=s.substr(0,slash),path=s.substr(slash);
    if(host!=L"github.com" && host!=L"release-assets.githubusercontent.com" && host!=L"objects.githubusercontent.com")return {};
    if(host==L"github.com" && (!path.starts_with(L"/xero711/SherScreenPro/releases/") ||
        path.find_first_of(L"%?")!=path.npos || path.find(L"/../")!=path.npos || path.find(L"/./")!=path.npos))return {};
    if(host!=L"github.com" && !path.starts_with(L"/github-production-release-asset/"))return {};
    return Url{std::wstring(host),std::wstring(path)};
}
template<class Sink> unsigned get(std::wstring address,std::uint64_t max,Sink&& sink){
    using Clock=std::chrono::steady_clock;
    const auto end=Clock::now()+std::chrono::seconds(45);
    Http session{WinHttpOpen(L"SherScreenPro Updater/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0)};
    if(!session.h || !WinHttpSetTimeouts(session.h,3500,5000,5000,7000))return 0;
    for(int i=0;i<4 && Clock::now()<end;++i){
        const auto target=url(address);
        if(!target)return 0;
        Http conn{WinHttpConnect(session.h,target->host.c_str(),INTERNET_DEFAULT_HTTPS_PORT,0)};
        if(!conn.h)return 0;
        Http req{WinHttpOpenRequest(conn.h,L"GET",target->path.c_str(),nullptr,WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_ESCAPE_DISABLE)};
        if(!req.h)return 0;
        DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        DWORD disable=WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION;
        if(!WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) ||
           !WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)) ||
           !WinHttpSendRequest(req.h,WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0) ||
           !WinHttpReceiveResponse(req.h,nullptr))return 0;
        DWORD code{},len=sizeof(code);
        if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&len,nullptr))return 0;
        if(code==301 || code==302 || code==303 || code==307 || code==308){
            std::array<wchar_t,8193> loc{};
            len=static_cast<DWORD>(sizeof(loc));
            if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_LOCATION,nullptr,loc.data(),&len,nullptr))return 0;
            std::wstring next(loc.data());
            if(!redirect_allowed(address,next))return 0;
            address=std::move(next);
            continue;
        }
        if(code!=200)return code;
        std::array<unsigned char,32*1024> buf{};
        std::uint64_t total{};
        while(Clock::now()<end){
            DWORD n{};
            if(!WinHttpReadData(req.h,buf.data(),static_cast<DWORD>(buf.size()),&n))return 0;
            if(!n)return 200;
            if(total+n>max || !sink(buf.data(),n))return 0;
            total+=n;
        }
        return 0;
    }
    return 0;
}
std::wstring filename(const Release& r,bool portable){
    return L"SherScreenPro-"+r.label+(portable?L"-portable-win-x64.zip":L"-setup-win-x64.exe");
}
bool valid_release(const Release& r){
    std::string v;
    for(wchar_t c:r.label){if(c>127)return false;v.push_back(static_cast<char>(c));}
    const auto parsed=version(v);
    return parsed && *parsed==r.version && r.version>current;
}
bool temp_folder(Scratch& s){
    PWSTR local{};
    const auto status=SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local);
    std::filesystem::path base;
    if(SUCCEEDED(status) && local)base=local;
    CoTaskMemFree(local);
    if(base.empty())return false;
    GUID g{};
    if(FAILED(CoCreateGuid(&g)))return false;
    wchar_t id[40]{};
    if(!StringFromGUID2(g,id,40))return false;
    const auto candidate=base/(std::wstring(L"SherScreenPro-update-")+id);
    if(!CreateDirectoryW(candidate.c_str(),nullptr))return false;
    s.dir=candidate;
    return true;
}
bool mark(const std::filesystem::path& path){
    const auto ads=path.wstring()+L":Zone.Identifier";
    File f{CreateFileW(ads.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
    constexpr char zone[]="[ZoneTransfer]\r\nZoneId=3\r\n";
    DWORD n{};
    return f && WriteFile(f.h,zone,sizeof(zone)-1,&n,nullptr) && n==sizeof(zone)-1;
}
bool file_matches(HANDLE h,const Asset& a){
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(h,&size) || size.QuadPart<0 || static_cast<std::uint64_t>(size.QuadPart)!=a.size)return false;
    std::array<unsigned char,32768> buf{};
    Hash hash;
    if(!hash.init())return false;
    DWORD n{};
    do {
        if(!ReadFile(h,buf.data(),static_cast<DWORD>(buf.size()),&n,nullptr) || (n && !hash.add(buf.data(),n)))return false;
    }while(n);
    Digest d{};
    return hash.finish(d) && d==a.sha;
}
}
std::optional<Version> version(std::string_view s){
    Version v;
    for(size_t i=0;i<3;i++){
        const auto dot=s.find('.');
        if((i<2)==(dot==s.npos) || !number(s.substr(0,dot),v.numbers[i]) || v.numbers[i]>65535)return {};
        if(i<2)s.remove_prefix(dot+1);
    }
    return v;
}
std::optional<Release> verify(std::string_view s,std::string_view pub){
    if(s.size()>512 || s.empty() || s.back()!='\n')return {};
    std::array<std::string_view,5> lines{};
    const auto full=s;
    for(auto& line:lines){
        const auto nl=s.find('\n');
        if(nl==s.npos)return {};
        line=s.substr(0,nl);
        s.remove_prefix(nl+1);
    }
    if(!s.empty() || lines[0]!="SherScreenPro-update-v1" || !lines[1].starts_with("version ") ||
       !lines[4].starts_with("sig "))return {};
    const auto v=lines[1].substr(8);
    const auto parsed=version(v);
    Release rel{};
    if(!parsed || !asset(lines[2],"setup ",rel.setup) || !asset(lines[3],"zip ",rel.zip) ||
       !signature(full.substr(0,full.size()-lines[4].size()-1),lines[4].substr(4),pub))return {};
    rel.version=*parsed;
    rel.label.assign(v.begin(),v.end());
    return rel;
}
bool redirect_allowed(std::wstring_view from,std::wstring_view to){
    const auto a=url(from),b=url(to);
    if(!a || !b || a->host!=L"github.com")return false;
    if(b->host!=L"github.com")return true;
    return from==manifest_url && b->path.starts_with(L"/xero711/SherScreenPro/releases/download/v") &&
           b->path.ends_with(L"/SherScreenPro-update-v1.txt");
}
Result check(){
    std::string raw;
    const auto status=get(std::wstring(manifest_url),512,[&](const auto* p,DWORD n){
        raw.append(reinterpret_cast<const char*>(p),n);return true;
    });
    if(status==404){Result r;r.status=Status::NoManifest;return r;}
    if(status!=200)return {};
    const auto release=verify(raw,public_key_hex);
    if(!release)return {};
    Result r;r.release=*release;
    r.status=release->version>current?Status::Available:Status::Current;
    return r;
}
Result download(Release rel,bool portable){
    if(!valid_release(rel))return {};
    const auto& a=portable?rel.zip:rel.setup;
    Scratch scratch;
    if(!temp_folder(scratch))return {};
    const auto name=filename(rel,portable);
    scratch.file=scratch.dir/name;
    File f{CreateFileW(scratch.file.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if(!f)return {};
    const auto address=std::wstring(github)+L"download/v"+rel.label+L"/"+name;
    const auto status=get(address,a.size,[&](const auto* p,DWORD n){
        DWORD written{};return WriteFile(f.h,p,n,&written,nullptr) && written==n;
    });
    if(status!=200 || !SetFilePointerEx(f.h,{},nullptr,FILE_BEGIN) || !file_matches(f.h,a))return {};
    f.close();
    if(!mark(scratch.file))return {};
    Result r;r.status=Status::Downloaded;r.release=std::move(rel);r.path=scratch.file;r.portable=portable;
    scratch.keep=true;
    return r;
}
bool run_installer(HWND owner,const Result& r){
    if(r.status!=Status::Downloaded || r.portable || !valid_release(r.release) ||
       r.path.filename()!=filename(r.release,false))return false;
    File f{CreateFileW(r.path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if(!f || !GetFileInformationByHandle(f.h,&info) || (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
       !file_matches(f.h,r.release.setup))return false;
    SHELLEXECUTEINFOW launch{sizeof(launch)};
    launch.fMask=SEE_MASK_NOASYNC;launch.hwnd=owner;launch.lpVerb=L"open";
    launch.lpFile=r.path.c_str();launch.nShow=SW_SHOWNORMAL;
    return ShellExecuteExW(&launch)!=FALSE;
}
bool verify_package(const std::filesystem::path& path,const Asset& asset) {
    if(asset.size<min_package || asset.size>max_package)return false;
    File f{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    return f && GetFileInformationByHandle(f.h,&info) && !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
        file_matches(f.h,asset);
}
bool show_zip(HWND owner,const Result& r){
    if(r.status!=Status::Downloaded || !r.portable || !valid_release(r.release) ||
       r.path.filename()!=filename(r.release,true) || !verify_package(r.path,r.release.zip))return false;
    const auto folder=r.path.parent_path();
    return reinterpret_cast<INT_PTR>(ShellExecuteW(owner,L"open",folder.c_str(),nullptr,nullptr,SW_SHOWNORMAL))>32;
}
}
