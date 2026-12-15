#include <winsock2.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include "security/channel.h"
#include "security/random.h"
#include <limits>
namespace sher::security {
namespace {
constexpr unsigned char alpn[]="\x0a" "sher-lan/2";
constexpr unsigned alpnSize=sizeof(alpn)-1;
int select_alpn(SSL*,const unsigned char** out,unsigned char* size,
                const unsigned char* in,unsigned int len,void*)noexcept{
    if(len!=alpnSize||memcmp(in,alpn,alpnSize))return SSL_TLSEXT_ERR_ALERT_FATAL;
    *out=alpn+1;
    *size=alpn[0];
    return SSL_TLSEXT_ERR_OK;
}
void configure_cert(SSL_CTX* ctx){
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr,nullptr,"EC","prime256v1"),EVP_PKEY_free);
    std::unique_ptr<X509,decltype(&X509_free)> crt(X509_new(),X509_free);
    auto* x=crt.get();
    demand(key&&x&&X509_set_version(x,2)&&X509_set_pubkey(x,key.get())&&
           ASN1_INTEGER_set_uint64(X509_get_serialNumber(x),session_id())&&
           X509_gmtime_adj(X509_getm_notBefore(x),-60)&&
           X509_gmtime_adj(X509_getm_notAfter(x),300),"ephemeral pairing certificate");
    auto* subject=X509_get_subject_name(x);
    demand(subject&&X509_NAME_add_entry_by_txt(subject,"CN",MBSTRING_ASC,
           reinterpret_cast<const unsigned char*>("SherScreenPro LAN"),-1,-1,0)&&
           X509_set_issuer_name(x,subject)&&X509_sign(x,key.get(),EVP_sha256())>0&&
           SSL_CTX_use_certificate(ctx,x)==1&&SSL_CTX_use_PrivateKey(ctx,key.get())==1&&
           SSL_CTX_check_private_key(ctx)==1,"ephemeral TLS identity");
}
}
struct PairingChannel::Impl {
    std::unique_ptr<SSL_CTX,decltype(&SSL_CTX_free)> ctx{nullptr,SSL_CTX_free};
    std::unique_ptr<SSL,decltype(&SSL_free)> ssl{nullptr,SSL_free};
    SOCKET fd{};
    std::stop_token stop;
    Impl(uintptr_t socket,bool server,std::stop_token stopping,Clock::time_point until):fd(socket),stop(stopping){
        demand(socket<=uintptr_t(INT_MAX)&&OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG,nullptr)==1,"TLS initialization");
        ctx.reset(SSL_CTX_new(server?TLS_server_method():TLS_client_method()));
        demand(ctx&&SSL_CTX_set_min_proto_version(ctx.get(),TLS1_3_VERSION)==1&&
               SSL_CTX_set_max_proto_version(ctx.get(),TLS1_3_VERSION)==1&&
               SSL_CTX_set_max_early_data(ctx.get(),0)==1&&
               SSL_CTX_set_recv_max_early_data(ctx.get(),0)==1,"TLS version");
        SSL_CTX_set_session_cache_mode(ctx.get(),SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(ctx.get(),SSL_OP_NO_TICKET|SSL_OP_NO_RENEGOTIATION|SSL_OP_NO_COMPRESSION);
        if(server){
            demand(SSL_CTX_set_num_tickets(ctx.get(),0)==1,"TLS ticket policy");
            SSL_CTX_set_alpn_select_cb(ctx.get(),select_alpn,nullptr);
            configure_cert(ctx.get());
        }
        ssl.reset(SSL_new(ctx.get()));
        auto* handle=ssl.get();
        demand(handle&&SSL_set_fd(handle,int(fd))==1,"TLS socket");
        if(server)SSL_set_accept_state(handle);
        else{
            demand(SSL_set_alpn_protos(handle,alpn,alpnSize)==0,"TLS ALPN");
            SSL_set_connect_state(handle);
        }
        perform([&](){return SSL_do_handshake(handle);},until);
        const unsigned char* negotiated{};unsigned int length{};
        SSL_get0_alpn_selected(handle,&negotiated,&length);
        demand(SSL_version(handle)==TLS1_3_VERSION&&!SSL_session_reused(handle)&&
               SSL_get_early_data_status(handle)==SSL_EARLY_DATA_NOT_SENT&&
               negotiated&&length==alpn[0]&&!memcmp(negotiated,alpn+1,length)&&
               (server||SSL_get0_peer_certificate(handle)!=nullptr),"TLS identity policy");
    }
    template<class F> void perform(F op,Clock::time_point until){
        while(!stop.stop_requested()&&now()<until){
            ERR_clear_error();
            const int rc=op();
            if(rc==1)return;
            const int err=SSL_get_error(ssl.get(),rc);
            demand(err==SSL_ERROR_WANT_READ||err==SSL_ERROR_WANT_WRITE,"TLS pairing ended");
            WSAPOLLFD item{fd,short(err==SSL_ERROR_WANT_READ?POLLRDNORM:POLLWRNORM),0};
            demand(WSAPoll(&item,1,40)>=0&&!(item.revents&(POLLERR|POLLNVAL)),"TLS connection closed");
        }
        throw std::runtime_error("pairing expired");
    }
    void transfer(void* buf,size_t n,bool writing,Clock::time_point until){
        auto* bytes=static_cast<unsigned char*>(buf);
        while(n){
            size_t done{};
            perform([&](){return writing?SSL_write_ex(ssl.get(),bytes,n,&done):SSL_read_ex(ssl.get(),bytes,n,&done);},until);
            demand(done>0&&done<=n,"invalid TLS record");
            bytes+=done;n-=done;
        }
    }
};
PairingChannel::PairingChannel(uintptr_t fd,bool server,std::stop_token stop,Clock::time_point until)
    :p_(std::make_unique<Impl>(fd,server,stop,until)){}
