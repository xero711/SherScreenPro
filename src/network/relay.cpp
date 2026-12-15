#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#include <windows.h>
#include <winhttp.h>
#include "network/relay.h"
#include "core/priority.h"
#include <shared_mutex>
#include "signaling/lan.h"
#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <mutex>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace sher::net::relay {
namespace {
using namespace std::chrono_literals;
using Bytes=std::span<const std::uint8_t>;
constexpr DWORD ws_message_ms=45000,ws_send_ms=10000;
DWORD remaining(ULONGLONG end) noexcept {
    const auto at=GetTickCount64();
    return at>=end?0u:static_cast<DWORD>(std::min<ULONGLONG>(end-at,MAXDWORD-1));
}

void wipe(std::string& s) noexcept {if(!s.empty())SecureZeroMemory(s.data(),s.size());s.clear();}

// ---------------------------------------------------------------- host side
// Minimal RFC 6455 server endpoint on the loopback socket from the connector.
// Binary messages only, bounded size, no extensions or subprotocols.
class ServerChannel final : public Channel {
    SOCKET s_;
    bool winsock_{};
    std::mutex send_lock_;
    std::atomic<bool> aborted_{};
    bool wait_socket(bool write,ULONGLONG end) noexcept {
        while(!aborted_){
            const auto ms=remaining(end);
            if(!ms){error=WAIT_TIMEOUT;return false;}
            WSAPOLLFD p{s_,static_cast<SHORT>(write?POLLWRNORM:POLLRDNORM),0};
            const auto r=WSAPoll(&p,1,static_cast<INT>(std::min<DWORD>(ms,25)));
            if(r>0)return (p.revents&p.events)!=0&&!aborted_;
            if(r<0){error=static_cast<DWORD>(WSAGetLastError());return false;}
        }
        return false;
    }
    bool read_exact(std::uint8_t* p,std::size_t n,ULONGLONG end){
        while(n){
            if(aborted_||!remaining(end)){error=WAIT_TIMEOUT;where=31;return false;}
            const int k=recv(s_,reinterpret_cast<char*>(p),static_cast<int>(std::min<std::size_t>(n,65536)),0);
            if(k==SOCKET_ERROR&&WSAGetLastError()==WSAEWOULDBLOCK){
                if(wait_socket(false,end))continue;
                where=31;return false;
            }
            if(k<=0){error=k==0?0u:static_cast<std::uint32_t>(WSAGetLastError());where=31;return false;}
            p+=k;n-=static_cast<std::size_t>(k);
        }
        return true;
    }
    // A Pong owed to the tunnel. The receive thread never waits for the send
    // lock (a send can block while the path is congested); whoever holds or next
    // takes the lock writes it.
    std::mutex pong_lock_;                 // guards pong_ and pong_due_ together
    std::vector<std::uint8_t> pong_;
    bool pong_due_{};
    static std::vector<std::uint8_t> frame_of(std::uint8_t opcode,Bytes payload){
        std::vector<std::uint8_t> frame;
        frame.reserve(payload.size()+4);
        frame.push_back(static_cast<std::uint8_t>(0x80|opcode));
        if(payload.size()<126)frame.push_back(static_cast<std::uint8_t>(payload.size()));
        else {
            frame.push_back(126);
            frame.push_back(static_cast<std::uint8_t>(payload.size()>>8));
            frame.push_back(static_cast<std::uint8_t>(payload.size()&0xff));
        }
        frame.insert(frame.end(),payload.begin(),payload.end());
        return frame;
    }
    bool write_locked(const std::vector<std::uint8_t>& frame,ULONGLONG end){
        const char* p=reinterpret_cast<const char*>(frame.data());
        std::size_t left=frame.size();
        while(left){
            if(aborted_||!remaining(end)){error=WAIT_TIMEOUT;where=32;return false;}
            const int k=::send(s_,p,static_cast<int>(left),0);
            if(k==SOCKET_ERROR&&WSAGetLastError()==WSAEWOULDBLOCK){
                if(wait_socket(true,end))continue;
                where=32;return false;
            }
            if(k<=0){error=static_cast<std::uint32_t>(WSAGetLastError());where=32;return false;}
            p+=k;left-=static_cast<std::size_t>(k);
        }
        return true;
    }
    bool flush_pong_locked(ULONGLONG end){
        std::vector<std::uint8_t> body;
        {
            std::lock_guard g(pong_lock_);
            if(!pong_due_)return true;
            pong_due_=false;body.swap(pong_);
        }
        return write_locked(frame_of(0xA,body),end);
    }
    bool pong_owed(){std::lock_guard g(pong_lock_);return pong_due_;}
    // True when a small write cannot block (there is room in the send buffer).
    bool writable_now() noexcept {
        fd_set w;FD_ZERO(&w);FD_SET(s_,&w);
        timeval none{0,0};
        return select(0,nullptr,&w,nullptr,&none)==1;
    }
    // Send an owed Pong only if that cannot block: never wait for the send lock
    // or for room in a congested tunnel on the receive path (input, SACKs).
    bool try_pong() {
        if(!pong_owed())return true;
        std::unique_lock lock(send_lock_,std::try_to_lock);
        if(!lock.owns_lock()||aborted_||!writable_now())return true;   // a later frame carries it
        // The socket is nonblocking, and a race over the kernel send buffer
        // must not stall this inbound thread indefinitely.
        return flush_pong_locked(GetTickCount64()+50);
    }
    bool write_frame(std::uint8_t opcode,Bytes payload){
        if(payload.size()>0xffff)return false;
        const auto frame=frame_of(opcode,payload);
        const auto end=GetTickCount64()+ws_send_ms;
        {
            std::lock_guard lock(send_lock_);
            if(aborted_)return false;
            if(!(flush_pong_locked(end)&&write_locked(frame,end)&&flush_pong_locked(end)))return false;
        }
        return try_pong();   // a Pong queued while this frame was being written
    }
    bool queue_pong(Bytes body){
        {std::lock_guard g(pong_lock_);pong_.assign(body.begin(),body.end());pong_due_=true;}
        return try_pong();
    }
    bool stop() noexcept {abort();return false;}
public:
    explicit ServerChannel(SOCKET s):s_(s){
        WSADATA data{};
        winsock_=WSAStartup(MAKEWORD(2,2),&data)==0;
    }
    bool ready() noexcept {
        u_long nonblocking=1;
        const BOOL yes=TRUE;
        return winsock_&&ioctlsocket(s_,FIONBIO,&nonblocking)==0&&
               setsockopt(s_,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&yes),sizeof(yes))==0;
    }
    ~ServerChannel() override {
        abort();
        closesocket(s_);
        if(winsock_)WSACleanup();
    }
    void abort() noexcept override {
        if(!aborted_.exchange(true))shutdown(s_,SD_BOTH);
    }
    bool send(Bytes message) override {
        if(message.empty()||message.size()>max_message)return false;
        if(!write_frame(0x2,message))return stop();
        return true;
    }
    bool ping() override {
        if(!write_frame(0x9,Bytes{}))return stop();
        return true;
    }
    bool receive(std::vector<std::uint8_t>& out) override {
        out.clear();
        bool started=false;
        const auto end=GetTickCount64()+ws_message_ms;
        for(unsigned frames=0;frames<256&&!aborted_;++frames){
            std::uint8_t head[2]{};
            if(!read_exact(head,2,end))return stop();
            const bool fin=(head[0]&0x80)!=0;
            const std::uint8_t op=head[0]&0x0f;
            if(head[0]&0x70)return stop(); // no extensions were negotiated
            const bool masked=(head[1]&0x80)!=0;
            std::size_t len=head[1]&0x7f;
            if(len==127)return stop();
            if(len==126){
                std::uint8_t ext[2]{};
                if(!read_exact(ext,2,end))return stop();
                len=(std::size_t(ext[0])<<8)|ext[1];
                if(len<126)return stop();
            }
            std::uint8_t mask[4]{};
            if(masked&&!read_exact(mask,4,end))return stop();
            if(op>=0x8){
                if(!fin||len>125)return stop();
                std::uint8_t body[125]{};
                if(!read_exact(body,len,end))return stop();
                if(masked)for(std::size_t i=0;i<len;++i)body[i]^=mask[i&3];
                if(op==0x9){if(!queue_pong(Bytes(body,len)))return stop();continue;}
                if(op==0xA)continue;
                // Close: the link is ending either way; no reply that could block.
                return stop();
            }
            if(op==0x2){if(started)return stop();started=true;}
            else if(op!=0x0||!started)return stop(); // text or stray continuation
            if(out.size()+len>max_message)return stop();
            const auto base=out.size();
            out.resize(base+len);
            if(len&&!read_exact(out.data()+base,len,end))return stop();
            if(masked)for(std::size_t i=0;i<len;++i)out[base+i]^=mask[i&3];
            if(fin){
                if(out.empty())return stop();
                return true;
            }
        }
        return stop();
    }
};

