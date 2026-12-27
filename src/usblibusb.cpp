// libusb opens devices for FluxDesk's own USB/IP server. Linux lets it take
// a device from its driver and hands the device back afterwards. macOS and
// Windows keep every device that one of their drivers uses, such as
// keyboards, mice, drives and security keys, so those are not offered there.
#include "usbshare.h"
#include "log.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtEndian>
#include <libusb.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace flux {
// UsbPort uses libusb's own numbers, so they pass through unchanged.
static_assert(int(UsbPort::Io)==LIBUSB_ERROR_IO && int(UsbPort::Param)==LIBUSB_ERROR_INVALID_PARAM &&
              int(UsbPort::Access)==LIBUSB_ERROR_ACCESS && int(UsbPort::NoDevice)==LIBUSB_ERROR_NO_DEVICE &&
              int(UsbPort::NotFound)==LIBUSB_ERROR_NOT_FOUND && int(UsbPort::Busy)==LIBUSB_ERROR_BUSY &&
              int(UsbPort::Timeout)==LIBUSB_ERROR_TIMEOUT && int(UsbPort::TooMuch)==LIBUSB_ERROR_OVERFLOW &&
              int(UsbPort::Pipe)==LIBUSB_ERROR_PIPE && int(UsbPort::Interrupted)==LIBUSB_ERROR_INTERRUPTED &&
              int(UsbPort::NoMemory)==LIBUSB_ERROR_NO_MEM && int(UsbPort::NotSupported)==LIBUSB_ERROR_NOT_SUPPORTED);
static_assert(int(UsbPort::Completed)==LIBUSB_TRANSFER_COMPLETED && int(UsbPort::Failed)==LIBUSB_TRANSFER_ERROR &&
              int(UsbPort::TimedOut)==LIBUSB_TRANSFER_TIMED_OUT && int(UsbPort::Cancelled)==LIBUSB_TRANSFER_CANCELLED &&
              int(UsbPort::Stall)==LIBUSB_TRANSFER_STALL && int(UsbPort::Gone)==LIBUSB_TRANSFER_NO_DEVICE &&
              int(UsbPort::Overflow)==LIBUSB_TRANSFER_OVERFLOW);
