#pragma once
#include "encoder/codec.h"
#include <codecapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
namespace sher::media {
using Sample=ComPtr<IMFSample>;
using Buffer=ComPtr<IMFMediaBuffer>;
using Type=ComPtr<IMFMediaType>;
struct Locked {
    IMFMediaBuffer* buffer;
    BYTE* data{}; DWORD capacity{},length{};
    explicit Locked(IMFMediaBuffer* b):buffer(b){check(b->Lock(&data,&capacity,&length),"lock MF buffer");}
    ~Locked(){buffer->Unlock();}
    Locked(const Locked&)=delete;
    Locked& operator=(const Locked&)=delete;
};
inline Sample alloc_sample(DWORD bytes,DWORD alignment=0) {
    demand(bytes<=64u*1024*1024,"invalid sample size");
    Buffer b;Sample s;
    check(MFCreateSample(&s),"MF sample");check(MFCreateAlignedMemoryBuffer(bytes,alignment?alignment-1:0,&b),"MF aligned buffer");
    check(s->AddBuffer(b.Get()),"attach payload");return s;
}
inline Type make_type(const GUID& subtype,Dims size,UINT fps){
    Type mt;
    check(MFCreateMediaType(&mt),"media type");check(mt->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"set video");
    check(mt->SetGUID(MF_MT_SUBTYPE,subtype),"set format");
    check(MFSetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,size.w,size.h),"set frame size");
    check(MFSetAttributeRatio(mt.Get(),MF_MT_FRAME_RATE,fps,1),"set frame rate");
    check(MFSetAttributeRatio(mt.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1),"square pixels");
    check(mt->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive),"progressive frames");
    mt->SetUINT32(MF_MT_VIDEO_PRIMARIES,MFVideoPrimaries_BT709);
    mt->SetUINT32(MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT709);
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,MFNominalRange_16_235);
    mt->SetUINT32(MF_MT_TRANSFER_FUNCTION,MFVideoTransFunc_709);
    return mt;
}
inline bool prop(IMFTransform* mft,const GUID& property,ULONG value,bool boolean=false) {
    ComPtr<ICodecAPI> codec;
    if(FAILED(mft->QueryInterface(IID_PPV_ARGS(&codec))))return false;
    VARIANT data{};data.vt=static_cast<VARTYPE>(boolean?VT_BOOL:VT_UI4);
    if(boolean)data.boolVal=value?VARIANT_TRUE:VARIANT_FALSE;else data.ulVal=value;
    return SUCCEEDED(codec->SetValue(&property,&data));
}
inline void stream_ids(IMFTransform* mft,DWORD& in,DWORD& out) {
    HRESULT hr=mft->GetStreamIDs(1,&in,1,&out);
    if(hr==E_NOTIMPL){in=out=0;return;} check(hr,"MFT stream ids");
}
inline void start(IMFTransform* mft){
    check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,0),"start stream");
    check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0),"start media");
}
inline void stop(IMFTransform* mft){
    if(!mft)return;
    mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH,0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING,0);
    ComPtr<IMFShutdown> obj;
    if(SUCCEEDED(mft->QueryInterface(IID_PPV_ARGS(&obj)))) obj->Shutdown();
}
inline HRESULT pull(IMFTransform* mft,DWORD stream,Sample& sample) {
    MFT_OUTPUT_STREAM_INFO info{};check(mft->GetOutputStreamInfo(stream,&info),"MFT output info");
    MFT_OUTPUT_DATA_BUFFER out{};out.dwStreamID=stream;
    Sample provided;
    if(!(info.dwFlags&MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
        provided=alloc_sample(std::max(info.cbSize,1024u*1024u+0ul),info.cbAlignment);
        out.pSample=provided.Get();
    }
    DWORD status{};
    auto hr=mft->ProcessOutput(0,1,&out,&status);
    if(out.pEvents)out.pEvents->Release();
    if(out.pSample&&out.pSample!=provided.Get())sample.Attach(out.pSample);
    else sample=std::move(provided);
    if(SUCCEEDED(hr)&&(out.dwStatus&MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)==MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)sample.Reset();
    return hr;
}
}