// ---------------------------------------------------------------- guest side
// WinHTTP WebSocket in asynchronous mode: in synchronous mode a pending
// receive holds back sends on the same handle. All buffers handed to WinHTTP
// live in the shared context, which is freed only at HANDLE_CLOSING.
// A handle that another thread may close (abort, stop): every call on it runs
// under the shared lock, so it can never be closed (or its value reused) while
// a call is being made. The calls are asynchronous, so the lock is short.
struct Guarded {
    std::shared_mutex lock;
    HINTERNET h{};
    template<class F> auto with(F&& f){std::shared_lock g(lock);return f(h);}
    bool open(){std::shared_lock g(lock);return h!=nullptr;}
    void set(HINTERNET v){std::unique_lock g(lock);h=v;}
    ~Guarded(){close();}
    void close() noexcept {
        HINTERNET old{};
        {std::unique_lock g(lock);old=h;h=nullptr;}
        if(old)WinHttpCloseHandle(old);
    }
};
bool option(HINTERNET h,DWORD name,DWORD value) noexcept {
    return WinHttpSetOption(h,name,&value,sizeof(value))!=FALSE;
}
struct Event {
    HANDLE h{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    ~Event(){if(h)CloseHandle(h);}
    Event()=default;
    Event(const Event&)=delete;
    Event& operator=(const Event&)=delete;
};
struct WsState {
    Event step,read,write;
    std::atomic<DWORD> step_status{},step_error{},read_bytes{},read_type{},read_error{},write_error{};
    std::vector<std::uint8_t> rbuf=std::vector<std::uint8_t>(max_message);
    std::vector<std::uint8_t> sbuf;
    std::wstring headers;
    ~WsState(){
        if(!rbuf.empty())SecureZeroMemory(rbuf.data(),rbuf.size());
        if(!sbuf.empty())SecureZeroMemory(sbuf.data(),sbuf.size());
        if(!headers.empty())SecureZeroMemory(headers.data(),headers.size()*sizeof(wchar_t));
    }
};
using WsShared=std::shared_ptr<WsState>;
struct WsContext {WsShared state;bool upgraded;};
void CALLBACK notify(HINTERNET,DWORD_PTR raw,DWORD status,void* info,DWORD size) noexcept {
    auto* owner=reinterpret_cast<WsContext*>(raw);
    if(!owner)return;
    if(status==WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING){delete owner;return;}
    const auto ref=owner->state;
    if(!owner->upgraded){
        if(status!=WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE&&status!=WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE&&
           status!=WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)return;
        ref->step_error=status==WINHTTP_CALLBACK_STATUS_REQUEST_ERROR&&info&&size>=sizeof(WINHTTP_ASYNC_RESULT)?
            static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError:0u;
        ref->step_status=status;
        SetEvent(ref->step.h);
        return;
    }
    if(status==WINHTTP_CALLBACK_STATUS_READ_COMPLETE&&info&&size>=sizeof(WINHTTP_WEB_SOCKET_STATUS)){
        const auto* st=static_cast<const WINHTTP_WEB_SOCKET_STATUS*>(info);
        ref->read_bytes=st->dwBytesTransferred;
        ref->read_type=static_cast<DWORD>(st->eBufferType);
        ref->read_error=0;
        SetEvent(ref->read.h);
    }else if(status==WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE){
        ref->write_error=0;
        SetEvent(ref->write.h);
    }else if(status==WINHTTP_CALLBACK_STATUS_REQUEST_ERROR&&info&&size>=sizeof(WINHTTP_WEB_SOCKET_ASYNC_RESULT)){
        const auto* r=static_cast<const WINHTTP_WEB_SOCKET_ASYNC_RESULT*>(info);
        const DWORD code=r->AsyncResult.dwError?r->AsyncResult.dwError:ERROR_WINHTTP_OPERATION_CANCELLED;
        if(r->Operation==WINHTTP_WEB_SOCKET_RECEIVE_OPERATION){ref->read_error=code;SetEvent(ref->read.h);}
        else if(r->Operation==WINHTTP_WEB_SOCKET_SEND_OPERATION){ref->write_error=code;SetEvent(ref->write.h);}
        else{ref->read_error=code;ref->write_error=code;SetEvent(ref->read.h);SetEvent(ref->write.h);}
    }
}
constexpr DWORD callback_events=WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS|WINHTTP_CALLBACK_FLAG_HANDLES;
bool before_upgrade(DWORD e) noexcept {
    // No application request could have reached the invitation on these
    // failures. Don't repeat authentication failures or ambiguous partial I/O.
    return e==ERROR_WINHTTP_NAME_NOT_RESOLVED||e==ERROR_WINHTTP_CANNOT_CONNECT;
}

class ClientChannel final : public Channel {
public:
    HINTERNET session{},connection{};
    Guarded ws;
    WsShared state=std::make_shared<WsState>();
    std::mutex send_lock;
    std::atomic<bool> aborted{};
    DWORD request_flags=WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH;
    ~ClientChannel() override {
        abort();
        if(connection)WinHttpCloseHandle(connection);
        if(session)WinHttpCloseHandle(session);
    }
    void abort() noexcept override {
        aborted=true;
        ws.close(); // pending operations complete with REQUEST_ERROR, then HANDLE_CLOSING
        SetEvent(state->read.h);
        SetEvent(state->write.h);
    }
    bool wait(HANDLE event,DWORD ms){
        return WaitForSingleObject(event,ms)==WAIT_OBJECT_0&&!aborted;
    }
    bool send(Bytes message) override {
        if(message.empty()||message.size()>max_message)return false;
        std::lock_guard lock(send_lock);
        if(!ws.open()||aborted)return false;
        state->sbuf.assign(message.begin(),message.end());
        state->write_error=0;
        const DWORD rc=ws.with([&](HINTERNET h)->DWORD{
            if(!h)return ERROR_WINHTTP_OPERATION_CANCELLED;
            return WinHttpWebSocketSend(h,WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,state->sbuf.data(),
                                        static_cast<DWORD>(state->sbuf.size()));
        });
        if(rc!=NO_ERROR){error=rc;where=11;abort();return false;}
        if(!wait(state->write.h,ws_send_ms)){error=aborted?0:WAIT_TIMEOUT;where=12;abort();return false;}
        if(state->write_error){error=state->write_error;where=13;abort();return false;}
        return true;
    }
    bool receive(std::vector<std::uint8_t>& out) override {
        out.clear();
        std::size_t used=0;
        const auto end=GetTickCount64()+ws_message_ms;
        for(unsigned parts=0;parts<256;++parts){
            if(!ws.open()||aborted||used>=state->rbuf.size()||!remaining(end))break;
            state->read_error=0;
            const DWORD rc=ws.with([&](HINTERNET h)->DWORD{
                if(!h)return ERROR_WINHTTP_OPERATION_CANCELLED;
                return WinHttpWebSocketReceive(h,state->rbuf.data()+used,static_cast<DWORD>(state->rbuf.size()-used),
                                               nullptr,nullptr);
            });
            if(rc!=NO_ERROR){error=rc;where=21;break;}
            if(!wait(state->read.h,remaining(end))){error=aborted?0:WAIT_TIMEOUT;where=22;break;}
            if(state->read_error){error=state->read_error;where=23;break;}
            used+=state->read_bytes;
            const auto type=static_cast<WINHTTP_WEB_SOCKET_BUFFER_TYPE>(state->read_type.load());
            if(type==WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE)continue;
            if(type==WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE&&used&&used<=state->rbuf.size()){
                out.assign(state->rbuf.begin(),state->rbuf.begin()+static_cast<std::ptrdiff_t>(used));
                return true;
            }
            error=static_cast<std::uint32_t>(type);where=24;
            break; // close, text or empty
        }
        abort();
        return false;
    }
    // One upgrade attempt. 1 = connected, 0 = retry, -1 = refused.
    int open(const quick_http::Endpoint& ep,std::stop_token stop,ULONGLONG end,bool fixture=false){
        // A fresh context per attempt: late callbacks of a failed attempt keep
        // their own (old) state alive and can no longer signal this one.
        state=std::make_shared<WsState>();
        if(!state->step.h||!state->read.h||!state->write.h||stop.stop_requested()||!remaining(end))return -1;
        Guarded request;
        request.set(WinHttpOpenRequest(connection,L"GET",L"/v1/link",nullptr,WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,request_flags));
        if(!request.open())return 0;
        // Only the owning thread closes/acquires request handles. A cancelled
        // callback wakes the wait without racing WinHTTP or the context transfer.
        std::stop_callback cancel(stop,[&]{SetEvent(state->step.h);});
        auto owner=std::make_unique<WsContext>(WsContext{state,false});
        DWORD_PTR context=reinterpret_cast<DWORD_PTR>(owner.get());
        const bool configured=request.with([&](HINTERNET r){
            return r&&option(r,WINHTTP_OPTION_DISABLE_FEATURE,WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES|
                             WINHTTP_DISABLE_AUTHENTICATION)&&
                   option(r,WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE,16384)&&
                   WinHttpSetOption(r,WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET,nullptr,0)&&
                   WinHttpSetOption(r,WINHTTP_OPTION_CONTEXT_VALUE,&context,sizeof(context))&&
                   WinHttpSetStatusCallback(r,notify,callback_events,0)!=WINHTTP_INVALID_STATUS_CALLBACK;
        });
        if(!configured){
            request.close();
            return 0;
        }
        (void)owner.release(); // freed at the request's HANDLE_CLOSING
        auto& headers=state->headers; // survives WinHTTP's last callback on cancellation
        headers=L"Cache-Control: no-store\r\n";
        if(fixture)headers+=L"Host: sher-quick.invalid\r\n";
        headers+=L"Authorization: Bearer ";
        for(const char c:ep.path)headers.push_back(static_cast<wchar_t>(c));
        headers+=L"\r\n";
        const auto step=[&](DWORD expected){
            return !stop.stop_requested()&&remaining(end)&&wait(state->step.h,remaining(end))&&
                   !stop.stop_requested()&&remaining(end)&&state->step_status==expected;
        };
        if(stop.stop_requested()||!remaining(end))return -1;
        DWORD send_error{};
        if(!request.with([&](HINTERNET r){
               if(r&&WinHttpSendRequest(r,headers.c_str(),static_cast<DWORD>(headers.size()),
                                        WINHTTP_NO_REQUEST_DATA,0,0,context))return true;
               send_error=r?GetLastError():ERROR_WINHTTP_OPERATION_CANCELLED;
               return false;
           }))return before_upgrade(send_error)?0:-1;
        if(!step(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE))
            return !stop.stop_requested()&&remaining(end)&&before_upgrade(state->step_error)?0:-1;
        if(!request.with([](HINTERNET r){return r&&WinHttpReceiveResponse(r,nullptr);})||
           !step(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE))return -1;
        DWORD code{},n=sizeof(code);
        if(!request.with([&](HINTERNET r){
               return r&&WinHttpQueryHeaders(r,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                                             WINHTTP_HEADER_NAME_BY_INDEX,&code,&n,WINHTTP_NO_HEADER_INDEX);
           })||code!=101||stop.stop_requested()||!remaining(end))return -1;
        auto socket_owner=std::make_unique<WsContext>(WsContext{state,true});
        HINTERNET upgraded=request.with([&](HINTERNET r)->HINTERNET{
            return r?WinHttpWebSocketCompleteUpgrade(r,reinterpret_cast<DWORD_PTR>(socket_owner.get())):nullptr;
        });
        request.close();
        if(!upgraded)return -1;
        // Derived WinHTTP handles inherit the status callback. Both handle
        // contexts are typed, so their independent closing callbacks are safe.
        (void)socket_owner.release();
        ws.set(upgraded);
        if(stop.stop_requested()||!remaining(end)){abort();return -1;}
        return 1;
    }
};

// ---------------------------------------------------------------- helpers
bool owns_pair(std::uint16_t rtc,std::uint16_t bridge){
    // Both loopback endpoints must be this process's own UDP sockets on
    // 127.0.0.1 (never a wildcard bind, never another process).
    if(rtc<1024||bridge<1024||rtc==bridge)return false;
    DWORD n{};
    if(GetExtendedUdpTable(nullptr,&n,FALSE,AF_INET,UDP_TABLE_OWNER_PID,0)!=ERROR_INSUFFICIENT_BUFFER||
       !n||n>4*1024*1024)return false;
    std::vector<std::uint8_t> scratch(static_cast<std::size_t>(n)+4096);
    n=static_cast<DWORD>(scratch.size());
    if(GetExtendedUdpTable(scratch.data(),&n,FALSE,AF_INET,UDP_TABLE_OWNER_PID,0)!=NO_ERROR)return false;
    const auto* table=reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(scratch.data());
    unsigned peers{},bridges{};
    for(DWORD i=0;i<table->dwNumEntries;++i){
        const auto& row=table->table[i];
        const auto found=ntohs(static_cast<u_short>(row.dwLocalPort));
        if(found!=rtc&&found!=bridge)continue;
        if(row.dwLocalAddr==INADDR_ANY)return false;
        if(row.dwLocalAddr!=htonl(INADDR_LOOPBACK))continue;
        if(row.dwOwningPid!=GetCurrentProcessId())return false;
        if(found==rtc)++peers;else ++bridges;
    }
    return peers==1&&bridges==1;
}
unsigned word(Bytes b,std::size_t at) noexcept {return (unsigned(b[at])<<8)|b[at+1];}
}

