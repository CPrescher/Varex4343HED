#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <iostream>
#include <chrono>
#include <cassert>
#include <vector>
#include <string>

// Mock the Windows, XISL and serial interfaces. No actual sockets or device handles.
#define _ACQUISITION_H
#define CALLBACK
using UINT16=uint16_t;
using WORD=uint16_t;
using UINT64=uint64_t;
using UINT=uint32_t;
using DWORD=uint32_t;
using BOOL=int;
using HANDLE=void*;
using HACQDESC=void*;
using ACQDESCPOS=void*;
using SOCKET=int;
using __int64=int64_t;
using XislLoggingLevels=int;
using LPCWSTR=const wchar_t*;
struct DCB {};
struct CHwHeaderInfo {};
struct CHwHeaderInfoEx {WORD wFrameCnt, wRealInttime_milliSec, wRealInttime_microSec;};
constexpr int INVALID_SOCKET=-1, SOCKET_ERROR=-1, TRUE=1, FALSE=0, HIS_ALL_OK=0,
    LEVEL_TRACE=0, HIS_SYNCMODE_EXTERNAL_TRIGGER=1, HIS_SYNCMODE_INTERNAL_TIMER=2,
    HIS_SEQ_CONTINUOUS=256;
#define INVALID_HANDLE_VALUE ((void*)-1)
inline void* _aligned_malloc(size_t n,size_t a) {
    void* p=nullptr;
    return posix_memalign(&p,a,n)==0?p:nullptr;
}
inline void _aligned_free(void* p){std::free(p);}
inline void Sleep(int){}
inline constexpr int WSAETIMEDOUT=10060;
inline thread_local int fake_error=WSAETIMEDOUT;
inline int WSAGetLastError(){return fake_error;}
inline int GetLastError(){return 0;}
inline int ClearCommError(HANDLE,DWORD*,void*){return 1;}
inline int closesocket(SOCKET){return 0;}
inline int recv(SOCKET,char*,int,int){return 0;}
struct Hardware {
    void* data=nullptr;
    unsigned slot=0, starts=0, ready_calls=0, ready_at_start=0;
    bool acquiring=false, fail_ready=false, fail_abort=false;
};
inline Hardware hw[2];
inline int Acquisition_EnumSensors(UINT* n,bool,bool){*n=2;return 0;}
inline int Acquisition_GetNextSensor(ACQDESCPOS* p,HACQDESC* h){
    *h=*p?&hw[1]:&hw[0]; *p=*h; return 0;
}
inline UINT side=1;
inline int Acquisition_GetConfiguration(HANDLE,UINT*,UINT* rows,UINT* cols,...){
    *rows=side; *cols=side; return 0;
}
inline int Acquisition_SetAcqData(HANDLE h,void* data){static_cast<Hardware*>(h)->data=data;return 0;}
inline void (*before_context_read)()=nullptr;
inline int Acquisition_GetAcqData(HANDLE h,void** data){
    if(before_context_read) before_context_read();
    *data=static_cast<Hardware*>(h)->data;return 0;
}
inline void (*before_slot_read)()=nullptr;
inline int Acquisition_GetActFrame(HANDLE h,DWORD* a,DWORD* s){
    if(before_slot_read) before_slot_read();
    *s=static_cast<Hardware*>(h)->slot; *a=1;return 0;
}
inline int Acquisition_SetReady(HANDLE h,int){
    auto& d=*static_cast<Hardware*>(h); ++d.ready_calls; return d.fail_ready?1:0;
}
inline int Acquisition_Acquire_Image(HANDLE h,...){
    auto& d=*static_cast<Hardware*>(h); ++d.starts; d.ready_at_start=d.ready_calls; d.acquiring=true;return 0;
}
inline int Acquisition_Abort(HANDLE h){
    auto d=static_cast<Hardware*>(h);
    if(d->fail_abort) return 1;
    d->acquiring=false;
    return 0;
}
#define MOCK(f) inline int Acquisition_##f(...){return 0;}
MOCK(GetHwHeaderInfoEx) MOCK(GetCommChannel) MOCK(SetCameraMode) MOCK(SetCameraGain)
MOCK(DefineDestBuffers) MOCK(ResetFrameCnt) MOCK(SetCallbacksAndMessages) MOCK(Close)
MOCK(SetTimerSync) MOCK(SetFrameSyncMode) MOCK(GetLatestFrameHeader) MOCK(EnableLogging)
MOCK(SetLogOutput) MOCK(SetLogLevel) MOCK(TogglePerformanceLogging)
struct addrinfo;
