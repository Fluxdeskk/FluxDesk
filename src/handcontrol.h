#pragma once
#include "camerafeed.h"
#include "handmodel.h"
#include "pilot.h"
#include "tracker.h"
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>
class QVideoFrame;

// Moves this computer's pointer with a hand in front of the camera. Pictures
// stay in memory, are never shown and never leave the computer. Off, it costs
// nothing: no camera, no threads and no model in memory.
namespace flux {
class HandControl final : public QObject {
    Q_OBJECT
public:
    enum class State {
        Off,
        NeedsModel, Downloading, Checking, DownloadFailed, // See model().
        NotHere,                                           // This system lets no app move the pointer.
        NeedsAccess,                                       // The person has to allow that first.
        Starting, NoCamera, CameraDenied, CameraBusy, Broken,
        Looking, Following, Holding, Scrolling, Resting, MouseInUse
    };
    struct Choices {
        QByteArray camera;
        hand::Tracker::Side side=hand::Tracker::Side::Either;
        int speed=50,calm=50,touch=50; // Percent.
        bool rightClick=true,doubleClick=true,scroll=true,reversed=false,mirrored=false;
        static Choices load();
        void save() const;
        hand::Habits habits() const;
    };
    explicit HandControl(QObject *parent=nullptr,HandModel::Source model=HandModel::official()); // Another one only in tests.
    ~HandControl() override;
    static bool wanted();       // What the person chose, also while it cannot work.
    void setWanted(bool on);
    void start();               // If wanted. Once after the app opened.
    State state() const {return now;}
    bool rightHand() const {return right;} // While it follows one.
    QString camera() const {return cameraName;}
    HandModel *model() const {return files;}
    const Choices &choices() const {return chosen;}
    void choose(const Choices &choices);
    // Does what the current state needs from the person: allow, download again.
    void help();
    // For tests: pictures come from here instead of a camera, and moves go there.
    struct Stage {std::function<std::unique_ptr<class HandMouse>()> mouse;QByteArray model;};
    void startWith(Stage stage);
    void feed(const QVideoFrame &frame);
signals:
    void changed();
private:
    void update();
    void run();
    void stop();
    void set(State state);
    struct Work;
    std::unique_ptr<Work> work;
    std::unique_ptr<CameraFeed::Watch> watch;
    HandModel *files;
    Choices chosen;
    State now=State::Off;
    QString cameraName;
    bool right=true,on=false,staged=false;
    Stage stage;
    QTimer access;
};
}
