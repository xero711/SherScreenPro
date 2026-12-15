#include "signaling/broker.h"
#include "signaling/wan_sdp.h"
#include "signaling/poll_http.h"
#include "core/common.h"
#include <winhttp.h>
#include <memory>
#include <atomic>
#include <thread>
#include <charconv>

namespace sher::net::broker {
namespace {
using namespace std::chrono_literals;
#ifndef SHER_BROKER_LOOPBACK_TEST
constexpr std::string_view base=SHER_BROKER_ORIGIN;
static_assert(base.empty()||legal_origin(base),"Invalid HTTPS broker origin");
constexpr uint64_t cutoff=SHER_BROKER_UNTIL;
constexpr bool localTest=false;
#else
// Different, test-only translation unit. The port cannot affect host selection.
constexpr std::string_view base{};
constexpr uint64_t cutoff=0;
constexpr bool localTest=true;
#endif
uint64_t allowance() noexcept {
    if(!cutoff)return UINT64_MAX;
    FILETIME file{};GetSystemTimeAsFileTime(&file);
    constexpr uint64_t epoch=11644473600000ull;
    const auto ms=((uint64_t(file.dwHighDateTime)<<32)|file.dwLowDateTime)/10000ull;
    const auto end=epoch+cutoff*1000ull;
    return ms<end?end-ms:0;
}
struct Lifetime {
    std::stop_token stop;
    uint64_t end{};
    bool stopped() const noexcept{return stop.stop_requested();}
    bool alive() const noexcept{return !stopped()&&millis()<end&&allowance()>0;}
};
void erase(std::string& s) noexcept{
    if(!s.empty())SecureZeroMemory(s.data(),s.size());
    s.clear();
}
struct Wipe {
    std::string& s;
    ~Wipe(){erase(s);}
};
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


enum class Action {Create,Claim,Answer,Poll,Delete,Release};
struct PollThrottled {unsigned delay_ms;};
void request(Action action,std::string_view payload,std::string_view bearer,std::string& out,const Lifetime& life){
    out.clear();
    demand(status()==Status::Active,"broker disabled");
    demand(life.alive(),"broker canceled");
    const bool post=action==Action::Create||action==Action::Claim||action==Action::Answer;
    const bool auth=action==Action::Poll||action==Action::Answer||action==Action::Delete||action==Action::Release;
    demand((auth?capability(bearer):bearer.empty())&&post==!payload.empty()&&payload.size()<=2048,"broker protocol");
    const auto method=post?L"POST":action==Action::Poll?L"GET":L"DELETE";
    const auto path=action==Action::Create?L"/v5/create":action==Action::Claim?L"/v5/offer":
        action==Action::Delete?L"/v5/room":action==Action::Release?L"/v5/lease":L"/v5/answer";
#ifdef SHER_BROKER_LOOPBACK_TEST
    const std::wstring host=L"127.0.0.1";
    char tmp[8]{};
    auto len=GetEnvironmentVariableA("SHER_LOOPBACK_BROKER_PORT",tmp,sizeof(tmp));
    demand(len>=4&&len<=5,"broker fixture port");
    INTERNET_PORT port{};
    auto parse=std::from_chars(tmp,tmp+len,port);
    demand(parse.ec==std::errc{}&&parse.ptr==tmp+len&&port>=1024,"broker fixture port");
    constexpr DWORD flags=WINHTTP_FLAG_REFRESH;
#else
    const auto name=base.substr(8);
    const std::wstring host(name.begin(),name.end());
    constexpr INTERNET_PORT port=INTERNET_DEFAULT_HTTPS_PORT;
    constexpr DWORD flags=WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH;
#endif
    HINTERNET hSession=nullptr;
#ifndef SHER_BROKER_LOOPBACK_TEST
    hSession=WinHttpOpen(L"SherScreenPro/0.6.3",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
      WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
#endif
    if(!hSession) {
        hSession=WinHttpOpen(L"SherScreenPro/0.6.3",WINHTTP_ACCESS_TYPE_NO_PROXY,
          WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
    }
    Internet session(hSession);
    if(!session.h||!WinHttpSetTimeouts(session.h,4000,5000,5000,8000))throw std::runtime_error("broker offline");
    constexpr DWORD tls12=WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    if(!option(session.h,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12|WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3))
#endif
    {
        if(!option(session.h,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12))throw std::runtime_error("broker offline");
    }
    Internet conn(WinHttpConnect(session.h,host.c_str(),port,0));
    if(!conn.h)throw std::runtime_error("broker offline");
    Internet req(WinHttpOpenRequest(conn.h,method,path,nullptr,
        WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,flags));
    if(!req.h||!option(req.h,WINHTTP_OPTION_DISABLE_FEATURE,WINHTTP_DISABLE_REDIRECTS|
      WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION)||
      !option(req.h,WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE,16384))throw std::runtime_error("broker offline");

    auto io=std::make_shared<Transfer>();
    if(!io->event)throw std::runtime_error("broker offline");
    io->body.assign(payload);
    io->headers=L"Accept: text/plain\r\nAccept-Encoding: identity\r\nCache-Control: no-store\r\n";
    if(post)io->headers+=L"Content-Type: text/plain\r\nContent-Length: "+std::to_wstring(payload.size())+L"\r\n";
    if(auth){
        io->headers+=L"Authorization: Bearer ";
        io->headers.reserve(io->headers.size()+bearer.size()+2);
        for(char c:bearer)io->headers.push_back(static_cast<wchar_t>(c));
        io->headers+=L"\r\n";
    }
    auto owner=std::make_unique<Context>(io);
    DWORD_PTR ctx=reinterpret_cast<DWORD_PTR>(owner.get());
    if(!WinHttpSetOption(req.h,WINHTTP_OPTION_CONTEXT_VALUE,&ctx,sizeof(ctx)))throw std::runtime_error("broker offline");
    constexpr DWORD events=WINHTTP_CALLBACK_FLAG_HANDLES|WINHTTP_CALLBACK_FLAG_REQUEST_ERROR|
        WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE|WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE|
        WINHTTP_CALLBACK_FLAG_READ_COMPLETE;
    if(WinHttpSetStatusCallback(req.h,notify,events,0)==WINHTTP_INVALID_STATUS_CALLBACK)throw std::runtime_error("broker offline");
    (void)owner.release();
    auto interrupted=[&](){throw std::runtime_error(life.stopped()?"broker canceled":"broker offline");};
    const auto bytes=static_cast<DWORD>(payload.size());
    if(!life.alive()||!WinHttpSendRequest(req.h,io->headers.c_str(),static_cast<DWORD>(io->headers.size()),
        bytes?io->body.data():WINHTTP_NO_REQUEST_DATA,bytes,bytes,ctx)||
        !io->completed(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE,life)||
        !life.alive()||!WinHttpReceiveResponse(req.h,nullptr)||
        !io->completed(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE,life))interrupted();
    DWORD code{},n=sizeof(code);
    if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
       WINHTTP_HEADER_NAME_BY_INDEX,&code,&n,WINHTTP_NO_HEADER_INDEX))interrupted();
    if(!life.alive())interrupted();
    if(code==429&&action==Action::Poll)throw PollThrottled{poll_retry_after(req.h)};
    if(code==429)throw std::runtime_error("broker throttled");
    if(code==404||code==409||code==410)throw std::runtime_error(action==Action::Claim?"broker missing":"broker expired");
    if(code==401||code==403||code>=500)throw std::runtime_error("broker offline");
    if(code==204&&(action==Action::Answer||action==Action::Poll||action==Action::Delete||action==Action::Release))return;
    demand((action==Action::Create&&code==201)||((action==Action::Claim||action==Action::Poll)&&code==200),
        "broker protocol");
    wchar_t type[128]{};n=sizeof(type);
    demand(WinHttpQueryHeaders(req.h,WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,type,&n,WINHTTP_NO_HEADER_INDEX)!=FALSE,
        "broker protocol");
    const std::wstring_view ct=type;
    demand(ct==L"text/plain"||ct==L"text/plain; charset=us-ascii"||ct==L"text/plain; charset=utf-8","broker protocol");
    const size_t limit=action==Action::Create?48u:action==Action::Claim?2092u:2048u;
    out.reserve(limit);
    for(;;){
        if(!life.alive()||!WinHttpReadData(req.h,io->buffer.data(),static_cast<DWORD>(io->buffer.size()),nullptr)||
            !io->completed(WINHTTP_CALLBACK_STATUS_READ_COMPLETE,life))interrupted();
        const auto got=io->received.load();
        if(!got)break;
        demand(got<=io->buffer.size()&&got<=limit-out.size(),"broker protocol");
        out.append(io->buffer.data(),got);
    }
    demand(!out.empty()&&life.alive(),"broker protocol");
}
}
Status status() noexcept{
    if constexpr(!localTest&&base.empty())return Status::Unconfigured;
    else return allowance()?Status::Active:Status::Expired;
}
bool fixture() noexcept{return localTest;}
std::string_view origin() noexcept{return base;}
Room::~Room(){(void)close();}
void Room::accepted_locally() noexcept {erase(guest_);}
bool Room::close() noexcept{
    bool ok=true;
    if(!host_.empty()&&status()==Status::Active){
        try{
            std::string unused;
            request(Action::Delete,{},host_,unused,{{},millis()+1400});
        }catch(...){ok=false;}
    }
    if(!guest_.empty()&&remaining_ms()&&status()==Status::Active) {
        // Best effort only: old v5 Workers do not expose DELETE /lease.
        // If POST /answer was committed but its response was lost, the
        // conditional release cannot turn a consumed room back into an offer.
        try {
            std::string unused;
            request(Action::Release,{},guest_,unused,{{},std::min(expires_,millis()+850)});
        }catch(...){ok=false;}
    }
    erase(host_);erase(guest_);expires_=0;
    return ok;
}
std::string Room::create(std::string_view offer,std::stop_token stop){
    demand(!expires_&&wan::description(offer,true,localTest),"broker offer");
    const auto begin=millis();
    std::string body;Wipe wipe{body};
    request(Action::Create,offer,{},body,{stop,begin+10000});
    const std::string_view view=body;
    demand(view.size()==48&&view[4]==' '&&digits(view.substr(0,4))&&capability(view.substr(5)),"broker protocol");
    host_.assign(view.substr(5));
    expires_=begin+120000;
    return body.substr(0,4);
}
unsigned Room::remaining_ms()const noexcept{
    const auto t=millis();
    return t<expires_?unsigned(std::min(expires_-t,allowance())):0;
}
std::string Room::wait(std::stop_token stop){
    demand(!host_.empty(),"broker role");
    std::string body;
    unsigned transient_errors{};
    PollRetry retry;
    const auto cadenceSeed=micros()^GetCurrentProcessId();
    unsigned interval=PollRetry::first_ms;
    while(remaining_ms()>0&&!stop.stop_requested()){
        const auto wake=std::min(expires_,millis()+std::min(remaining_ms(),interval));
        while(!stop.stop_requested()&&millis()<wake&&allowance())std::this_thread::sleep_for(20ms);
        if(!remaining_ms()||stop.stop_requested())break;
        interval=PollRetry::normal(remaining_ms(),cadenceSeed);
        try{
            request(Action::Poll,{},host_,body,{stop,std::min(expires_,millis()+8000)});
            transient_errors=0;
            retry.delivered();
        }catch(const PollThrottled& limited){
            interval=retry.throttle(remaining_ms(),limited.delay_ms,millis()^GetCurrentProcessId());
            if(!interval)throw std::runtime_error("broker throttled");
            continue;
        }catch(const std::runtime_error& e){
            if(std::string_view(e.what())!="broker offline"||++transient_errors>3)throw;
            continue;
        }
        if(body.empty())continue;
        demand(wan::description(body,false,localTest)&&remaining_ms(),"broker answer");
        return body;
    }
    throw std::runtime_error(stop.stop_requested()?"broker canceled":"broker expired");
}
std::string Room::claim(std::string_view pin,std::stop_token stop){
    demand(!expires_&&digits(pin),"broker code");
    const auto begin=millis();
    std::string body;Wipe wipe{body};
    request(Action::Claim,pin,{},body,{stop,begin+10000});
    const std::string_view view=body;
    demand(view.size()>44&&view[43]=='\n'&&capability(view.substr(0,43)),"broker protocol");
    guest_.assign(view.substr(0,43));
    expires_=begin+45000;
    demand(wan::description(view.substr(44),true,localTest),"broker protocol");
    return body.substr(44);
}
void Room::submit(std::string_view answer,std::stop_token stop){
    demand(!guest_.empty()&&wan::description(answer,false,localTest)&&remaining_ms(),"broker answer");
    std::string unused;
    request(Action::Answer,answer,guest_,unused,{stop,std::min(expires_,millis()+9000)});
    erase(guest_);
}
} // namespace sher::net::broker