PairingChannel::~PairingChannel(){
    if(p_&&p_->ssl&&SSL_is_init_finished(p_->ssl.get()))(void)SSL_shutdown(p_->ssl.get());
}
std::wstring PairingChannel::comparison()const{
    // RFC 9266 §2: empty context, label excluding NUL, exactly 32 bytes.
    // Public manual comparison prefix only. Not a password, encryption key or MAC.
    constexpr char label[]="EXPORTER-Channel-Binding";
    std::array<unsigned char,32> binding{};
    constexpr unsigned char empty{};
    demand(SSL_export_keying_material(p_->ssl.get(),binding.data(),binding.size(),
        label,sizeof(label)-1,&empty,0,1)==1,"TLS channel binding");
    constexpr wchar_t hex[]=L"0123456789ABCDEF";
    std::wstring out;
    for(size_t i=0;i<8;++i){
        if(i&&i%2==0)out+=L'-';
        out+=hex[binding[i]>>4];out+=hex[binding[i]&15];
    }
    SecureZeroMemory(binding.data(),binding.size());return out;
}
bool PairingChannel::readable(unsigned ms)const{
    if(SSL_pending(p_->ssl.get())>0)return true;
    WSAPOLLFD item{p_->fd,POLLRDNORM,0};
    const int rc=WSAPoll(&item,1,int(ms));
    demand(rc>=0&&!(item.revents&(POLLERR|POLLNVAL))&&
           (!(item.revents&POLLHUP)||(item.revents&POLLRDNORM)),"TLS pairing ended");
    return rc>0;
}
void PairingChannel::send(std::string_view data,Clock::time_point until){
    demand(!data.empty()&&data.size()<=35000,"pairing record bounds");
    std::string message(4,'\0');
    const auto n=htonl(static_cast<u_long>(data.size()));
    memcpy(message.data(),&n,4);message.append(data);
    p_->transfer(message.data(),message.size(),true,until);
}
std::string PairingChannel::read(size_t limit,Clock::time_point until){
    uint32_t n{};p_->transfer(&n,4,false,until);
    n=ntohl(n);demand(n&&n<=limit&&n<=35000,"unexpected pairing record");
    std::string msg(n,'\0');
    p_->transfer(msg.data(),msg.size(),false,until);
    return msg;
}
}
