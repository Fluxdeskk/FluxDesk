#include "webcamshare.h"
#include "camerafeed.h"
#include "language.h"
#include <QTimer>
#include <QVideoFrame>

namespace flux {
namespace {
std::function<QImage()> stand;
class FeedSource final : public WebcamSource {
public:
    std::unique_ptr<CameraFeed::Watch> watch;
};
class StandSource final : public WebcamSource {
public:
    QTimer timer;
};
}
bool WebcamSource::supported() {return true;}
void WebcamSource::setStand(std::function<QImage()> pictures) {stand=std::move(pictures);}
QList<WebcamSource::Camera> WebcamSource::cameras() {
    if (stand) return {{"stand","Test camera"}};
    QList<Camera> result;
    // The camera that this computer shows for another one would show itself.
    for (const auto &c:CameraFeed::cameras()) if (!c.name.startsWith(VirtualCamera::label())) result.append({c.id,c.name});
    return result;
}
std::unique_ptr<WebcamSource> WebcamSource::open(const QByteArray &device,QObject *context,std::function<void(WebcamSender::Frame)> frames,
                                                 std::function<void(QString)> trouble) {
    if (stand) {
        auto source=std::make_unique<StandSource>();
        QObject::connect(&source->timer,&QTimer::timeout,context,[frames=std::move(frames),pictures=stand]{frames(pictures);});
        source->timer.start(1000/VirtualCamera::rate);
        return source;
    }
    auto source=std::make_unique<FeedSource>();
    CameraFeed::Wish wish;
    const auto all=cameras();
    // One that is not plugged in now gives way to the first there is.
    for (const auto &c:all) if (c.id==device) wish.device=device;
    if (wish.device.isEmpty() && !all.isEmpty()) wish.device=all.first().id;
    wish.size={VirtualCamera::width,VirtualCamera::height};wish.rate=VirtualCamera::rate;
    source->watch=CameraFeed::shared().watch(wish,context,
        [frames=std::move(frames)](const QVideoFrame &frame){
            // Worked out by the sender's thread, and only if it is sent.
            frames([frame]{return frame.toImage();});
        },
        [trouble=std::move(trouble)](CameraFeed::State now,const QString &detail){
            using State=CameraFeed::State;
            if (now==State::Denied) trouble(tr("Allow camera access for this app in the system settings"));
            else if (now==State::Missing) trouble(tr("No camera found here"));
            else if (now==State::Busy) trouble(tr("Another program here uses the camera"));
            else trouble({});
            Q_UNUSED(detail);
        });
    return source;
}
}
