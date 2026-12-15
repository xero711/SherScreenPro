#include "app/update.h"
#include "app/update_key.h"
#include <fstream>
#include <bcrypt.h>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace sher::update;
#define CHECK(x) do{if(!(x)){std::cerr<<"FAIL line "<<__LINE__<<": "<<#x<<"\n";std::exit(1);}}while(false)

static std::string hex(const unsigned char* p,size_t n){
    std::string out;const char* s="0123456789abcdef";
    for(size_t i=0;i<n;i++){out.push_back(s[p[i]>>4]);out.push_back(s[p[i]&15]);}
    return out;
}
static std::pair<std::string,std::string> sign(std::string text){
    BCRYPT_ALG_HANDLE ecc{},sha{};
    BCRYPT_KEY_HANDLE key{};
    CHECK(BCryptOpenAlgorithmProvider(&ecc,BCRYPT_ECDSA_P256_ALGORITHM,nullptr,0)==0);
    CHECK(BCryptOpenAlgorithmProvider(&sha,BCRYPT_SHA256_ALGORITHM,nullptr,0)==0);
    CHECK(BCryptGenerateKeyPair(ecc,&key,256,0)==0 && BCryptFinalizeKeyPair(key,0)==0);
    std::array<unsigned char,72> pub{};std::array<unsigned char,64> sig{};Digest h{}; ULONG n{};
    CHECK(BCryptHash(sha,nullptr,0,reinterpret_cast<PUCHAR>(text.data()),static_cast<ULONG>(text.size()),
                     h.data(),static_cast<ULONG>(h.size()))==0);
    CHECK(BCryptSignHash(key,nullptr,h.data(),static_cast<ULONG>(h.size()),sig.data(),static_cast<ULONG>(sig.size()),&n,0)==0 && n==sig.size());
    CHECK(BCryptExportKey(key,nullptr,BCRYPT_ECCPUBLIC_BLOB,pub.data(),static_cast<ULONG>(pub.size()),&n,0)==0 && n==pub.size());
    BCryptDestroyKey(key);BCryptCloseAlgorithmProvider(ecc,0);BCryptCloseAlgorithmProvider(sha,0);
    return {text+"sig "+hex(sig.data(),sig.size())+"\n",hex(pub.data(),pub.size())};
}
int main(int argc,char** argv){
    if(argc==5 && std::string_view(argv[1])=="--package"){
        std::ifstream file(argv[2],std::ios::binary);
        std::array<char,513> manifest{};
        file.read(manifest.data(),manifest.size());
        CHECK(file.eof() && file.gcount()>0 && file.gcount()<=512);
        const auto r=verify(std::string_view(manifest.data(),static_cast<size_t>(file.gcount())),public_key_hex);
        CHECK(r && r->version==current);
        CHECK(verify_package(argv[3],r->setup));
        CHECK(verify_package(argv[4],r->zip));
        CHECK(!verify_package(argv[3],r->zip) && !verify_package(argv[4],r->setup));
        std::cout<<"PASS production public key and both exact package digests\n";
        return 0;
    }
    if(argc==2 && std::string_view(argv[1])=="--github"){
        const auto r=check();
        std::cout<<"GitHub check status "<<int(r.status)<<'\n';
        return r.status==Status::NoManifest || r.status==Status::Current || r.status==Status::Available ?0:1;
    }
    CHECK(version("1.0.6")==current);
    CHECK(*version("1.0.10")>*version("1.0.6"));
    CHECK(*version("2.0.0")>*version("1.65535.65535"));
    for(const auto* v:{"v1.0.6","01.0.6","1.0.-6","1. 0.6","1.0.6-beta","1.0","1.0.6.0","1.0.65536","1.0.6\n","","1..6","1.0.6/","1.0.99999999999999"}){CHECK(!version(v));}
    const auto text="SherScreenPro-update-v1\nversion 1.0.7\nsetup 5000 "+std::string(64,'a')+"\nzip 3000 "+std::string(64,'b')+"\n";
    const auto [signed_text,pub]=sign(text);
    const auto rel=verify(signed_text,pub);
    CHECK(rel && rel->version>current && rel->label==L"1.0.7" && rel->setup.size==5000 && rel->zip.sha[5]==0xbb);
    const auto [older,oldpub]=sign("SherScreenPro-update-v1\nversion 1.0.5\n"+text.substr(text.find("setup ")));
    CHECK(verify(older,oldpub)->version<current);
    const auto [invalid,badpub]=sign("SherScreenPro-update-v1\nversion 1.0.7\nsetup 999999999 "+std::string(64,'a')+"\nzip 3000 "+std::string(64,'b')+"\n");
    CHECK(!verify(invalid,badpub));
    CHECK(!verify(signed_text,std::string(144,'0')));
    CHECK(!verify(signed_text+"extra\n",pub));
    CHECK(!verify(signed_text.substr(0,signed_text.size()-1),pub));
    CHECK(!verify(signed_text+"sig "+std::string(128,'0')+"\n",pub));
    for(size_t i=0;i<signed_text.size();++i){
        auto bad=signed_text; bad[i]=(bad[i]=='a'?'b':'a');CHECK(!verify(bad,pub));
    }
    const std::wstring from=L"https://github.com/xero711/SherScreenPro/releases/latest/download/SherScreenPro-update-v1.txt";
    const std::wstring next=L"https://github.com/xero711/SherScreenPro/releases/download/v1.0.7/SherScreenPro-update-v1.txt";
    const std::wstring cdn=L"https://release-assets.githubusercontent.com/github-production-release-asset/1/2?x=3";
    CHECK(redirect_allowed(from,next));
    CHECK(redirect_allowed(next,cdn));
    CHECK(!redirect_allowed(cdn,next));
    for(auto bad:{L"http://github.com/xero711/SherScreenPro/releases/download/v1.0.7/SherScreenPro-update-v1.txt",
       L"https://github.com@evil.test/xero711/SherScreenPro/releases/download/v1.0.7/SherScreenPro-update-v1.txt",
       L"https://github.com:443/xero711/SherScreenPro/releases/download/v1.0.7/SherScreenPro-update-v1.txt",
       L"https://github.com/other/SherScreenPro/releases/download/v1.0.7/SherScreenPro-update-v1.txt",
       L"https://github.com/xero711/SherScreenPro/releases/../download/v1.0.7/SherScreenPro-update-v1.txt",
       L"https://github.com/xero711/SherScreenPro/releases/download/v1.0.7/%2e%2e/SherScreenPro-update-v1.txt",
       L"https://release-assets.githubusercontent.com.evil.test/github-production-release-asset/1/2",
       L"https://release-assets.githubusercontent.com/unrelated/1/2",L"file:///C:/test.exe"}){
        CHECK(!redirect_allowed(from,bad));
    }
    Result bad_launch;bad_launch.status=Status::Downloaded;bad_launch.release=*rel;
    bad_launch.path=L"C:\\never\\unexpected.exe";CHECK(!run_installer(nullptr,bad_launch));
    CHECK(!show_zip(nullptr,bad_launch));
    CHECK(download(*verify(older,oldpub),false).status==Status::Failed);
    std::cout<<"PASS signed update parser, tampering, redirect policy, launch rejection, version policy\n";
}
