#pragma once
#include "model.h"
#include "echo.h"
#include "virtualmic.h"
#include <QObject>
#include <atomic>

namespace flux {
// Permission comes from the host's offer AND a viewer action. Only the
// viewer can initiate a route. Device identifiers never leave this computer.
class Microphones final : public QObject {
    Q_OBJECT
public:
    using Factory=std::function<std::unique_ptr<Audio>()>;
    Microphones(bool hosting,const Config &cfg,Factory makeAudio=[] {return std::make_unique<Audio>();});
    ~Microphones() override;
    void select(bool send,bool listen,QByteArray output);
    void revoke();
    void stop();
    bool control(const QByteArray &message);
    bool receive(QByteArray data);
signals:
    void changed(bool sending,bool listening,bool revoked);
    void warning(QString message);
    void negotiate(QByteArray message);
    void transmit(QByteArray data);
private:
    enum Flag { FromViewer=1, FromHost=2, Revoked=4 };
    void announce(int flags);
    int apply(int flags);
    void capture(QByteArray pcm,quint64 source);
    void closePlayback();
    const bool host;
    const int allowed;
    Factory factory;
    int wanted=0;
    quint32 generation=0;
    quint64 captureId=0;
    bool revoked=false;
    QByteArray output;
    std::atomic<int> queued{0};
    std::unique_ptr<Audio> microphone,playback;
    // While the other side's microphone plays into it. Released after playback.
    std::shared_ptr<VirtualMicrophone> virtualMic;
    // Programs here hear it, and no speaker plays it.
    bool unheard=false;
    // Removes what the other side's voice adds to this microphone, while
    // both this microphone and the other side's play here.
    std::unique_ptr<EchoCanceller> echo;
public:
    // On unless turned off. Takes effect at once.
    static bool echoCancellation();
    static void setEchoCancellation(bool on);
private:
};
}