namespace {
// One libusb context for the process, with a thread that runs its events.
class Context {
public:
    libusb_context *usb=nullptr;
    static std::shared_ptr<Context> get() {
        static std::mutex lock;
        static std::weak_ptr<Context> shared;
        std::lock_guard guard(lock);
        if (auto c=shared.lock()) return c;
        auto c=std::make_shared<Context>();
        if (const int e=libusb_init(&c->usb);e<0) {
            qCWarning(lcUsb)<<"Could not start libusb, so no USB device can be lent from here:"<<libusb_error_name(e);
            c->usb=nullptr;return {};
        }
        try {c->events=std::thread([raw=c.get()]{raw->run();});}
        catch (const std::system_error &) {
            qCWarning(lcUsb)<<"The system has no more threads, so no USB device can be lent from here.";
            libusb_exit(c->usb);c->usb=nullptr;return {};
        }
        shared=c;
        return c;
    }
    ~Context() {
        stopping=true;
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION>=0x01000105
        if (usb) libusb_interrupt_event_handler(usb);
#endif
        if (events.joinable()) events.join();
        if (usb) libusb_exit(usb);
    }
private:
    void run() {
        while (!stopping) {
            timeval wait{0,200000};
            libusb_handle_events_timeout_completed(usb,&wait,nullptr);
        }
    }
    std::thread events;
    std::atomic<bool> stopping{false};
};

class LibusbPort final : public UsbPort {
public:
    LibusbPort(std::shared_ptr<Context> context,libusb_device_handle *handle):context(std::move(context)),handle(handle) {}
    ~LibusbPort() override {
        stop();
        // A transfer that never ended still uses the handle. It stays open.
        std::lock_guard guard(lock);
        if (flights.empty() && !stuck) libusb_close(handle);
    }
    QByteArray descriptor(quint8 type,quint8 index) override {
        QByteArray b(type==1?18:9,'\0');
        auto get=[&]{return libusb_get_descriptor(handle,type,index,reinterpret_cast<unsigned char *>(b.data()),int(b.size()));};
        if (get()<int(b.size())) return {};
        if (type!=2) return b;
        const int total=qFromLittleEndian<quint16>(b.constData()+2);
        if (total<9) return {};
        b.resize(total);
        const int n=get();
        if (n<9) return {};
        b.resize(n);
        return b;
    }
    int configuration() override {
        int value=0;
        const int e=libusb_get_configuration(handle,&value);
        return e<0?e:value;
    }
    bool driverActive(int n) override {return libusb_kernel_driver_active(handle,n)==1;}
    bool canDetach() override {
#ifdef __linux__
        return libusb_has_capability(LIBUSB_CAP_SUPPORTS_DETACH_KERNEL_DRIVER);
#else
        return false; // macOS asks for an entitlement that only Apple grants.
#endif
    }
    int detach(int n) override {
        const int e=libusb_detach_kernel_driver(handle,n);
        if (e<0) qCWarning(lcUsb)<<"Could not take USB interface"<<n<<"from its driver here:"<<libusb_error_name(e);
        return e;
    }
    int attach(int n) override {return libusb_attach_kernel_driver(handle,n);}
    int claim(int n) override {
        const int e=libusb_claim_interface(handle,n);
        if (e<0) qCWarning(lcUsb).noquote()<<QString("Could not claim USB interface %1: %2").arg(n).arg(QString::fromLatin1(libusb_error_name(e)));
        return e;
    }
    int release(int n) override {return libusb_release_interface(handle,n);}
    int setConfiguration(int value) override {return libusb_set_configuration(handle,value);}
    int setAlternate(int n,int alternate) override {return libusb_set_interface_alt_setting(handle,n,alternate);}
    int clearHalt(quint8 endpoint) override {return libusb_clear_halt(handle,endpoint);}
    int reset() override {return libusb_reset_device(handle);}
    int submit(Transfer t,std::function<void(Result)> done) override {
        auto *transfer=libusb_alloc_transfer(t.type==Isochronous?int(t.packets.size()):0);
        if (!transfer) return NoMemory;
        auto *f=new Flight{this,t.id,t.type,std::move(t.buffer),std::move(done),transfer};
        auto *data=reinterpret_cast<unsigned char *>(f->buffer.data());
        const int size=int(f->buffer.size());
        // No timeouts. The client unlinks what takes too long.
        switch (t.type) {
        case Control: libusb_fill_control_transfer(transfer,handle,data,&LibusbPort::finished,f,0);break;
        case Bulk: libusb_fill_bulk_transfer(transfer,handle,t.endpoint,data,size,&LibusbPort::finished,f,0);break;
        case Interrupt: libusb_fill_interrupt_transfer(transfer,handle,t.endpoint,data,size,&LibusbPort::finished,f,0);break;
        case Isochronous:
            libusb_fill_iso_transfer(transfer,handle,t.endpoint,data,size,int(t.packets.size()),&LibusbPort::finished,f,0);
            for (int i=0;i<t.packets.size();++i) transfer->iso_packet_desc[i].length=t.packets[i];
            break;
        }
#ifdef __linux__
        // Elsewhere libusb refuses the flag. The few drivers that need it there are not served exactly.
        if (t.zeroPacket) transfer->flags|=LIBUSB_TRANSFER_ADD_ZERO_PACKET;
#endif
        std::lock_guard guard(lock);
        if (const int e=libusb_submit_transfer(transfer);e<0) {
            libusb_free_transfer(transfer);delete f;
            return e;
        }
        flights.emplace(f->id,f);
        return 0;
    }
    void cancel(quint64 id) override {
        std::lock_guard guard(lock);
        const auto it=flights.find(id);
        if (it!=flights.end() && it->second->transfer) libusb_cancel_transfer(it->second->transfer);
    }
    void stop() override {
        std::unique_lock guard(lock);
        for (auto &[id,f]:flights) if (f->transfer) libusb_cancel_transfer(f->transfer);
        if (!idle.wait_for(guard,std::chrono::seconds(3),[this]{return flights.empty();}))
        {
            qCWarning(lcUsb)<<flights.size()<<"USB transfers did not end within 3 s after they were cancelled. The device stays open.";
            // They may still end, when nothing of this is left. Libusb stays for them.
            guard.unlock();
            {
                std::scoped_lock both(orphaned(),lock);
                for (auto it=flights.begin();it!=flights.end();) {
                    if (!it->second->transfer) {++it;continue;} // Is being told right now.
                    it->second->port=nullptr;it->second->done={};
                    it=flights.erase(it);
                }
            }
            guard.lock();
            stuck=true;
            [[maybe_unused]] static auto *kept=new QList<std::shared_ptr<Context>>;
            kept->append(context);
            idle.wait_for(guard,std::chrono::seconds(3),[this]{return flights.empty();});
        }
    }
private:
    struct Flight {
        LibusbPort *port;
        quint64 id;
        Type type;
        QByteArray buffer;
        std::function<void(Result)> done;
        libusb_transfer *transfer;
    };
    static std::mutex &orphaned() {static std::mutex guard;return guard;}
    static void LIBUSB_CALL finished(libusb_transfer *transfer) {
        auto *f=static_cast<Flight *>(transfer->user_data);
        Result r;
        r.status=Status(transfer->status);
        if (f->type==Isochronous) {
            for (int i=0;i<transfer->num_iso_packets;++i) {
                const auto &p=transfer->iso_packet_desc[i];
                r.packets.append({int(p.actual_length),Status(p.status)});
                r.actual+=int(p.actual_length);
            }
            r.data=f->buffer;
        } else {
            r.actual=qMax(0,transfer->actual_length);
            r.data=f->buffer.mid(f->type==Control?LIBUSB_CONTROL_SETUP_SIZE:0,r.actual);
        }
        LibusbPort *port=nullptr;
        {
            std::lock_guard orphans(orphaned());
            port=f->port;
            if (port) {std::lock_guard guard(port->lock);f->transfer=nullptr;}
        }
        if (!port) {libusb_free_transfer(transfer);delete f;return;} // Whoever asked for it has gone.
        libusb_free_transfer(transfer);
        f->done(std::move(r));
        std::lock_guard guard(port->lock);
        port->flights.erase(f->id);
        delete f;
        if (port->flights.empty()) port->idle.notify_all();
    }
    std::shared_ptr<Context> context;
    libusb_device_handle *handle;
    std::mutex lock;
    std::condition_variable idle;
    bool stuck=false;
    std::unordered_map<quint64,Flight *> flights;
};

QString keyOf(libusb_device *device) {
    uint8_t ports[8];
    const int n=libusb_get_port_numbers(device,ports,8);
    if (n<=0) return {}; // A root hub.
    auto key=QString::number(libusb_get_bus_number(device))+"-";
    for (int i=0;i<n;++i) key+=(i?".":"")+QString::number(ports[i]);
    return key;
}
quint32 speedOf(int speed) {
    switch (speed) {
    case LIBUSB_SPEED_LOW: return usbip::Low;
    case LIBUSB_SPEED_FULL: return usbip::Full;
    case LIBUSB_SPEED_HIGH: return usbip::High;
    case LIBUSB_SPEED_SUPER: return usbip::Super;
    // A client refuses a device without a speed. Most devices are high speed.
    case LIBUSB_SPEED_UNKNOWN: return usbip::High;
    default: return usbip::SuperPlus;
    }
}
// What a HID interface reports, without taking it from its driver. Linux
// keeps a copy of every report descriptor. Elsewhere the device is asked.
usb::Category reportOf(libusb_device_handle *handle,const QString &key,int configuration,const libusb_interface_descriptor &alt) {
#ifdef __linux__
    const QDir sysfs(QString("/sys/bus/usb/devices/%1:%2.%3").arg(key).arg(configuration).arg(alt.bInterfaceNumber));
    for (const auto &hid:sysfs.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        QFile file(sysfs.filePath(hid+"/report_descriptor"));
        if (file.open(QIODevice::ReadOnly)) return usb::reportCategory(file.read(65536));
    }
#else
    Q_UNUSED(key);Q_UNUSED(configuration);
#endif
    if (!handle) return usb::Category::Input;
    int length=0;
    for (int at=0;at+9<=alt.extra_length;at+=qMax<int>(2,alt.extra[at])) {
        const auto *d=alt.extra+at;
        if (d[1]!=0x21 || d[0]<9) continue;
        for (int i=6;i+3<=d[0] && i<6+3*d[5];i+=3) if (d[i]==0x22) length=d[i+1]|d[i+2]<<8;
    }
    if (length<=0) return usb::Category::Input;
    QByteArray report(length,'\0');
    const int n=libusb_control_transfer(handle,0x81,6,0x2200,alt.bInterfaceNumber,
                                        reinterpret_cast<unsigned char *>(report.data()),quint16(length),1000);
    return n>0?usb::reportCategory(report.left(n)):usb::Category::Input;
}
UsbCandidate describe(libusb_device *device) {
    UsbCandidate c;
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(device,&dd)<0 || dd.bDeviceClass==usb::HubClass) return c;
    c.key=keyOf(device);
    if (c.key.isEmpty()) return c;
#ifdef __linux__
    // usbipd has this one, and lists it unless another computer is using it.
    if (QFileInfo("/sys/bus/usb/devices/"+c.key+"/driver").symLinkTarget().endsWith("/usbip-host")) {c.key.clear();return c;}
#endif
    auto &d=c.offer.device;
    d.vendor=dd.idVendor;d.product=dd.idProduct;d.release=dd.bcdDevice;
    d.deviceClass=dd.bDeviceClass;d.subclass=dd.bDeviceSubClass;d.protocol=dd.bDeviceProtocol;
    d.configurations=dd.bNumConfigurations;d.speed=speedOf(libusb_get_device_speed(device));
    libusb_device_handle *handle=nullptr;
    const int opened=libusb_open(device,&handle);
    if (opened<0) handle=nullptr;
    int active=0;
    if (handle) libusb_get_configuration(handle,&active);
    bool held=false;
    for (int i=0;i<dd.bNumConfigurations;++i) {
        libusb_config_descriptor *config=nullptr;
        if (libusb_get_config_descriptor(device,quint8(i),&config)<0) continue;
        const bool current=config->bConfigurationValue==active || (!active && !i);
        if (current) {d.configuration=config->bConfigurationValue;d.interfaces=config->bNumInterfaces;}
        for (int n=0;n<config->bNumInterfaces;++n) {
            for (int a=0;a<config->interface[n].num_altsetting;++a) {
                const auto &alt=config->interface[n].altsetting[a];
                auto report=usb::Category::Other;
                if (alt.bInterfaceClass==usb::HidClass) report=reportOf(handle,c.key,config->bConfigurationValue,alt);
                usb::addInterface(c.offer,alt.bInterfaceClass,alt.bInterfaceSubClass,alt.bInterfaceProtocol,report);
            }
            if (current && handle && libusb_kernel_driver_active(handle,config->interface[n].altsetting[0].bInterfaceNumber)==1) held=true;
        }
        libusb_free_config_descriptor(config);
    }
    auto text=[&](uint8_t index){
        unsigned char buffer[128];
        const int n=index && handle?libusb_get_string_descriptor_ascii(handle,index,buffer,sizeof buffer):0;
        return n>0?QString::fromLatin1(reinterpret_cast<const char *>(buffer),n).trimmed():QString();
    };
    const auto maker=text(dd.iManufacturer),product=text(dd.iProduct);
    c.offer.name=product.isEmpty()?QString("USB device %1:%2").arg(dd.idVendor,4,16,QChar('0')).arg(dd.idProduct,4,16,QChar('0')):
                 maker.isEmpty() || product.startsWith(maker)?product:maker+" "+product;
    if (handle) libusb_close(handle);
#ifdef __linux__
    const bool detachable=true;
#else
    const bool detachable=false;
#endif
    if (opened<0) qCDebug(lcUsb).noquote()<<QString("USB device %1 (%2:%3) cannot be opened: %4").arg(c.key)
        .arg(dd.idVendor,4,16,QChar('0')).arg(dd.idProduct,4,16,QChar('0')).arg(QString::fromLatin1(libusb_error_name(opened)));
    if (opened==LIBUSB_ERROR_ACCESS) c.unavailable="FluxDesk may not open it. Ask for access to USB devices.";
    else if (opened==LIBUSB_ERROR_NOT_SUPPORTED) c.unavailable="Its driver here keeps it. It needs the WinUSB driver.";
    else if (opened<0) c.unavailable="It cannot be opened.";
    else if (held && !detachable) c.unavailable="A driver of this computer is using it.";
    return c;
}

