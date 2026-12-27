#pragma once
#include "camerafeed.h"
#include <QWidget>
#include <QTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QVideoFrame>
#include <functional>
#include <memory>
#include <mutex>

class QLabel;
class QPushButton;

namespace flux {
class AnchorTracker;
class CameraCanvas;
// A mark that a helper places on the other person's camera video. The side
// with the camera keeps it on the object under it. See anchors.h.
struct Guide {
    enum Shape : quint8 { Pointer=1, Arrow, Circle, Stroke };
    // Bare: too little detail there to follow.
    enum State : quint8 { Pending, Following, Lost, Bare };
    Shape shape=Pointer;
    // Pixels of the frame it was placed on. The first one is the anchor: the
    // tip of an arrow, the middle of a circle or of a stroke.
    QVector<QPointF> points;
    State state=Pending;
    QPointF at;             // Where the anchor is now.
    double scale=1,angle=0,confidence=0;
    qint64 since=0;         // When it was sent.
    QVector<QPointF> now() const;
};
class CameraPane final : public QWidget {
    Q_OBJECT
public:
    explicit CameraPane(QWidget *parent=nullptr);
    ~CameraPane() override;
    void receive(QByteArray message);
    void stop();
    // Video comes from `frames` instead of a camera, so that tests never open one.
    void startWith(std::function<QImage()> frames);
    // Marks the other person's video, in pixels of the frame on screen. A peer
    // without marks that stay gets today's short pointer. False when not possible.
    bool place(Guide::Shape shape,QVector<QPointF> points);
    // Both sides keep marks on objects.
    bool guided() const {return peer;}
    // Marks this side placed on the other video (theirs), or that the other
    // person placed on the video of this camera.
    QList<Guide> marks(bool theirs) const;
    static QByteArray encode(QImage image,int limit=32768);
    static QImage decode(QByteArray bytes);
signals:
    void send(QByteArray bytes);
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    void start();
    void started();
    bool sharing() const {return watch || frames;}
    void sharingNow();
    void shareFrame();
    void hello(const QByteArray &b);
    void guide(const QByteArray &b);
    void unguide(const QByteArray &b);
    void guidedFrame(const QByteArray &b);
    void erase(QPointF at);
    void forget(bool tell);
    void tools();
    bool allow(double &tokens,qint64 &last);
    CameraCanvas *local,*remote;
    QLabel *status;
    QPushButton *button;
    QWidget *toolbar;
    std::unique_ptr<CameraFeed::Watch> watch;
    std::mutex newest;
    QVideoFrame latest; // Comes on the camera's thread.
    std::function<QImage()> frames;
    QTimer tick,stale;
    // Marks that stay on objects: whether the other side keeps them too.
    bool peer=false;
    // This camera's side: the marks on its video, frame numbers and the size followed.
    std::unique_ptr<AnchorTracker> tracker;
    QHash<quint8,Guide> placed;
    quint16 number=0;
    QSize followed;
    // The helper's side: own marks on the other video and the frame on screen.
    QHash<quint8,Guide> mine;
    quint8 nextId=1;
    quint16 shown=0;
    bool numbered=false;
    QElapsedTimer clock;
    double incoming=6,outgoing=6;
    qint64 incomingAt=0,outgoingAt=0;
};
}