std::unique_ptr<Channel> serve(std::uintptr_t upgraded){
    demand(upgraded!=~std::uintptr_t{}&&upgraded!=static_cast<std::uintptr_t>(INVALID_SOCKET),"relay link missing");
    const auto s=static_cast<SOCKET>(upgraded);
    std::unique_ptr<ServerChannel> c;
    try{c=std::make_unique<ServerChannel>(s);}catch(...){closesocket(s);throw;}
    demand(c->ready(),"relay socket setup"); // the destructor closes the socket
    return c;
}

namespace {
std::unique_ptr<Channel> dial_impl(const quick_http::Endpoint& ep,std::stop_token stop,
                                   unsigned budget_ms,std::uint16_t port,bool fixture,bool host_marker){
    if(!quick_http::valid(ep)||stop.stop_requested()||!budget_ms||budget_ms>12000||!port)return nullptr;
    auto c=std::make_unique<ClientChannel>();
    const auto end=GetTickCount64()+budget_ms;
    if(!fixture)c->session=WinHttpOpen(L"SherScreenPro/0.6",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
    if(!c->session)c->session=WinHttpOpen(L"SherScreenPro/0.6",WINHTTP_ACCESS_TYPE_NO_PROXY,
                                          WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
    if(!c->session||!WinHttpSetTimeouts(c->session,2500,3000,4000,45000))return nullptr;
    if(fixture)c->request_flags=WINHTTP_FLAG_REFRESH;
    constexpr DWORD tls12=WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    if(!option(c->session,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12|WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3))
#endif
    {
        if(!option(c->session,WINHTTP_OPTION_SECURE_PROTOCOLS,tls12))return nullptr;
    }
    const auto host=fixture?std::wstring(L"127.0.0.1"):std::wstring(ep.host.begin(),ep.host.end());
    c->connection=WinHttpConnect(c->session,host.c_str(),port,0);
    if(!c->connection)return nullptr;
    for(unsigned attempt=0;attempt<3&&!stop.stop_requested()&&remaining(end);++attempt){
        const int r=c->open(ep,stop,end,host_marker);
        if(r>0)return c;
        if(r<0||attempt==2)return nullptr;
        const auto retry_at=GetTickCount64()+250u*(attempt+1);
        while(!stop.stop_requested()&&remaining(end)&&remaining(retry_at))
            std::this_thread::sleep_for(15ms);
    }
    return nullptr;
}
}

std::unique_ptr<Channel> dial(const quick_http::Endpoint& ep,std::stop_token stop,unsigned budget_ms){
#ifdef SHER_QUICK_HTTP_TESTING
    // Test-only builds cannot dial a public Internet host.
    (void)ep;(void)stop;(void)budget_ms;
    return nullptr;
#else
    return dial_impl(ep,stop,budget_ms,INTERNET_DEFAULT_HTTPS_PORT,false,false);
#endif
}

#ifdef SHER_QUICK_HTTP_TESTING
std::unique_ptr<Channel> dial_loopback(const quick_http::Endpoint& ep,std::uint16_t port,
                                       std::stop_token stop,unsigned budget_ms){
    if(ep.host!="fixture.trycloudflare.com")return nullptr;
    return dial_impl(ep,stop,budget_ms,port,true,true);
}
#endif

#ifdef SHER_RELAY_PROBE
std::unique_ptr<Channel> dial_plain(std::uint16_t port,const std::string& bearer){
    return dial_impl({"probe.trycloudflare.com",bearer},{},10000,port,true,false);
}
#endif

namespace {
template<class Operation>
bool bounded_control(Channel& ch,std::stop_token stop,unsigned timeout_ms,Operation&& op){
    if(stop.stop_requested()||!timeout_ms){ch.abort();return false;}
    std::mutex lock;
    std::condition_variable_any done;
    bool finished=false,aborted=false,cancelled=false;
    const auto edge=now()+std::chrono::milliseconds(timeout_ms);
    std::jthread watchdog([&](std::stop_token own){
        std::stop_callback cancel(stop,[&]{
            {std::lock_guard g(lock);cancelled=true;}
            done.notify_all();
        });
        std::unique_lock g(lock);
        done.wait_until(g,own,edge,[&]{return finished||cancelled;});
        if(!finished&&!own.stop_requested()){
            aborted=true;
            g.unlock();
            ch.abort();
        }
    });
    const bool ok=op();
    {std::lock_guard g(lock);finished=true;}
    done.notify_all();
    watchdog.join();
    if(stop.stop_requested()||now()>=edge){ch.abort();return false;}
    return ok&&!aborted;
}
}

bool send_control(Channel& ch,std::uint8_t type,std::string_view body,std::stop_token stop,unsigned timeout_ms){
    if(type==datagram||type==flush||body.size()+1>max_message)return false;
    std::vector<std::uint8_t> msg;
    msg.reserve(body.size()+1);
    msg.push_back(type);
    msg.insert(msg.end(),body.begin(),body.end());
    const bool ok=bounded_control(ch,stop,timeout_ms,[&]{return ch.send(msg);});
    SecureZeroMemory(msg.data(),msg.size());
    return ok;
}

bool receive_control(Channel& ch,std::uint8_t& type,std::string& body,std::stop_token stop,unsigned timeout_ms){
    type=0;wipe(body);
    std::vector<std::uint8_t> msg;
    const bool ok=bounded_control(ch,stop,timeout_ms,[&]{
        for(unsigned skipped=0;skipped<64;++skipped){
            if(!ch.receive(msg))return false;
            if(msg.size()!=1||msg[0]!=flush)return true;
        }
        return false;
    });
    if(!ok||msg.empty()||msg[0]==datagram||msg[0]==flush){
        if(!msg.empty())SecureZeroMemory(msg.data(),msg.size());
        return false;
    }
    type=msg[0];
    body.assign(reinterpret_cast<const char*>(msg.data()+1),msg.size()-1);
    SecureZeroMemory(msg.data(),msg.size());
    return true;
}

std::uint16_t loopback_port(std::string_view sdp){
    demand(sdp.size()<=8192&&lan::description(sdp,loopback),"invalid relay description");
    constexpr std::string_view prefix="\r\nm=application ";
    const auto at=sdp.find(prefix);
    demand(at!=sdp.npos,"invalid relay description");
    auto rest=sdp.substr(at+prefix.size());
    rest=rest.substr(0,rest.find(' '));
    std::uint16_t port{};
    const auto [end,ec]=std::from_chars(rest.data(),rest.data()+rest.size(),port);
    demand(ec==std::errc{}&&end==rest.data()+rest.size()&&port>=1024,"invalid relay port");
    return port;
}

std::string repoint(std::string_view original,std::uint16_t next){
    std::string sdp(original);
    const auto before=std::to_string(loopback_port(sdp));
    const auto after=std::to_string(next);
    for(const std::string_view prefix:{std::string_view("m=application "),std::string_view(" 127.0.0.1 ")}){
        const auto pattern=std::string(prefix)+before+" ";
        const auto pos=sdp.find(pattern);
        demand(pos!=sdp.npos&&sdp.find(pattern,pos+1)==sdp.npos,"ambiguous relay port");
        sdp.replace(pos+prefix.size(),before.size(),after);
    }
    demand(loopback_port(sdp)==next,"relay port rewrite");
    return sdp;
}

bool plausible(Bytes d) noexcept {
    if(d.size()<4||d.size()>max_datagram)return false;
    if(d[0]<=3){ // STUN (ICE connectivity checks)
        return d.size()>=20&&d.size()%4==0&&word(d,2)+20u==d.size()&&
               word(d,4)==0x2112&&word(d,6)==0xA442;
    }
    // DTLS: complete DTLS 1.2-style records (content type 20-25, version 0xFEFx),
    // optionally followed by DTLS 1.3 unified-header ciphertext (first byte 32-63).
    for(unsigned records=0;!d.empty();++records){
        if(records>=32)return false;
        if(d[0]>=32&&d[0]<=63)return records>0||d.size()>=4;
        if(d.size()<13||d[0]<20||d[0]>25||d[1]!=0xfe)return false;
        const auto n=word(d,11);
        if(n>d.size()-13)return false;
        d=d.subspan(13+n);
    }
    return true;
}

Bridge::Bridge(std::unique_ptr<Channel> link):link_(std::move(link)),udp_(static_cast<std::uintptr_t>(INVALID_SOCKET)){
    demand(link_!=nullptr,"relay link missing");
    WSADATA data{};
    winsock_=WSAStartup(MAKEWORD(2,2),&data)==0;
    demand(winsock_,"Windows networking");
    // Overlapped: a non-overlapped socket serializes I/O across threads.
    const SOCKET s=WSASocketW(AF_INET,SOCK_DGRAM,IPPROTO_UDP,nullptr,0,WSA_FLAG_OVERLAPPED|WSA_FLAG_NO_HANDLE_INHERIT);
    if(s==INVALID_SOCKET){WSACleanup();winsock_=false;throw std::runtime_error("relay socket");}
    udp_=static_cast<std::uintptr_t>(s);
    try{setup();}catch(...){
        closesocket(s);
        if(readable_)WSACloseEvent(reinterpret_cast<WSAEVENT>(readable_));
        WSACleanup();
        throw;
    }
}
void Bridge::setup(){
    const auto s=static_cast<SOCKET>(udp_);
    const BOOL yes=TRUE,no=FALSE;
    DWORD returned{};
    const int buffer=192*1024; // small on purpose: overflow = loss, not seconds of lag
    sockaddr_in address{};
    address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int size=sizeof(address);
    demand(setsockopt(s,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&yes),sizeof(yes))==0&&
           ::bind(s,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0&&
           getsockname(s,reinterpret_cast<sockaddr*>(&address),&size)==0&&size==sizeof(address)&&
           address.sin_addr.s_addr==htonl(INADDR_LOOPBACK),"relay loopback bind");
    // A late ICMP "port unreachable" must not tear the bridge down.
    (void)WSAIoctl(s,SIO_UDP_CONNRESET,const_cast<BOOL*>(&no),sizeof(no),nullptr,0,&returned,nullptr,nullptr);
    (void)setsockopt(s,SOL_SOCKET,SO_RCVBUF,reinterpret_cast<const char*>(&buffer),sizeof(buffer));
    (void)setsockopt(s,SOL_SOCKET,SO_SNDBUF,reinterpret_cast<const char*>(&buffer),sizeof(buffer));
    // Never block inside a socket call (defense in depth with the overlapped flag):
    // WSAEventSelect makes the socket non-blocking and signals an event instead.
    readable_=reinterpret_cast<std::uintptr_t>(WSACreateEvent());
    demand(readable_&&reinterpret_cast<WSAEVENT>(readable_)!=WSA_INVALID_EVENT&&
           WSAEventSelect(s,reinterpret_cast<WSAEVENT>(readable_),FD_READ)==0,"relay socket mode");
    port_=ntohs(address.sin_port);
    demand(port_>=1024,"relay loopback port");
#ifdef SHER_RELAY_PROBE
    born_=micros();
#endif
}

Bridge::~Bridge(){
    shutdown();
    if(udp_!=static_cast<std::uintptr_t>(INVALID_SOCKET))closesocket(static_cast<SOCKET>(udp_));
    if(readable_)WSACloseEvent(reinterpret_cast<WSAEVENT>(readable_));
    link_.reset();
    keep_.reset(); // closes the tunnel last
    if(winsock_)WSACleanup();
}

void Bridge::shutdown() noexcept {
    std::lock_guard guard(lifecycle_);
    dead_=true;
    if(link_)link_->abort();
    out_.request_stop();
    if(readable_)WSASetEvent(reinterpret_cast<WSAEVENT>(readable_));
    if(out_.joinable())out_.join();
    if(in_.joinable())in_.join();
    keep_.reset(); // an observer may retain Bridge; its tunnel must not stay up
}

#ifdef SHER_RELAY_PROBE
void Bridge::note(char dir,std::span<const std::uint8_t> d){
    char line[160];
    const double t=double(micros()-born_)/1000.0;
    if(d.size()>=13&&d[0]>=20&&d[0]<=25){
        unsigned long long seq=0;for(int i=5;i<11;++i)seq=(seq<<8)|d[std::size_t(i)];
        std::snprintf(line,sizeof(line),"%9.2f %c dtls type %u epoch %u seq %llu len %zu",t,dir,d[0],word(d,3),seq,d.size());
    }else if(d.size()>=2&&d[0]<=3){
        std::snprintf(line,sizeof(line),"%9.2f %c stun 0x%04x len %zu",t,dir,word(d,0),d.size());
    }else std::snprintf(line,sizeof(line),"%9.2f %c other 0x%02x len %zu",t,dir,d.empty()?0:d[0],d.size());
    std::lock_guard g(trace_lock_);
    if(trace_.size()<4000)trace_.emplace_back(line);
}
std::string Bridge::trace() const {
    std::lock_guard g(trace_lock_);
    std::string out;
    for(const auto& l:trace_){out+=l;out+='\n';}
    return out;
}
#endif

void Bridge::pin(std::uint16_t rtc){
    demand(!rtc_&&!dead_&&rtc>=1024&&rtc!=port_&&owns_pair(rtc,port_),"invalid relay pin");
    sockaddr_in to{};
    to.sin_family=AF_INET;
    to.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    to.sin_port=htons(rtc);
    const auto s=static_cast<SOCKET>(udp_);
    demand(::connect(s,reinterpret_cast<const sockaddr*>(&to),sizeof(to))==0,"relay local connect");
    demand(owns_pair(rtc,port_),"relay socket ownership");
    rtc_=rtc;
}

void Bridge::expect_peer_observation(std::uint16_t value){
    demand(!started_&&!dead_&&!peer_observation_&&value>=1024,"invalid relay observation");
    peer_observation_=value;
}
bool Bridge::owns_local_pair() const {return !dead_&&rtc_&&owns_pair(rtc_,port_);}

void Bridge::start(){
    std::lock_guard guard(lifecycle_);
    demand(rtc_&&!dead_&&owns_local_pair()&&!started_.exchange(true),"relay bridge state");
    in_=std::jthread([this]{inbound();});
    out_=std::jthread([this](std::stop_token stop){outbound(stop);});
}

void Bridge::fail(int reason) noexcept {
    if(dead_.exchange(true))return;
    stats_.failure=reason;
    if(link_)link_->abort();
    try{if(broken)broken();}catch(...){}
}

void Bridge::outbound(std::stop_token stop){
    LatencyThread realtime;   // every relayed packet (video, input, pings) passes here
    // UDP from our own WebRTC socket -> WebSocket. While the TCP path is busy,
    // the kernel buffer fills and drops datagrams, which SCTP treats as loss.
    std::vector<std::uint8_t> frame(max_datagram+2);
    const auto s=static_cast<SOCKET>(udp_);
    const auto event=reinterpret_cast<WSAEVENT>(readable_);
    auto next_ownership_check=GetTickCount64()+2000;
    while(!stop.stop_requested()&&!dead_){
        const auto now=GetTickCount64();
        if(now>=next_ownership_check){
            // Verify ownership even during an idle/half-open session. No
            // network-provided address is ever inspected or connected to here.
            try{if(!owns_local_pair()){fail(7);return;}}
            catch(...){fail(7);return;}
            next_ownership_check=now+2000;
        }
        const DWORD wait=WSAWaitForMultipleEvents(1,&event,FALSE,100,FALSE);
        if(wait==WSA_WAIT_FAILED){fail(1);return;}
        if(wait==WSA_WAIT_TIMEOUT)continue;
        WSANETWORKEVENTS events{};
        if(WSAEnumNetworkEvents(s,event,&events)!=0){fail(2);return;} // also resets the event
        for(unsigned burst=0;burst<256&&!dead_;++burst){
            const int n=recv(s,reinterpret_cast<char*>(frame.data()+1),static_cast<int>(max_datagram+1),0);
            if(n==SOCKET_ERROR){
                const int e=WSAGetLastError();
                if(e==WSAEWOULDBLOCK)break;
                if(e==WSAECONNRESET||e==WSAEMSGSIZE){++stats_.dropped;continue;}
                fail(3);return;
            }
            if(n<=0)break;
            const Bytes packet(frame.data()+1,static_cast<std::size_t>(n));
            if(!plausible(packet)){++stats_.dropped;continue;}
            if(dead_||stop.stop_requested())return;
            frame[0]=datagram;
#ifdef SHER_RELAY_PROBE
            note('>',packet);
#endif
            if(!link_->send(Bytes(frame.data(),static_cast<std::size_t>(n)+1))){fail(4);return;}
            ++stats_.sent;stats_.bytes_out+=static_cast<std::uint64_t>(n);
        }
    }
}

void Bridge::inbound(){
    LatencyThread realtime;
    std::vector<std::uint8_t> msg;
    const auto s=static_cast<SOCKET>(udp_);
    while(!dead_){
        if(!link_->receive(msg)){fail(5);return;}
        if(dead_)return;
        if(msg.size()==1&&msg[0]==flush)continue;
        if(msg.size()<2||msg[0]!=datagram){fail(6);return;} // no control after the exchange
        const Bytes packet(msg.data()+1,msg.size()-1);
#ifdef SHER_RELAY_PROBE
        note('<',packet);
#endif
        if(!plausible(packet)){++stats_.dropped;continue;}
        if(dead_)return;
        if(::send(s,reinterpret_cast<const char*>(packet.data()),static_cast<int>(packet.size()),0)==SOCKET_ERROR){
            ++stats_.dropped;continue;
        }
        ++stats_.received;stats_.bytes_in+=packet.size();
    }
}
}