class LibusbSource final : public UsbSource {
public:
    explicit LibusbSource(std::shared_ptr<Context> context):context(std::move(context)) {}
    QVector<UsbCandidate> devices() override {
        QVector<UsbCandidate> out;
        libusb_device **list=nullptr;
        const auto count=libusb_get_device_list(context->usb,&list);
        if (count<0) qCWarning(lcUsb)<<"Could not list the USB devices:"<<libusb_error_name(int(count));
        for (decltype(libusb_get_device_list(nullptr,nullptr)) i=0;i<count;++i)
            if (auto c=describe(list[i]);!c.key.isEmpty()) out.append(c);
        if (list) libusb_free_device_list(list,1);
        std::sort(out.begin(),out.end(),[](const UsbCandidate &a,const UsbCandidate &b){return a.key<b.key;});
        return out;
    }
    std::unique_ptr<UsbDevice> device(const QString &key) override {
        libusb_device **list=nullptr;
        const auto count=libusb_get_device_list(context->usb,&list);
        libusb_device_handle *handle=nullptr;
        int opened=count<0?int(count):LIBUSB_ERROR_NOT_FOUND;
        for (decltype(libusb_get_device_list(nullptr,nullptr)) i=0;i<count && !handle;++i)
            if (keyOf(list[i])==key && (opened=libusb_open(list[i],&handle))<0) handle=nullptr;
        if (list) libusb_free_device_list(list,1);
        if (!handle) {
            qCWarning(lcUsb).noquote()<<"Could not open USB device"<<key+":"<<libusb_error_name(opened);
            return {};
        }
        return std::make_unique<UsbServer>(std::make_unique<LibusbPort>(context,handle));
    }
private:
    std::shared_ptr<Context> context;
};
}
std::shared_ptr<UsbSource> libusbSource() {
    auto context=Context::get();
    if (!context) return {};
    return std::make_shared<LibusbSource>(std::move(context));
}
}
