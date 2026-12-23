#include "micmenu.h"
#include "language.h"
#include "microphones.h"
#include <QActionGroup>
#include <QFutureWatcher>
#include <QPromise>
#include <QThreadPool>
#include <QMenu>
#include <QToolTip>

namespace flux {
QString MicSelection::summary() const {
    QStringList items;
    if (send) items.append(tr("Share my microphone"));
    if (listen) items.append(tr("Receive mic on %1").arg(output.name));
    return items.join("   ·   ");
}

void fillMicMenu(QMenu *menu,const MicSelection &current,bool hosting,bool canSend,bool canListen,
                 std::function<void(MicSelection)> choose) {
    menu->clear();
    if (canSend) {
        auto *send=menu->addAction(hosting?tr("Offer my microphone to the viewer"):tr("Send my microphone to the host"));
        send->setObjectName("sendMicrophone");
        send->setCheckable(true);send->setChecked(current.send);send->setProperty("asks",true);
        QObject::connect(send,&QAction::triggered,menu,[menu,current,choose](bool on) {
            auto next=current;next.send=on;
#if defined(__APPLE__) || defined(Q_OS_ANDROID)
            if (on) {
                requestMicrophonePermission(menu,[menu,next,choose](bool granted) {
                    if (granted) choose(next);
                    else QToolTip::showText(QCursor::pos(),tr("Allow microphone access in System Settings."),menu);
                });
                return;
            }
#endif
            choose(next);
        });
        auto *echo=menu->addAction(tr("Cancel echo"));
        echo->setObjectName("echoCancellation");echo->setCheckable(true);
        echo->setToolTip(tr("Removes the other side's voice from your microphone when it plays on your speakers."));
        echo->setChecked(Microphones::echoCancellation());
        QObject::connect(echo,&QAction::toggled,[](bool on){Microphones::setEchoCancellation(on);});
    }
    if (!canListen) return;
    if (canSend) menu->addSeparator();
    menu->addAction(hosting?tr("Receive viewer microphone on"):tr("Receive host microphone on"))->setEnabled(false);
    auto *outputs=new QActionGroup(menu->actions().last()); // Goes with this list of them.
    auto add=[menu,current,choose,outputs](QString name,bool on,Audio::Output device,QString id){
        auto *item=menu->addAction(name.replace("&","&&"));
        item->setObjectName(id);item->setCheckable(true);outputs->addAction(item);
        item->setChecked(current.listen==on && (!on || device.id==current.output.id));
        QObject::connect(item,&QAction::triggered,menu,[current,choose,device,on]{
            auto next=current;next.listen=on;next.output=device;
            choose(next);
        });
    };
    add(tr("Off"),false,{},"micOff");
    add(tr("Default output"),true,{tr("default output"),{}},"micDefault");
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    // Programs here can record it from a source of its own.
    if (VirtualMicrophone::available())
        add(tr("%1 for other apps").arg(VirtualMicrophone::label()),true,{VirtualMicrophone::label(),VirtualMicrophone::id},"micVirtual");
    else menu->addAction(tr("For other apps, install pactl from PulseAudio or PipeWire"))->setEnabled(false);
#endif
    // Device enumeration can involve drivers. Keep the GUI submitting frames
    // and cancel the result automatically when this menu is rebuilt.
    auto *search=menu->addAction(tr("Looking for audio devices…"));search->setEnabled(false);
    using Devices=QList<Audio::Output>;
    auto *scan=new QFutureWatcher<Devices>(search);
    QObject::connect(scan,&QFutureWatcher<Devices>::finished,search,[menu,scan,search,add]{
        search->setVisible(false);
        const auto outputs=scan->result();
        [[maybe_unused]] bool cable=false;
        for (const auto &d:outputs) {
#ifdef Q_OS_MACOS
            // The feed of the installed microphone driver is no speaker.
            if (VirtualMicrophone::isFeed(d.id)) {
                add(tr("For other apps, as “%1”").arg(VirtualMicrophone::driverInput()),true,d,"micVirtual");
                cable=true;continue;
            }
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
            // Without a driver of our own, programs here record it from the
            // other side of an installed virtual cable.
            if (const auto input=VirtualMicrophone::cableInput(d.name)) {
                add(tr("For other apps, as “%1”").arg(*input),true,d,"micCable");
                cable=true;continue;
            }
#endif
            add(d.name,true,d,"micDevice");
        }
#ifdef Q_OS_MACOS
        if (!cable) menu->addAction(tr("For other apps, install the %1 or a virtual audio cable").arg(VirtualMicrophone::driverInput()))->setEnabled(false);
#elif defined(Q_OS_WIN)
        if (!cable) menu->addAction(tr("For other apps, install a virtual audio cable such as VB-CABLE"))->setEnabled(false);
#else
        (void)menu;
#endif
    });
    QPromise<Devices> result;
    scan->setFuture(result.future());
    QThreadPool::globalInstance()->start([result=std::move(result)]() mutable {
        result.start();
        result.addResult(Audio::outputs());
        result.finish();
    });
}
}
