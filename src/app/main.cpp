#include "app/api.h"
#include "app/acceptance.h"
#include "capture/device.h"
#include "signaling/rendezvous.h"
#include <shellapi.h>
#include <sstream>
#include <string_view>
namespace {
bool report(const std::string& data,LPCWSTR path){
    HANDLE h=path?CreateFileW(path,GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr):GetStdHandle(STD_OUTPUT_HANDLE);
    if(!h||h==INVALID_HANDLE_VALUE)return path==nullptr;
    DWORD wrote{};auto ok=WriteFile(h,data.data(),DWORD(data.size()),&wrote,nullptr)&&wrote==data.size();
    if(path)CloseHandle(h);return ok||!path;
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32|LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc{};LPWSTR* args=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(!args)return 3;
    const bool requireGpu=argc>1&&std::wstring_view(args[1])==L"--gpu-test";
    const bool benchmark=(argc>1&&std::wstring_view(args[1])==L"--benchmark")||
        (requireGpu&&argc>2&&(std::wstring_view(args[2])==L"--seconds"||std::wstring_view(args[2])==L"--fps"));
    bool selfTest=benchmark||requireGpu||(argc>1&&std::wstring_view(args[1])==L"--self-test");
    int index=2;unsigned seconds=10,fps=60,height=1440;int mode=-1;
    if(benchmark&&argc>=4&&std::wstring_view(args[2])==L"--seconds"){
        const auto v=std::wstring_view(args[3]);
        if(v.empty()||v.size()>4||v.find_first_not_of(L"0123456789")!=v.npos){LocalFree(args);return 2;}
        seconds=unsigned(wcstoul(args[3],nullptr,10));index=4;
        if(seconds<10||seconds>1800){LocalFree(args);return 2;}
    }
    if(benchmark){
        bool seenFps=false,seenHeight=false,seenMode=false;
        for(;index+1<argc;index+=2){
            const std::wstring_view flag(args[index]),value(args[index+1]);
            if(flag==L"--fps"&&!seenFps&&(value==L"60"||value==L"120")){seenFps=true;fps=value==L"120"?120u:60u;}
            else if(flag==L"--height"&&!seenHeight&&(value==L"720"||value==L"1080"||value==L"1440")){seenHeight=true;height=value==L"720"?720u:value==L"1080"?1080u:1440u;}
            else if(flag==L"--mode"&&!seenMode){
                seenMode=true;
                if(value==L"quality")mode=int(sher::VideoMode::Quality);
                else if(value==L"balanced")mode=int(sher::VideoMode::Balanced);
                else if(value==L"lowest-latency")mode=int(sher::VideoMode::LowLatency);
                else if(value==L"low-bandwidth")mode=int(sher::VideoMode::LowBandwidth);
                else {LocalFree(args);return 2;}
            }else break;
        }
    }
    if((argc>1&&!selfTest)||(selfTest&&argc!=index&&(argc!=index+2||std::wstring_view(args[index])!=L"--report"))){LocalFree(args);return 2;}
    std::ostringstream output;
    int exitCode=1;
    const auto hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    if(SUCCEEDED(hr)){
        try{
            sher::net::NetworkRuntime sockets;
            if(selfTest)exitCode=sher::ControlledTest::run(output,benchmark,seconds,requireGpu,fps,height,mode)?0:1;
            else {
                sher::Engine engine;
                exitCode=sher::run_ui(instance,show,engine);
            }
            sher::net::cleanup();
        }catch(const std::exception& e){
            if(selfTest)output<<"FAIL: "<<e.what()<<'\n';
            else MessageBoxW(nullptr,L"初期化できません。Windows のメディア機能をご確認ください。\nStartup failed. Check Media Foundation availability.",L"SherScreen Pro",MB_ICONERROR);
        }catch(...){if(selfTest)output<<"FAIL: native initialization\n";}
        CoUninitialize();
    }
    if(selfTest&&!report(output.str(),argc==index+2?args[index+1]:nullptr))exitCode=4;
    LocalFree(args);return exitCode;
}

