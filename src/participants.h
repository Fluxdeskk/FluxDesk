#pragma once
#include "team.h"
#include "saveddevices.h"
#include "sharedinput.h"
#include <functional>
#include <QDialog>
#include <QTimer>
class QComboBox;
class QVBoxLayout;
class QLabel;
class QCheckBox;

namespace flux {
// Every recipient keeps their own approval, transport, watermark and lease.
class Participants final : public QDialog {
    Q_OBJECT
public:
    Participants(Team *workspace,Config base,QHostAddress address,int primary,QWidget *parent,
                 CaptureFactory captureSource=&capture,std::shared_ptr<SharedInput> input={});
    ~Participants() override;
    int count() const {return guests.size();}
    // How many viewers after the first can be here at once. Each of them needs
    // pictures of the displays in memory, so that is up to the computer.
    static int most();
    inline static int maxGuests=99; // It ends there in any case. Only tests change it.
    void adopt(quint64 guest,QString invitation);
    // A saved device beside the first viewer, with permissions of its own. It
    // is already connected and stays when the first viewer leaves.
    void welcome(Link *link,Config cfg,const Saved::Device &device);
    void eachSaved(const std::function<void(Link *,const Saved::Device &)> &what) const;
    void withdrawRecording(const Saved::Device &device); // It may be recording right now.
    // The first viewer may no longer record, and neither may those who came
    // with the link, nor anyone who comes from now on.
    void withdrawLinkRecording();
    int saved() const;
    void keepOnly(const QList<Saved::Device> &allowed); // Whose access ended leaves.
    void leave();                                       // This computer comes back, for those who can.
    // Until the first viewer is approved, those who came with the link wait.
    void holdGuests(bool hold);
    // The first viewer may no longer control, and neither may those who came
    // with the link, now or later.
    void revokeLinkControl();
    bool handedOff() const {return lead!=nullptr;}
signals:
    void forgotten(QList<QByteArray> gone); // Someone with saved access has to ask again next time, and those they brought.
    void recordingEnded(const QByteArray &key); // The one with this saved access may no longer record.
    void changed(int additional);
    void handoff(QString name);
    void leadEnded();
    void guestJoined(QString who);
private:
    class Guest;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    bool eventFilter(QObject *,QEvent *) override;
    QTimer unattended;
    void updateInput();
    void invite();
    void updateList();
    Team *team;
    Config config;
    QHostAddress address;
    CaptureFactory source;
    std::shared_ptr<SharedInput> input;
    Guest *lead=nullptr;
    int first;
    QList<Guest *> guests;
    QComboBox *people;
    QCheckBox *control,*files,*gamepads;
    int nextViewer=2;
    bool linkControl=false;
    bool holding=false;
    QPushButton *add;
    QLabel *status;
    QVBoxLayout *list;
};
}
