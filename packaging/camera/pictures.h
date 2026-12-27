#pragma once
// What both cameras in FluxCamera.dll share: the pictures from FluxDesk, and
// the few pieces of COM that they need.
#include "wire.h"
#include <unknwn.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

inline std::atomic<long> alive{0};
constexpr int w=camerawire::width,h=camerawire::height;
constexpr LONGLONG frameTime=10000000/camerawire::rate;
// Creates the DirectShow filter, see directshow.cpp.
HRESULT makeFilter(REFIID id,void **out);

template<class T> void release(T *&p) {if (p) p->Release();p=nullptr;}
template<class T> class Ptr {
public:
    Ptr()=default;
    Ptr(T *other):p(other) {if (p) p->AddRef();}
    Ptr(const Ptr &other):Ptr(other.p) {}
    Ptr(Ptr &&other) noexcept:p(std::exchange(other.p,nullptr)) {}
    ~Ptr() {release(p);}
    Ptr &operator=(Ptr other) noexcept {std::swap(p,other.p);return *this;}
    T *operator->() const {return p;}
    operator T *() const {return p;}
    T **operator&() {release(p);return &p;}
    void **out() {release(p);return reinterpret_cast<void **>(&p);}
    void reset() {release(p);}
private:
    T *p=nullptr;
};
#define TRY(what) do {const HRESULT tried=(what);if (FAILED(tried)) return tried;} while (0)

// The newest picture from FluxDesk, fetched while someone takes pictures.
class Pictures {
public:
    Pictures():latest(camerawire::pictureBytes) {dark();}
    ~Pictures() {stop();}
    void start() {
        std::lock_guard lock(control);
        if (worker.joinable()) return;
        over=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!over) return;
        try {worker=std::thread([this]{run();});} catch (...) {CloseHandle(over);over=nullptr;}
    }
    void stop() {
        std::lock_guard lock(control);
        if (!worker.joinable()) return;
        SetEvent(over);
        worker.join();
        CloseHandle(over);over=nullptr;
    }
    // NV12 rows into a target with rows of `pitch` bytes.
    void nv12(BYTE *to,LONG pitch) {
        std::lock_guard lock(guard);
        for (int y=0;y<h*3/2;++y) memcpy(to+ptrdiff_t(y)*pitch,latest.data()+ptrdiff_t(y)*w,w);
    }
    void yuy2(BYTE *to,LONG pitch) {
        std::lock_guard lock(guard);
        for (int y=0;y<h;++y) {
            const auto *light=latest.data()+ptrdiff_t(y)*w,*color=latest.data()+ptrdiff_t(h)*w+ptrdiff_t(y/2)*w;
            auto *out=to+ptrdiff_t(y)*pitch;
            for (int x=0;x<w;x+=2,out+=4) {out[0]=light[x];out[1]=color[x];out[2]=light[x+1];out[3]=color[x+1];}
        }
    }
    // Blue, green, red and a spare byte.
    void rgb32(BYTE *to,LONG pitch) {
        std::lock_guard lock(guard);
        const auto byte=[](int v){return BYTE(v<0?0:v>255?255:v);};
        for (int y=0;y<h;++y) {
            const auto *light=latest.data()+ptrdiff_t(y)*w,*color=latest.data()+ptrdiff_t(h)*w+ptrdiff_t(y/2)*w;
            auto *out=to+ptrdiff_t(y)*pitch;
            for (int x=0;x<w;++x,out+=4) {
                const int c=298*(light[x]-16)+128,u=color[x&~1]-128,v=color[x|1]-128;
                out[0]=byte((c+516*u)>>8);out[1]=byte((c-100*u-208*v)>>8);out[2]=byte((c+409*v)>>8);out[3]=255;
            }
        }
    }
private:
    void dark() {
        memset(latest.data(),30,size_t(w)*h);
        memset(latest.data()+size_t(w)*h,128,size_t(w)*h/2);
    }
    // Reads or writes all of it, unless the end comes first.
    bool transfer(HANDLE pipe,HANDLE event,void *data,DWORD size,bool write) {
        for (auto *at=static_cast<BYTE *>(data);size;) {
            OVERLAPPED o{};
            o.hEvent=event;
            DWORD done=0;
            const BOOL now=write?WriteFile(pipe,at,size,nullptr,&o):ReadFile(pipe,at,size,nullptr,&o);
            if (!now && GetLastError()!=ERROR_IO_PENDING) return false;
            const HANDLE either[]{event,over};
            // FluxDesk answers within a tenth of a second, even without news.
            const bool came=WaitForMultipleObjects(2,either,FALSE,5000)==WAIT_OBJECT_0;
            if (!came) CancelIoEx(pipe,&o);
            if (!GetOverlappedResult(pipe,&o,&done,TRUE) || !came || !done) return false;
            at+=done;size-=done;
        }
        return true;
    }
    void run() {
        const HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        std::vector<BYTE> next(camerawire::pictureBytes);
        while (event && WaitForSingleObject(over,0)==WAIT_TIMEOUT) {
            // Whoever serves the pipe may not act as this process, which can be a system service.
            // Writing in general would include making a pipe of this name, which only FluxDesk may.
            const HANDLE pipe=CreateFileW(camerawire::pipe,GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                                          FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
            if (pipe!=INVALID_HANDLE_VALUE) {
                for (;;) {
                    char ask=camerawire::ask;
                    camerawire::Answer answer{};
                    if (!transfer(pipe,event,&ask,1,true) || !transfer(pipe,event,&answer,sizeof(answer),false) ||
                        answer.magic!=camerawire::magic || (answer.bytes && answer.bytes!=camerawire::pictureBytes)) break;
                    if (!answer.bytes) continue;
                    if (!transfer(pipe,event,next.data(),answer.bytes,false)) break;
                    std::lock_guard lock(guard);
                    latest.swap(next);
                }
                CloseHandle(pipe);
                std::lock_guard lock(guard);
                dark();
            }
            // Nobody shares a camera now. Look again soon.
            WaitForSingleObject(over,500);
        }
        if (event) CloseHandle(event);
    }
    std::mutex guard,control;
    std::vector<BYTE> latest;
    HANDLE over=nullptr;
    std::thread worker;
};

// Counts references, and keeps the DLL loaded while an object lives.
template<class... Interfaces> class Object : public Interfaces... {
public:
    Object() {++alive;}
    virtual ~Object() {--alive;}
    ULONG add() {return ULONG(++references);}
    ULONG drop() {
        const auto left=ULONG(--references);
        if (!left) delete this;
        return left;
    }
private:
    std::atomic<long> references{1};
};
#define COUNTED \
    STDMETHODIMP_(ULONG) AddRef() override {return add();} \
    STDMETHODIMP_(ULONG) Release() override {return drop();}
