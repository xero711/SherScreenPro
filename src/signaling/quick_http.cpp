#include "signaling/quick_http.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <windns.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "dnsapi.lib")

namespace sher::quick_http {
namespace {
using namespace std::chrono_literals;
using Tick = ULONGLONG;
constexpr std::string_view suffix = ".trycloudflare.com";
constexpr std::string_view marker = "sher-quick.invalid";
constexpr std::size_t header_limit = 8192;
constexpr unsigned max_requests = 48, max_gets = 8;
constexpr std::size_t max_local_clients = 4;
constexpr unsigned register_ms=30000, readiness_ms=24000;
constexpr std::string_view pin = "d0e5ea55d46d0d28e5b55029f5a960b08751594634eb75e43652aeeb0082bcba";

bool hostname(std::string_view s) noexcept {
    if (s.size() <= suffix.size() || s.size() > suffix.size()+63 || !s.ends_with(suffix)) return false;
    s.remove_suffix(suffix.size());
    return s.front() != '-' && s.back() != '-' &&
        std::all_of(s.begin(),s.end(),[](char c) { return (c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'; });
}
bool keychar(char c) noexcept {
    return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_';
}
bool sealed(std::string_view text) noexcept {
    // Opaque ciphertext only. The peer verifies the JWE, expected role and ICE contents.
    return text.size()>6 && text.size()<=max_payload && text.starts_with("sher1:") &&
           std::all_of(text.begin()+6,text.end(),keychar);
}
bool capability(std::string& text) {
    constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::array<unsigned char,32> bits{};
    if (BCryptGenRandom(nullptr,bits.data(),static_cast<ULONG>(bits.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0) return false;
    text.clear();
    for (auto byte : bits) text.push_back(alphabet[byte & 63u]);
    SecureZeroMemory(bits.data(),bits.size());
    return true;
}
bool parse_host(std::string_view line, std::string& out) {
    constexpr std::string_view prefix="https://";
    if (line.size()>4096) return false;
    const auto i=line.find(prefix);
    if (i==line.npos || (i && line[i-1]!=' ' && line[i-1]!='\t' && line[i-1]!='|')) return false;
    line.remove_prefix(i+prefix.size());
    if (line.find(prefix)!=line.npos) return false;
    auto name=line.substr(0,line.find_first_of(" \t\r\n|"));
    if (name.ends_with('/')) name.remove_suffix(1);
    if (!hostname(name)) return false;
    out.assign(name);
    return true;
}
std::wstring wide(std::string_view s) { return {s.begin(),s.end()}; }
void erase(std::string& s) noexcept { if(!s.empty()) SecureZeroMemory(s.data(),s.size()); s.clear(); }
struct Handle {
    HANDLE h{};
    Handle()=default;
    explicit Handle(HANDLE v):h(v){}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    ~Handle(){reset();}
    explicit operator bool()const noexcept{return h&&h!=INVALID_HANDLE_VALUE;}
    void reset(HANDLE v=nullptr) noexcept {if (*this) CloseHandle(h); h=v;}
};
struct Socket {
    SOCKET s{INVALID_SOCKET};
    explicit Socket(SOCKET v=INVALID_SOCKET):s(v){}
    Socket(const Socket&)=delete;
    Socket& operator=(const Socket&)=delete;
    Socket(Socket&& other) noexcept:s(std::exchange(other.s,INVALID_SOCKET)){}
    ~Socket(){reset();}
    explicit operator bool()const noexcept{return s!=INVALID_SOCKET;}
    bool nonblock()const noexcept {u_long nb=1;return ioctlsocket(s,FIONBIO,&nb)==0;}
    void reset(SOCKET v=INVALID_SOCKET)noexcept{if (*this) closesocket(s);s=v;}
};

bool pinned(HANDLE file, std::stop_token stop) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file,&size) || size.QuadPart!=55584112) return false;
    struct Hash {
        BCRYPT_HASH_HANDLE h{};
        ~Hash(){if(h) BCryptDestroyHash(h);}
    } hash;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&hash.h,nullptr,0,nullptr,0,0)<0) return false;
    std::vector<unsigned char> buf(64*1024);
    DWORD n{};
    for (;;) {
        if (stop.stop_requested() || !ReadFile(file,buf.data(),static_cast<DWORD>(buf.size()),&n,nullptr)) return false;
        if (!n) break;
        if (BCryptHashData(hash.h,buf.data(),n,0)<0) return false;
    }
    std::array<unsigned char,32> digest{};
    if (BCryptFinishHash(hash.h,digest.data(),static_cast<ULONG>(digest.size()),0)<0) return false;
    constexpr char hex[]="0123456789abcdef";
    for (std::size_t i=0;i<digest.size();++i)
        if (pin[2*i]!=hex[digest[i]>>4] || pin[2*i+1]!=hex[digest[i]&15]) return false;
    return true;
}
bool same_image(HANDLE source, HANDLE child) {
    std::wstring file(32768,L'\0');
    DWORD n=static_cast<DWORD>(file.size());
    if (!QueryFullProcessImageNameW(child,0,file.data(),&n)) return false;
    file.resize(n);
    Handle loaded(CreateFileW(file.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,
                              OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION a{},b{};
    return loaded && GetFileInformationByHandle(source,&a) && GetFileInformationByHandle(loaded.h,&b) &&
        a.dwVolumeSerialNumber==b.dwVolumeSerialNumber && a.nFileIndexHigh==b.nFileIndexHigh &&
        a.nFileIndexLow==b.nFileIndexLow && !(b.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT);
}

struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST ptr{};
    ~Attributes() { if(ptr) DeleteProcThreadAttributeList(ptr); }
    bool set(HANDLE& job, HANDLE (&handles)[2]) {
        SIZE_T n=0;
        InitializeProcThreadAttributeList(nullptr,2,0,&n);
        if(!n||n>65536) return false;
        storage.resize(n);
        auto p=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if(!InitializeProcThreadAttributeList(p,2,0,&n)) return false;
        ptr=p;
        return UpdateProcThreadAttribute(ptr,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,handles,sizeof(handles),nullptr,nullptr) &&
               UpdateProcThreadAttribute(ptr,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&job,sizeof(job),nullptr,nullptr);
    }
};

class Tunnel {
    Handle job_, process_, pipe_;
    std::string line_;
    bool discard_{}, banner_{};
public:
    std::string host;
    bool connected{};
    bool throttled{}; // Cloudflare refused a new quick tunnel (HTTP 429)
    ~Tunnel(){close();}
    void close() noexcept {
        if (job_) {
            TerminateJobObject(job_.h,0);
            job_.reset(); // kill-on-close even on abrupt app exit
        }
        if(process_) WaitForSingleObject(process_.h,2000);
        process_.reset();
        pipe_.reset();
        erase(line_);
    }
    bool launch(std::uint16_t port, std::stop_token stop) {
        std::wstring app(32768,L'\0');
        const DWORD len=GetModuleFileNameW(nullptr,app.data(),static_cast<DWORD>(app.size()));
        if (!len||len>=app.size()) return false;
        app.resize(len);
        const auto slash=app.find_last_of(L'\\');
        if(slash==app.npos || app.size()<4 || app[1]!=L':' || app[2]!=L'\\') return false;
        const auto drive=GetDriveTypeW(app.substr(0,3).c_str());
        if(drive!=DRIVE_FIXED && drive!=DRIVE_REMOVABLE) return false;
        app.resize(slash+1);
        app+=L"cloudflared.exe";
        Handle image(CreateFileW(app.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if(!image || !GetFileInformationByHandle(image.h,&info) ||
            (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !pinned(image.h,stop)) return false;

        job_.reset(CreateJobObjectW(nullptr,nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit=1;
        if(!job_||!SetInformationJobObject(job_.h,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return false;
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
        Handle output, input(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        if(!input || !CreatePipe(&pipe_.h,&output.h,&sa,8192) ||
            !SetHandleInformation(pipe_.h,HANDLE_FLAG_INHERIT,0)) return false;
        HANDLE allowed[]{input.h,output.h};
        Attributes attrs;
        if(!attrs.set(job_.h,allowed)) return false;
        STARTUPINFOEXW si{};
        si.StartupInfo.cb=sizeof(si);
        si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput=input.h;
        si.StartupInfo.hStdOutput=si.StartupInfo.hStdError=output.h;
        si.lpAttributeList=attrs.ptr;

        // Never inherit personal Tunnel configurations, proxy variables, tokens,
        // log destinations, profile directories, PATH entries or extra handles.
        std::array<wchar_t,MAX_PATH+1> win{},sys{},tmp{};
        constexpr UINT cap=MAX_PATH+1;
        const auto wn=GetWindowsDirectoryW(win.data(),cap), sn=GetSystemDirectoryW(sys.data(),cap);
        const auto tn=GetTempPathW(cap,tmp.data());
        std::string nonce;
        if(!wn||wn>=cap||!sn||sn>=cap||!tn||tn>=cap||!capability(nonce)) return false;
        const auto isolated=std::wstring(tmp.data())+L"SherSignal-"+wide(nonce);
        std::wstring env;
        const auto add=[&](const wchar_t* name, const std::wstring& value){
            env+=name;env+=L'=';env+=value;env.push_back(L'\0');
        };
        add(L"APPDATA",isolated);add(L"CFDPATH",isolated);add(L"HOME",isolated);
        add(L"HOMEPATH",isolated);add(L"LOCALAPPDATA",isolated);add(L"NO_AUTOUPDATE",L"true");
        add(L"PATH",sys.data());add(L"SystemRoot",win.data());add(L"TEMP",tmp.data());
        add(L"TMP",tmp.data());add(L"USERPROFILE",isolated);add(L"windir",win.data());
        env.push_back(L'\0');
        std::wstring cmd=L"\""+app+L"\" tunnel --config= --no-autoupdate --no-prechecks "
            L"--management-diagnostics=false --metrics 127.0.0.1:0 --loglevel info "
            L"--http-host-header sher-quick.invalid --no-chunked-encoding "
            L"--url http://127.0.0.1:"+std::to_wstring(port);
#ifdef SHER_QUICK_HTTP_TESTING
        cmd=L"\""+app+L"\" --version"; // test binary can never open a public tunnel
#endif
        PROCESS_INFORMATION pi{};
        const DWORD flags=EXTENDED_STARTUPINFO_PRESENT|CREATE_SUSPENDED|CREATE_NO_WINDOW|CREATE_UNICODE_ENVIRONMENT;
        if(stop.stop_requested()||!CreateProcessW(app.c_str(),cmd.data(),nullptr,nullptr,TRUE,flags,env.data(),
                                                   sys.data(),&si.StartupInfo,&pi)) return false;
        process_.reset(pi.hProcess);
        Handle thread(pi.hThread);
        if(!same_image(image.h,process_.h)||stop.stop_requested()||ResumeThread(thread.h)==static_cast<DWORD>(-1)) {
            close();
            return false;
        }
        return true;
    }
    bool service_output() {
        if(!process_) return false;
        // Read before checking for exit, so a final refusal (e.g. HTTP 429) is seen.
        const bool exited=WaitForSingleObject(process_.h,0)!=WAIT_TIMEOUT;
        // Drain a bounded amount every turn; never retain or emit diagnostics.
        for(unsigned chunk=0;chunk<8;++chunk){
            DWORD available=0;
            if(!PeekNamedPipe(pipe_.h,nullptr,0,nullptr,&available,nullptr)) return false;
            if(!available) break;
            char buf[2048];
            DWORD read=0;
            if(!ReadFile(pipe_.h,buf,std::min<DWORD>(available,sizeof(buf)),&read,nullptr)||!read) return false;
            for(DWORD i=0;i<read && (host.empty()||!connected);++i){
                const char c=buf[i];
                if(c=='\n'||c=='\r') {
                    if(!discard_) {
                        if(line_.find("quick Tunnel has been created!")!=line_.npos) banner_=true;
                        if(banner_&&host.empty()) (void)parse_host(line_,host);
                        if(line_.find("Registered tunnel connection")!=line_.npos) connected=true;
                        if(line_.find("status 429")!=line_.npos) throttled=true;
                    }
                    erase(line_);discard_=false;
                } else if(!discard_) {
                    if(line_.size()>=4096) discard_=true;
                    else line_.push_back(c);
                }
            }
            SecureZeroMemory(buf,read);
        }
        return !exited;
    }
};
struct Lifetime {
    std::stop_token own, external;
    Tick end{};
    bool stopped()const noexcept{return own.stop_requested()||external.stop_requested();}
    bool alive()const noexcept{return !stopped() && GetTickCount64()<end;}
};
#ifndef SHER_QUICK_HTTP_TESTING
struct DnsLookup {
    std::wstring name;
    Handle done{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    DNS_QUERY_REQUEST request{};
    DNS_QUERY_RESULT result{};
    DNS_QUERY_CANCEL cancel{};
    std::atomic<bool> found{};
    bool pending{};
    ~DnsLookup(){if(result.pQueryRecords)DnsRecordListFree(result.pQueryRecords,DnsFreeRecordList);}
};
using DnsOwner=std::shared_ptr<DnsLookup>;
void WINAPI dns_complete(void* context,DNS_QUERY_RESULT* result)noexcept{
    std::unique_ptr<DnsOwner> holder(static_cast<DnsOwner*>(context));
    if(!holder)return;
    const auto& item=**holder;
    (*holder)->found=result&&result->QueryStatus==ERROR_SUCCESS&&result->pQueryRecords;
    SetEvent(item.done.h);
}
DnsOwner start_dns(std::wstring_view host,WORD family){
    auto item=std::make_shared<DnsLookup>();
    if(!item->done)return {};
    item->name.assign(host);
    item->result.Version=DNS_QUERY_RESULTS_VERSION1;
    item->request.Version=DNS_QUERY_REQUEST_VERSION1;
    item->request.QueryName=item->name.c_str();
    item->request.QueryType=family;
    item->request.QueryOptions=DNS_QUERY_BYPASS_CACHE;
    item->request.pQueryCompletionCallback=dns_complete;
    auto holder=std::make_unique<DnsOwner>(item);
    item->request.pQueryContext=holder.get();
    const auto status=DnsQueryEx(&item->request,&item->result,&item->cancel);
    if(status==DNS_REQUEST_PENDING){
        item->pending=true;
        (void)holder.release(); // query callback owns this reference until completion
    }else{
        item->found=status==ERROR_SUCCESS&&item->result.QueryStatus==ERROR_SUCCESS&&item->result.pQueryRecords;
        SetEvent(item->done.h);
    }
    return item;
}
bool probe_dns(std::wstring_view host,const Lifetime& life){
    if(!life.alive())return false;
    auto a=start_dns(host,DNS_TYPE_A),aaaa=start_dns(host,DNS_TYPE_AAAA);
    struct Cancel {
        DnsOwner& a;DnsOwner& aaaa;
        ~Cancel(){for(auto* item:{&a,&aaaa})if(*item&&(*item)->pending&&
          WaitForSingleObject((*item)->done.h,0)==WAIT_TIMEOUT)(void)DnsCancelQuery(&(*item)->cancel);}
    } cancel{a,aaaa};
    while(life.alive()){
        const auto done=[](const DnsOwner& item){return !item||WaitForSingleObject(item->done.h,0)!=WAIT_TIMEOUT;};
        if((a&&a->found)||(aaaa&&aaaa->found))return true;
        if(done(a)&&done(aaaa))break;
        std::this_thread::sleep_for(25ms);
    }
    return false;
}
#endif
Result exchange(const Endpoint& ep,bool post,std::string_view payload,std::string& out,const Lifetime& life,
                bool readiness=false
#ifdef SHER_QUICK_HTTP_TESTING
                ,std::uint16_t test_port=0
#endif
                );
bool wait_socket(SOCKET s, short event, const Lifetime& life) {
    while(life.alive()){
        WSAPOLLFD f{s,event,0};
        int rc=WSAPoll(&f,1,35);
        if(rc<0)return false;
        if(rc>0)return (f.revents&event)!=0;
    }
    return false;
}
bool send_all(SOCKET s,std::string_view msg,const Lifetime& life) {
    std::size_t cursor=0;
    while(cursor<msg.size()&&wait_socket(s,POLLWRNORM,life)){
        const int n=::send(s,msg.data()+cursor,static_cast<int>(msg.size()-cursor),0);
        if(n==SOCKET_ERROR&&WSAGetLastError()==WSAEWOULDBLOCK)continue;
        if(n<=0)return false;
        cursor+=static_cast<std::size_t>(n);
    }
    return cursor==msg.size();
}
bool reply(SOCKET s,int status,std::string_view data,const Lifetime& life) {
    std::string msg="HTTP/1.1 "+std::to_string(status);
    msg+=status==200?" OK\r\n":(status==204?" No Content\r\n":" Rejected\r\n");
    msg+="Cache-Control: private, no-store, max-age=0\r\nPragma: no-cache\r\n"
         "X-Content-Type-Options: nosniff\r\nContent-Security-Policy: default-src 'none'\r\n"
         "Referrer-Policy: no-referrer\r\nConnection: close\r\n";
    if(status!=204)msg+="Content-Type: application/octet-stream\r\nContent-Length: "+std::to_string(data.size())+"\r\n";
    msg+="\r\n";
    msg.append(data);
    if(!send_all(s,msg,life))return false;
    shutdown(s,SD_SEND);
    return true;
}
// RFC 6455 handshake key: exactly 16 random bytes, base64 with padding.
bool websocket_key(std::string_view key) noexcept {
    if(key.size()!=24||!key.ends_with("=="))return false;
    return std::all_of(key.begin(),key.end()-2,[](char c){
        return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='+'||c=='/';
    }) && std::string_view("AQgw").find(key[21])!=std::string_view::npos;
}
bool websocket_accept(std::string_view key,std::string& out) {
    constexpr std::string_view guid="258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string input(key);
    input.append(guid);
    std::array<unsigned char,20> digest{};
    if(BCryptHash(BCRYPT_SHA1_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(input.data()),
                  static_cast<ULONG>(input.size()),digest.data(),static_cast<ULONG>(digest.size()))<0)return false;
    constexpr char table[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out.clear();
    for(std::size_t i=0;i<digest.size();i+=3){
        const unsigned a=digest[i],b=i+1<digest.size()?digest[i+1]:0u,c=i+2<digest.size()?digest[i+2]:0u;
        const unsigned v=(a<<16)|(b<<8)|c;
        out.push_back(table[(v>>18)&63]);
        out.push_back(table[(v>>12)&63]);
        out.push_back(i+1<digest.size()?table[(v>>6)&63]:'=');
        out.push_back(i+2<digest.size()?table[v&63]:'=');
    }
    return out.size()==28;
}
bool contains_token(std::string_view list,std::string_view token) noexcept {
    while(!list.empty()){
        auto comma=list.find(',');
        auto item=list.substr(0,comma);
        while(!item.empty()&&(item.front()==' '||item.front()=='\t'))item.remove_prefix(1);
        while(!item.empty()&&(item.back()==' '||item.back()=='\t'))item.remove_suffix(1);
        if(item.size()==token.size()&&std::equal(item.begin(),item.end(),token.begin(),[](char x,char y){
            if(x>='A'&&x<='Z')x=static_cast<char>(x-'A'+'a');
            return x==y;
        }))return true;
        if(comma==list.npos)break;
        list.remove_prefix(comma+1);
    }
    return false;
}
bool equal_header(std::string_view a,std::string_view b)noexcept{
    if(a.size()!=b.size())return false;
    for(std::size_t i=0;i<a.size();++i){
        char c=a[i];
        if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
        if(c!=b[i])return false;
    }
    return true;
}
bool authorized(std::string_view value,std::string_view token)noexcept{
    if(!value.starts_with("Bearer ")||token.size()!=32||value.size()!=39)return false;
    value.remove_prefix(7);
    unsigned mismatch=0;
    for(std::size_t i=0;i<32;++i)mismatch|=static_cast<unsigned char>(value[i]^token[i]);
    return mismatch==0;
}

struct Request {
    bool post{};
    bool link{};
    bool readiness{};
    std::size_t length{};
    std::string ws_key;
};
// Deliberately NOT an HTTP proxy, file server or general URL resolver.
// Exactly one bounded request on each connection. No pipeline, cookies, CORS,
// multipart, path interpretation or compressed/chunked inputs. The only upgrade
// is the authenticated relay WebSocket on the fixed path /v1/link.
int parse_headers(std::string_view input, const std::string& token, Request& out) {
    if(input.size()>header_limit||!input.ends_with("\r\n\r\n"))return 400;
    const auto split=input.find("\r\n");
    const auto first=input.substr(0,split);
    out.post=first=="POST /v1/exchange HTTP/1.1";
    out.link=first=="GET /v1/link HTTP/1.1";
    out.readiness=first=="GET /v1/ready HTTP/1.1";
    if(!out.post&&!out.link&&!out.readiness&&first!="GET /v1/exchange HTTP/1.1")return 404;
    input.remove_prefix(split+2);
    bool have_length=false,have_type=false,have_host=false,have_auth=false;
    bool have_upgrade=false,have_version=false,have_upgrade_connection=false;
    unsigned fields=0;
    while(input!="\r\n"){
        const auto break_at=input.find("\r\n");
        if(break_at==input.npos||!break_at||++fields>64)return 400;
        const auto field=input.substr(0,break_at);
        input.remove_prefix(break_at+2);
        const auto colon=field.find(':');
        if(!colon||colon==field.npos||colon>64)return 400;
        const auto name=field.substr(0,colon);
        if(!std::all_of(name.begin(),name.end(),keychar))return 400;
        auto value=field.substr(colon+1);
        if(!std::all_of(value.begin(),value.end(),[](char c){return (c>=' '&&c<='~')||c=='\t';}))return 400;
        while(!value.empty()&&(value.front()==' '||value.front()=='\t'))value.remove_prefix(1);
        while(!value.empty()&&(value.back()==' '||value.back()=='\t'))value.remove_suffix(1);
        if(equal_header(name,"host")){
            if(have_host||value!=marker)return 400;
            have_host=true;
        }else if(equal_header(name,"authorization")){
            if(have_auth||!authorized(value,token))return 403;
            have_auth=true;
        }else if(equal_header(name,"content-length")){
            if(have_length||value.empty()||value.size()>5||(value.size()>1&&value.front()=='0'))return 400;
            auto end=std::from_chars(value.data(),value.data()+value.size(),out.length);
            if(end.ec!=std::errc{}||end.ptr!=value.data()+value.size())return 400;
            if(out.length>max_payload)return 413;
            have_length=true;
        }else if(equal_header(name,"content-type")){
            if(have_type||!equal_header(value,"application/octet-stream"))return 415;
            have_type=true;
        }else if(out.link&&equal_header(name,"upgrade")){
            if(have_upgrade||!equal_header(value,"websocket"))return 400;
            have_upgrade=true;
        }else if(out.link&&equal_header(name,"sec-websocket-key")){
            if(!out.ws_key.empty()||!websocket_key(value))return 400;
            out.ws_key.assign(value);
        }else if(out.link&&equal_header(name,"sec-websocket-version")){
            if(have_version||value!="13")return 400;
            have_version=true;
        }else if(out.link&&equal_header(name,"connection")){
            if(have_upgrade_connection||!contains_token(value,"upgrade"))return 400;
            have_upgrade_connection=true;
        }else if(equal_header(name,"transfer-encoding")||equal_header(name,"content-encoding")||
            equal_header(name,"upgrade")||equal_header(name,"trailer")||equal_header(name,"expect")||
            equal_header(name,"origin")||equal_header(name,"cookie")||equal_header(name,"range")||
            equal_header(name,"proxy-authorization")||equal_header(name,"sec-websocket-protocol"))return 400;
        // Other Sec-WebSocket-* (e.g. extensions) are declined by omission in the 101.
    }
    if(!have_auth)return 403;
    if(out.link)return have_host&&have_upgrade&&have_upgrade_connection&&have_version&&
        !out.ws_key.empty()&&!have_type&&out.length==0?200:400;
    if(!have_host||(out.post?(!have_length||!out.length||!have_type):out.length!=0))return 400;
    return 200;
}
int receive_request(SOCKET s, const std::string& token, Request& req, std::string& body, const Lifetime& life){
    std::string bytes;
    bytes.reserve(header_limit);
    bool complete_headers=false;
    std::array<char,4096> buf{};
    while(wait_socket(s,POLLRDNORM,life)){
        const auto n=recv(s,buf.data(),static_cast<int>(buf.size()),0);
        if(n==SOCKET_ERROR&&WSAGetLastError()==WSAEWOULDBLOCK)continue;
        if(n<=0)return 0;
        bytes.append(buf.data(),static_cast<std::size_t>(n));
        if(!complete_headers){
            const auto boundary=bytes.find("\r\n\r\n");
            if(boundary==bytes.npos){
                if(bytes.size()>=header_limit)return 431;
                continue;
            }
            const auto header=boundary+4;
            if(header>header_limit)return 431;
            const int code=parse_headers(std::string_view(bytes).substr(0,header),token,req);
            if(code!=200)return code;
            SecureZeroMemory(bytes.data(),header);
            bytes.erase(0,header);
            complete_headers=true;
        }
        if(bytes.size()>req.length)return 400;
        if(bytes.size()==req.length){
            if(req.post&&!sealed(bytes))return 400;
            body=std::move(bytes);
            return 200;
        }
    }
    return 0;
}

} // namespace

bool valid(const Endpoint& ep) noexcept {
    return hostname(ep.host)&&ep.path.size()==32&&std::all_of(ep.path.begin(),ep.path.end(),keychar);
}

struct Host::Impl {
    std::mutex gate;
    std::condition_variable_any change;
    std::deque<std::string> queue;
    std::string offer,token,public_name;
    Result state{Result::pending};
    bool ready{},winsock{};
    bool link_ready{},linked{},claiming{};
    unsigned accepted{},gets{};
    std::uint16_t port{};
    Tick expiry{};
    Socket listener;
    Socket link; // upgraded relay WebSocket until take_link(); guarded by gate
    Tunnel helper;
    std::stop_token lifetime_stop;
    std::jthread worker;
    ~Impl() {
        if(worker.joinable()){worker.request_stop(); worker.join();}
        cleanup();
    }
    void cleanup() noexcept {
        // Stop forwarding before releasing the ephemeral port for reuse.
        helper.close();
        listener.reset();
        {
            std::lock_guard lock(gate);
            link.reset();
            link_ready=false;
            erase(offer);
            erase(token);
        }
        if(winsock){WSACleanup();winsock=false;}
    }
    bool upgrade(SOCKET s,const Request& req,const Lifetime& life) {
        std::string accept;
        if(!websocket_accept(req.ws_key,accept))return false;
        std::string msg="HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: "+accept+"\r\nCache-Control: no-store\r\n\r\n";
        return send_all(s,msg,life);
    }
    bool bind_local() {
        WSADATA data{};
        if(WSAStartup(MAKEWORD(2,2),&data)!=0)return false;
        winsock=true;
        // Overlapped (as with socket()): accepted sockets inherit it. A non-overlapped
        // socket serializes I/O, so a blocked recv() would hold back send() on the
        // relay link from another thread until data arrives.
        listener.reset(WSASocketW(AF_INET,SOCK_STREAM,IPPROTO_TCP,nullptr,0,WSA_FLAG_OVERLAPPED|WSA_FLAG_NO_HANDLE_INHERIT));
        BOOL yes=TRUE;
        if(!listener||setsockopt(listener.s,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&yes),sizeof(yes))!=0||!listener.nonblock())return false;
        sockaddr_in address{};
        address.sin_family=AF_INET;
        address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if(::bind(listener.s,reinterpret_cast<sockaddr*>(&address),sizeof(address))||::listen(listener.s,4))return false;
        int n=sizeof(address);
        if(getsockname(listener.s,reinterpret_cast<sockaddr*>(&address),&n)||n!=sizeof(address)||
           address.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))return false;
        port=ntohs(address.sin_port);
        return port!=0;
    }
    void handle(Socket& incoming,const Lifetime& request) {
        Request req;
        std::string body;
        const int status=receive_request(incoming.s,token,req,body,request);
        if(!status)return;
        if(status!=200){(void)reply(incoming.s,status,{},request);return;}
        if(req.link){
            // Exactly one relay link per invitation, and only by a holder of the
            // Bearer who already fetched the sealed offer. Nothing is relayed here:
            // the owner decides whether to use it after authenticating the peer.
            bool eligible=false;
            {
                std::lock_guard lock(gate);
                if(gets&&!linked&&!claiming&&request.alive())claiming=eligible=true;
            }
            if(!eligible){(void)reply(incoming.s,409,{},request);return;}
            bool upgraded=false;
            try{upgraded=upgrade(incoming.s,req,request);}catch(...){}
            const BOOL yes=TRUE;
            if(upgraded)(void)setsockopt(incoming.s,IPPROTO_TCP,TCP_NODELAY,
                                       reinterpret_cast<const char*>(&yes),sizeof(yes));
            {
                std::lock_guard lock(gate);
                claiming=false;
                if(!upgraded||!request.alive())return;
                link.reset(incoming.s);
                incoming.s=INVALID_SOCKET;
                link_ready=linked=true;
            }
            change.notify_all();
            return;
        }
        if(req.readiness){
            // An authenticated self-probe does not burn the GET quota or
            // authorize a WebSocket. Ciphertext only.
            (void)reply(incoming.s,200,offer,request);
            return;
        }
        if(!req.post){
            bool eligible=false;
            {
                std::lock_guard lock(gate);
                if(!linked&&gets<max_gets&&accepted<max_submissions&&request.alive()){
                    ++gets;eligible=true;
                }
            }
            (void)reply(incoming.s,eligible?200:429,eligible?std::string_view(offer):std::string_view{},request);
            return;
        }
        int answer_status=409;
        {
            std::lock_guard lock(gate);
            if(gets&&!linked&&request.alive()){
                if(accepted>=max_submissions)answer_status=429;
                else{
                    // Commit once before sending 204. A lost response no
                    // longer silently discards this bounded ciphertext. The
                    // owner must still verify its JWE and commit DTLS/consent.
                    queue.push_back(std::move(body));
                    ++accepted;
                    answer_status=204;
                }
            }
        }
        if(answer_status==204)change.notify_all();
        (void)reply(incoming.s,answer_status,{},request);
    }
    Result serve(std::stop_token own, std::stop_token external, unsigned ttl_ms, bool local) {
        Lifetime time{own,external,GetTickCount64()+register_ms};
        if(!local){
            while(time.alive()){
                if(!helper.service_output()||helper.throttled)return helper.throttled?Result::busy:Result::unavailable;
                if(!helper.host.empty()&&helper.connected)break;
                std::this_thread::sleep_for(25ms);
            }
            if(!time.alive())return time.stopped()?Result::cancelled:Result::unavailable;
        }
        if(time.stopped())return Result::cancelled;
        time.end=GetTickCount64()+ttl_ms;
        {
            std::lock_guard lock(gate);
            public_name=local?"fixture.trycloudflare.com":helper.host;
            expiry=time.end;
            ready=true;
        }
        change.notify_all();
        unsigned requests=0;
        {
            struct Active {
                std::shared_ptr<std::atomic<bool>> done;
                std::jthread task;
            };
            std::vector<Active> clients;
            clients.reserve(max_local_clients);
            while(time.alive()){
                {std::lock_guard lock(gate);if(linked)break;}
                if(!local&&!helper.service_output())return Result::network;
                std::erase_if(clients,[](const Active& client){return client.done->load();});
                if(clients.size()>=max_local_clients){std::this_thread::sleep_for(15ms);continue;}
                WSAPOLLFD f{listener.s,POLLRDNORM,0};
                const auto count=WSAPoll(&f,1,35);
                if(count<0 || (count && !(f.revents&POLLRDNORM)))return Result::network;
                if(!count)continue;
                sockaddr_in address{};
                int length=sizeof(address);
                Socket incoming(accept(listener.s,reinterpret_cast<sockaddr*>(&address),&length));
                if(!incoming||length!=sizeof(address)||address.sin_family!=AF_INET||
                   address.sin_addr.s_addr!=htonl(INADDR_LOOPBACK)||!incoming.nonblock())continue;
                if(++requests>max_requests)return Result::denied;
                auto done=std::make_shared<std::atomic<bool>>(false);
                clients.push_back({done,std::jthread([this,sd=std::move(incoming),time,done](std::stop_token child) mutable {
                    // This child is cancelled along with the Host/worker, even
                    // if a loopback proxy stalls halfway through a header.
                    std::stop_source joined;
                    std::stop_callback stop_child(child,[&]{joined.request_stop();});
                    std::stop_callback stop_host(time.own,[&]{joined.request_stop();});
                    const Lifetime request{joined.get_token(),time.external,std::min(time.end,GetTickCount64()+3000)};
                    try{handle(sd,request);}catch(...){}
                    sd.reset();
                    done->store(true);
                })});
            }
            // Join each bounded reader before cleanup can erase the invitation.
            for(auto& client:clients)client.task.request_stop();
        }
        bool relay=false;
        {std::lock_guard lock(gate);relay=linked;}
        if(!relay)return time.stopped()?Result::cancelled:Result::expired;
        // Relay mode: no further HTTP requests. Keep the connector alive (and its
        // output drained) for the session, until the owner closes this Host or
        // the session's stop_token fires. The invitation deadline no longer applies.
        listener.reset();
        while(!time.stopped()){
            if(!local&&!helper.service_output())return Result::network;
            std::this_thread::sleep_for(40ms);
        }
        return Result::cancelled;
    }
    Result start(std::string_view payload,Endpoint& out,std::stop_token external,unsigned ttl_ms,bool local) {
        out={};
        if(external.stop_requested())return Result::cancelled;
        if(!sealed(payload)||!ttl_ms||ttl_ms>lifetime_seconds*1000)return Result::invalid;
        lifetime_stop=external;
        offer.assign(payload);
        if(!capability(token)||!bind_local())return Result::unavailable;
        if(!local&&!helper.launch(port,external))return external.stop_requested()?Result::cancelled:Result::unavailable;
        worker=std::jthread([this,external,ttl_ms,local](std::stop_token own){
            Result result=Result::network;
            try{result=serve(own,external,ttl_ms,local);}catch(...){}
            {
                std::lock_guard lock(gate);
                state=result;
                queue.clear();
            }
            change.notify_all();
            cleanup();
        });
        std::unique_lock lock(gate);
        change.wait(lock,[&]{return ready||state!=Result::pending;});
        if(state!=Result::pending)return state;
        if(external.stop_requested())return Result::cancelled;
#ifndef SHER_QUICK_HTTP_TESTING
        // Registration isn't public reachability. Use one cancellable aggregate
        // budget (including DNS) and a dedicated, capability-checked self-probe;
        // no public invitation is emitted until it returns our exact ciphertext.
        if(!local){
            const auto until=std::min(expiry,GetTickCount64()+readiness_ms);
            const std::wstring whost=wide(public_name);
            const auto dns_until=std::min(until,GetTickCount64()+5500);
            bool dns_ready=false;
            while(GetTickCount64()<dns_until&&!dns_ready){
                const auto attempt=std::min(dns_until,GetTickCount64()+900);
                lock.unlock();
                dns_ready=probe_dns(whost,{{},external,attempt});
                lock.lock();
                if(external.stop_requested())return Result::cancelled;
                if(state!=Result::pending)return state;
                if(!dns_ready)change.wait_for(lock,external,450ms,[&]{return state!=Result::pending;});
            }
            Result probe=Result::network;
            // Some authorized Windows proxies resolve at the proxy itself.
            // A missing local A/AAAA record doesn't permit changing hosts or
            // accepting a different certificate: WinHTTP still verifies TLS.
            for(unsigned attempt=0;attempt<4&&GetTickCount64()<until;++attempt){
                change.wait_for(lock,external,attempt==0?350ms:650ms,[&]{return state!=Result::pending;});
                if(external.stop_requested())return Result::cancelled;
                if(state!=Result::pending)return state;
                if(GetTickCount64()>=until)break;
                Endpoint candidate{public_name,token};
                lock.unlock(); // the worker must remain free to serve the probe
                std::string echoed;
                try{
                    probe=exchange(candidate,false,{},echoed,{{},external,std::min(until,GetTickCount64()+6500)},true);
                }catch(...){probe=Result::network;}
                erase(candidate.path);
                lock.lock();
                if(external.stop_requested())return Result::cancelled;
                if(state!=Result::pending)return state;
                if(GetTickCount64()>=expiry)return Result::expired;
                if(probe==Result::ok){
                    if(echoed!=payload)return Result::invalid;
                    break;
                }
                if(probe!=Result::network&&probe!=Result::expired)return probe;
            }
            if(external.stop_requested())return Result::cancelled;
            if(state!=Result::pending)return state;
            if(GetTickCount64()>=expiry)return Result::expired;
            if(probe!=Result::ok)return probe;
        }
#endif
        if(external.stop_requested())return Result::cancelled;
        if(state!=Result::pending)return state;
        if(GetTickCount64()>=expiry)return Result::expired;
        out={public_name,token};
        return Result::ok;
    }
    Result take(std::string& out,std::stop_token stop,bool block){
        out.clear();
        std::unique_lock lock(gate);
        if(block)change.wait(lock,stop,[&]{
            return state!=Result::pending||!queue.empty()||accepted>=max_submissions;
        });
        if(stop.stop_requested()||lifetime_stop.stop_requested())return Result::cancelled;
        if(state!=Result::pending)return state;
        if(GetTickCount64()>=expiry)return Result::expired;
        if(queue.empty())return accepted>=max_submissions?Result::denied:Result::pending;
        out=std::move(queue.front());
        queue.pop_front();
        return Result::ok;
    }
    Result next(std::string& out,bool& relay,std::stop_token stop,unsigned timeout_ms){
        out.clear();relay=false;
        std::unique_lock lock(gate);
        (void)change.wait_for(lock,stop,std::chrono::milliseconds(timeout_ms),[&]{
            return state!=Result::pending||!queue.empty()||link_ready||lifetime_stop.stop_requested();
        });
        if(stop.stop_requested()||lifetime_stop.stop_requested())return Result::cancelled;
        if(!queue.empty()){
            out=std::move(queue.front());
            queue.pop_front();
            return Result::ok;
        }
        if(link_ready){relay=true;return Result::ok;}
        if(state!=Result::pending)return state;
        if(!linked&&GetTickCount64()>=expiry)return Result::expired;
        return Result::pending;
    }
    std::uintptr_t take_socket() noexcept {
        std::lock_guard lock(gate);
        if(!link_ready||!link)return ~std::uintptr_t{};
        const auto s=link.s;
        link.s=INVALID_SOCKET;
        link_ready=false;
        return static_cast<std::uintptr_t>(s);
    }
};

Host::Host()=default;
Host::~Host()=default;
void Host::close() noexcept {impl_.reset();}
Result Host::start(std::string_view offer,Endpoint& out,std::stop_token stop){
    close();
    out={};
    try {
        auto session=std::make_unique<Impl>();
        const auto result=session->start(offer,out,stop,lifetime_seconds*1000,false);
        if(result==Result::ok)impl_=std::move(session);
        return result;
    }catch(...){return Result::unavailable;}
}
Result Host::poll(std::string& data){
    data.clear();
    return impl_?impl_->take(data,{},false):Result::cancelled;
}
unsigned Host::remaining_ms() const {
    if(!impl_)return 0;
    std::lock_guard lock(impl_->gate);
    const auto now=GetTickCount64();
    if(impl_->state!=Result::pending||impl_->lifetime_stop.stop_requested()||now>=impl_->expiry)return 0;
    return static_cast<unsigned>(impl_->expiry-now);
}
Result Host::wait(std::string& data,std::stop_token stop){
    data.clear();
    if(!impl_)return Result::cancelled;
    auto result=impl_->take(data,stop,true);
    if(result!=Result::ok)close();
    return result;
}
Result Host::next(std::string& data,bool& linked,std::stop_token stop,unsigned timeout_ms){
    data.clear();linked=false;
    if(!impl_)return Result::cancelled;
    try{return impl_->next(data,linked,stop,timeout_ms);}catch(...){return Result::network;}
}
std::uintptr_t Host::take_link() noexcept {
    return impl_?impl_->take_socket():~std::uintptr_t{};
}
#ifdef SHER_QUICK_HTTP_TESTING
Result Host::start_loopback(std::string_view offer, Endpoint& out, std::uint16_t& port,std::stop_token stop,unsigned ttl){
    close();port=0;
    auto session=std::make_unique<Impl>();
    auto result=session->start(offer,out,stop,ttl,true);
    if(result==Result::ok){port=session->port;impl_=std::move(session);}
    return result;
}
bool test_parse_hostname(std::string_view line,std::string& value){return parse_host(line,value);}
#endif


namespace {
struct Internet {
    HINTERNET h{};
    explicit Internet(HINTERNET value):h(value){}
    ~Internet(){if(h)WinHttpCloseHandle(h);}
    Internet(const Internet&)=delete;
    Internet& operator=(const Internet&)=delete;
};
bool option(HINTERNET h,DWORD name,DWORD value)noexcept {
    return WinHttpSetOption(h,name,&value,sizeof(value))!=FALSE;
}
// WinHTTP callbacks may outlive a cancelled request. The request owns one
// reference through HANDLE_CLOSING, including all outstanding I/O buffers.
struct Transfer {
    Handle event{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    std::atomic<DWORD> status{},received{};
    std::array<char,8192> buffer{};
    std::wstring headers;
    std::string body;
    ~Transfer(){
        if(!headers.empty())SecureZeroMemory(headers.data(),headers.size()*sizeof(wchar_t));
        erase(body);
        SecureZeroMemory(buffer.data(),buffer.size());
    }
    bool completed(DWORD expected,const Lifetime& life)const{
        while(life.alive()){
            const DWORD wait=WaitForSingleObject(event.h,35);
            if(wait==WAIT_OBJECT_0)return status.load()==expected;
            if(wait!=WAIT_TIMEOUT)return false;
        }
        return false;
    }
};
using Context=std::shared_ptr<Transfer>;
void CALLBACK notify(HINTERNET,DWORD_PTR raw,DWORD status,void*,DWORD length)noexcept{
    auto* owner=reinterpret_cast<Context*>(raw);
    if(!owner)return;
    if(status==WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING){delete owner;return;}
    if(status!=WINHTTP_CALLBACK_STATUS_REQUEST_ERROR&&status!=WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE&&
        status!=WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE&&status!=WINHTTP_CALLBACK_STATUS_READ_COMPLETE)return;
    const auto ref=*owner;
    ref->received.store(length);
    ref->status.store(status);
    SetEvent(ref->event.h);
}

Result exchange(const Endpoint& ep,bool post,std::string_view payload,std::string& out,const Lifetime& life,
                bool readiness
#ifdef SHER_QUICK_HTTP_TESTING
                ,std::uint16_t test_port
#endif
                ){
    out.clear();
    if(!valid(ep)||(post&&!sealed(payload)))return Result::invalid;
    if(!life.alive())return life.stopped()?Result::cancelled:Result::network;
    std::wstring host=wide(ep.host);
    INTERNET_PORT port=INTERNET_DEFAULT_HTTPS_PORT;
    DWORD flags=WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH;
#ifdef SHER_QUICK_HTTP_TESTING
    // A separate test executable is *incapable* of connecting to public hosts.
    if(!test_port||ep.host!="fixture.trycloudflare.com")return Result::invalid;
    host=L"127.0.0.1";port=test_port;flags=WINHTTP_FLAG_REFRESH;
#endif
    HINTERNET hSession=nullptr;
#ifndef SHER_QUICK_HTTP_TESTING
    hSession=WinHttpOpen(L"SherScreenPro/0.5",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
      WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
#endif
    if(!hSession) {
        hSession=WinHttpOpen(L"SherScreenPro/0.5",WINHTTP_ACCESS_TYPE_NO_PROXY,
          WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
    }
    Internet session(hSession);
    if(!session.h||!WinHttpSetTimeouts(session.h,3000,3500,3500,5000))return Result::network;
    constexpr DWORD tls12=WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    if(!option(session.h,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12|WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3))
#endif
    {
        if(!option(session.h,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12))return Result::network;
    }
    Internet conn(WinHttpConnect(session.h,host.c_str(),port,0));
    if(!conn.h)return Result::network;
    Internet req(WinHttpOpenRequest(conn.h,post?L"POST":L"GET",readiness?L"/v1/ready":L"/v1/exchange",nullptr,
        WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,flags));
    if(!req.h||!option(req.h,WINHTTP_OPTION_DISABLE_FEATURE,WINHTTP_DISABLE_REDIRECTS|
      WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION)||
      !option(req.h,WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE,16384))return Result::network;

    auto io=std::make_shared<Transfer>();
    if(!io->event)return Result::network;
    io->body.assign(payload);
    io->headers=L"Accept: application/octet-stream\r\nAccept-Encoding: identity\r\nCache-Control: no-store\r\n";
    if(post)io->headers+=L"Content-Type: application/octet-stream\r\nContent-Length: "+std::to_wstring(payload.size())+L"\r\n";
#ifdef SHER_QUICK_HTTP_TESTING
    io->headers+=L"Host: sher-quick.invalid\r\n";
#endif
    io->headers+=L"Authorization: Bearer ";
    io->headers.reserve(io->headers.size()+ep.path.size()+2);
    for(const char c:ep.path)io->headers.push_back(static_cast<wchar_t>(c));
    io->headers+=L"\r\n";

    auto owner=std::make_unique<Context>(io);
    DWORD_PTR ctx=reinterpret_cast<DWORD_PTR>(owner.get());
    if(!WinHttpSetOption(req.h,WINHTTP_OPTION_CONTEXT_VALUE,&ctx,sizeof(ctx)))return Result::network;
    constexpr DWORD events=WINHTTP_CALLBACK_FLAG_HANDLES|WINHTTP_CALLBACK_FLAG_REQUEST_ERROR|
        WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE|WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE|
        WINHTTP_CALLBACK_FLAG_READ_COMPLETE;
    if(WinHttpSetStatusCallback(req.h,notify,events,0)==WINHTTP_INVALID_STATUS_CALLBACK)return Result::network;
    (void)owner.release();
    auto interrupted=[&](){return life.stopped()?Result::cancelled:Result::network;};
    const auto bytes=static_cast<DWORD>(payload.size());
    if(!life.alive()||!WinHttpSendRequest(req.h,io->headers.c_str(),static_cast<DWORD>(io->headers.size()),
        bytes?io->body.data():WINHTTP_NO_REQUEST_DATA,bytes,bytes,ctx)||
        !io->completed(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE,life)||
        !life.alive()||!WinHttpReceiveResponse(req.h,nullptr)||
        !io->completed(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE,life))return interrupted();
    DWORD code{},n=sizeof(code);
    if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
       WINHTTP_HEADER_NAME_BY_INDEX,&code,&n,WINHTTP_NO_HEADER_INDEX))return interrupted();
    if(!life.alive())return interrupted();
    if(code==429&&readiness)return Result::busy;
    if(code==401||code==403||code==409||code==429)return Result::denied;
    if(code==404||code==410)return Result::expired;
    if(code>=500)return Result::network;
    if(post)return code==204?Result::ok:Result::invalid;
    if(code!=200)return Result::invalid;
    wchar_t type[128]{};n=sizeof(type);
    if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,
       type,&n,WINHTTP_NO_HEADER_INDEX))return Result::invalid;
    std::wstring_view ct(type);
    if(const auto semi=ct.find(L';'); semi!=ct.npos)ct=ct.substr(0,semi);
    while(!ct.empty() && ct.back()==L' ')ct.remove_suffix(1);
    if(_wcsicmp(std::wstring(ct).c_str(),L"application/octet-stream")!=0)return Result::invalid;
    std::string message;
    for(;;){
        if(!life.alive()||!WinHttpReadData(req.h,io->buffer.data(),static_cast<DWORD>(io->buffer.size()),nullptr)||
           !io->completed(WINHTTP_CALLBACK_STATUS_READ_COMPLETE,life))return interrupted();
        const DWORD got=io->received.load();
        if(!got)break;
        if(got>io->buffer.size()||got>max_payload-message.size())return Result::invalid;
        message.append(io->buffer.data(),got);
    }
    if(!sealed(message))return Result::invalid;
    if(!life.alive())return interrupted();
    out=std::move(message);
    return Result::ok;
}
} // namespace

Result get_offer(const Endpoint& ep,std::string& offer,std::stop_token stop) {
    offer.clear();
    try {
        const Lifetime life{stop,{},GetTickCount64()+14000};
        for(unsigned attempt=0;attempt<3;++attempt){
            auto r=exchange(ep,false,{},offer,life);
            if(r!=Result::network||attempt==2)return r;
            const auto until=GetTickCount64()+450u*(attempt+1);
            while(life.alive()&&GetTickCount64()<until)std::this_thread::sleep_for(20ms);
        }
    }catch(...){}
    return Result::network;
}
Result post_answer(const Endpoint& ep,std::string_view answer,std::stop_token stop) {
    try {
        std::string unused;
        return exchange(ep,true,answer,unused,{stop,{},GetTickCount64()+10000});
    }catch(...){return Result::network;}
}
#ifdef SHER_QUICK_HTTP_TESTING
Result test_exchange(const Endpoint& ep,std::uint16_t port,bool post,std::string_view payload,
                     std::string& out,std::stop_token stop) {
    return exchange(ep,post,payload,out,{stop,{},GetTickCount64()+5000},false,port);
}
Result test_ready_probe(const Endpoint& ep,std::uint16_t port,std::string& out,std::stop_token stop) {
    return exchange(ep,false,{},out,{stop,{},GetTickCount64()+4000},true,port);
}
#endif
} // namespace sher::quick_http
