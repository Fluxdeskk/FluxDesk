#pragma once
// libwayland-client, opened only where a Wayland desktop runs. Numbers in calls
// to make(), bind() and send() are those of the requests in each protocol,
// which never change.
#include <QtGlobal>
#include <dlfcn.h>
#include <type_traits>

namespace flux::Wayland {
struct Display;
struct Proxy;
struct Interface;
struct Message {const char *name,*signature;const Interface **types;};
struct Interface {const char *name;int version;int requests;const Message *request;int events;const Message *event;};
struct Library {
    Display *(*connect)(const char *)=nullptr;
    void (*disconnect)(Display *)=nullptr;
    int (*roundtrip)(Display *)=nullptr;
    int (*pending)(Display *)=nullptr;
    int (*prepare)(Display *)=nullptr;
    int (*read)(Display *)=nullptr;
    void (*cancel)(Display *)=nullptr;
    int (*flush)(Display *)=nullptr;
    int (*error)(Display *)=nullptr;
    int (*file)(Display *)=nullptr;
    Proxy *(*make)(Proxy *,quint32,const Interface *,...)=nullptr;
    Proxy *(*bind)(Proxy *,quint32,const Interface *,quint32,...)=nullptr;
    void (*send)(Proxy *,quint32,...)=nullptr;
    int (*listen)(Proxy *,void (**)(),void *)=nullptr;
    void (*destroy)(Proxy *)=nullptr;
    const Interface *registry=nullptr,*seat=nullptr,*keyboard=nullptr,*compositor=nullptr,*surface=nullptr,*region=nullptr,
                    *shm=nullptr,*pool=nullptr,*buffer=nullptr,*output=nullptr;
    bool ready=false;
    Library() {
        auto *library=dlopen("libwayland-client.so.0",RTLD_NOW|RTLD_LOCAL);
        if (!library) return;
        const auto find=[library](const char *name,auto &to){to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(library,name));return to!=nullptr;};
        ready=find("wl_display_connect",connect) && find("wl_display_disconnect",disconnect) && find("wl_display_roundtrip",roundtrip) &&
              find("wl_display_dispatch_pending",pending) && find("wl_display_prepare_read",prepare) && find("wl_display_read_events",read) &&
              find("wl_display_cancel_read",cancel) && find("wl_display_flush",flush) && find("wl_display_get_error",error) && find("wl_display_get_fd",file) &&
              find("wl_proxy_marshal_constructor",make) && find("wl_proxy_marshal_constructor_versioned",bind) && find("wl_proxy_marshal",send) &&
              find("wl_proxy_add_listener",listen) && find("wl_proxy_destroy",destroy) &&
              find("wl_registry_interface",registry) && find("wl_seat_interface",seat) && find("wl_keyboard_interface",keyboard) &&
              find("wl_compositor_interface",compositor) && find("wl_surface_interface",surface) && find("wl_region_interface",region) &&
              find("wl_shm_interface",shm) && find("wl_shm_pool_interface",pool) && find("wl_buffer_interface",buffer) && find("wl_output_interface",output);
    }
};
inline const Library &library() {static const Library one;return one;}
template<class F> void (*plain(F *f))() {return reinterpret_cast<void(*)()>(f);}
}
