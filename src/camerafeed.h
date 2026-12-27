#pragma once
#include <QObject>
#include <QSize>
#include <functional>
#include <memory>
#include <vector>
class QVideoFrame;

// The one owner of the camera. Everything in the app that wants its pictures
// watches this feed, so that two features never fight over the device. It is
// open only while somebody watches.
namespace flux {
struct OpenCamera;
class CameraFeed final : public QObject {
    Q_OBJECT
public:
    // Busy: it is there, but gives no pictures, mostly because another app has it.
    enum class State { Off, Starting, Running, Denied, Missing, Busy };
    struct Wish {
        QByteArray device;   // Empty for the one the system prefers.
        QSize size{1280,720};
        double rate=30;
        bool light=false;    // Hold the rate in the dark too. Pictures get darker, but not slower.
    };
    using Frames=std::function<void(const QVideoFrame &)>;      // On the camera's thread. Must return quickly.
    using Told=std::function<void(State,const QString &detail)>; // On the GUI thread.
    // Lets go of the camera when it goes away, and hears nothing after that.
    class Watch {
    public:
        ~Watch();
        Watch(const Watch &)=delete;
        Watch &operator=(const Watch &)=delete;
    private:
        friend class CameraFeed;
        friend struct OpenCamera;
        Watch()=default;
        Wish wish;
        QObject *context=nullptr;
        Frames frames;
        Told told;
        OpenCamera *device=nullptr;
    };
    static CameraFeed &shared();
    // `context` lives on the GUI thread and outlives the watch.
    std::unique_ptr<Watch> watch(const Wish &wish,QObject *context,Frames frames,Told told);
    struct Camera {QByteArray id;QString name;};
    static QList<Camera> cameras();
    // Where the person allows this app to use the camera.
    static bool canOpenSettings();
    static void openSettings();
signals:
    void camerasChanged();
private:
    CameraFeed();
    ~CameraFeed() override;
    std::vector<std::unique_ptr<OpenCamera>> devices;
};
// Whether the camera may take longer for each picture in the dark. False if it
// cannot be changed. Restores what was before when `hold` is false.
bool holdCameraRate(const QByteArray &device,double rate,bool hold);
}
