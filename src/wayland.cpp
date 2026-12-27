#include "wayland.h"
#include "waylandlib.h"
#include <algorithm>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace flux::Wayland {
QByteArray keymap() {
    const auto &w=library();
    auto *display=w.ready?w.connect(nullptr):nullptr;
    if (!display) return {};
    struct State {quint32 seat=0;QByteArray text;} state;
    // The numbers are those of the requests in the core protocol, which never change.
    auto *registry=w.make(reinterpret_cast<Proxy *>(display),1,w.registry,nullptr);
    void (*globals[])()={
        plain(+[](void *data,Proxy *,quint32 name,const char *interface,quint32){
            auto &s=*static_cast<State *>(data);
            if (!s.seat && !std::strcmp(interface,"wl_seat")) s.seat=name;
        }),
        plain(+[](void *,Proxy *,quint32){})};
    void (*keys[])()={
        plain(+[](void *data,Proxy *,quint32 format,int fd,quint32 size){
            if (format==1 && size>1 && size<=4*1024*1024)
                if (auto *at=mmap(nullptr,size,PROT_READ,MAP_PRIVATE,fd,0);at!=MAP_FAILED) {
                    const auto *text=static_cast<const char *>(at);
                    static_cast<State *>(data)->text=QByteArray(text,qsizetype(std::find(text,text+size,'\0')-text));
                    munmap(at,size);
                }
            ::close(fd);
        }),
        plain(+[](void *,Proxy *,quint32,Proxy *,void *){}),plain(+[](void *,Proxy *,quint32,Proxy *){}),
        plain(+[](void *,Proxy *,quint32,quint32,quint32,quint32){}),plain(+[](void *,Proxy *,quint32,quint32,quint32,quint32,quint32){})};
    void (*seats[])()={plain(+[](void *data,Proxy *,quint32 what){if (what&2) *static_cast<bool *>(data)=true;})};
    Proxy *seat=nullptr,*keyboard=nullptr;
    bool typed=false; // The seat has a keyboard. Asking for one that is not there is an error.
    if (registry && !w.listen(registry,globals,&state) && w.roundtrip(display)>=0 && state.seat)
        seat=w.bind(registry,0,w.seat,1,state.seat,"wl_seat",1u,nullptr);
    if (seat && !w.listen(seat,seats,&typed) && w.roundtrip(display)>=0 && typed) keyboard=w.make(seat,1,w.keyboard,nullptr);
    if (keyboard && !w.listen(keyboard,keys,&state)) w.roundtrip(display);
    for (auto *p:{keyboard,seat,registry}) if (p) w.destroy(p);
    w.disconnect(display);
    return state.text;
}
}
