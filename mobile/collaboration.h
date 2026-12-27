#pragma once
// The session tools of the phone app: the clipboard, files and messages.
// mobile/mobile.cmake compiles a copy of src/viewingsession.cpp, whose
// #include "collaboration.h" then finds this file instead of the desktop's,
// which needs printing, helper processes and the Teams workspace. The messages
// are those of src/collaboration.cpp, the side of the viewer only.
#include "clipboard.h"
#include "toolchannel.h"
#include "transfer.h"
#include <QElapsedTimer>
#include <QTimer>
#include <QUrl>
#include <QWidget>

class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;

namespace flux {
class ChatView;
class Row;
class Toggle;
class Collaboration final : public QWidget {
    Q_OBJECT
public:
    Collaboration(Link *link,bool host);
    ~Collaboration() override;
    void present();
    // Lets the person choose files, or shows the one under way.
    void sendFile();
    void sendDocuments(const QList<QUrl> &documents);
    QString fileAction() const;
    bool enabled() const {return flags;}
    // Whether a session copies the clipboard both ways right now.
    static bool sharing();
    // What a key that copies or pastes over there needs first. As on a desktop.
    void setFront(bool on);
    void expectCopy();
    enum class Paste { Now, Wait, Taken };
    Paste preparePaste(QWidget *window,QPoint at);
    // Desktops only: shared folders, marks on the picture and recording.
    bool canBrowseFiles() const {return false;}
    void browseFiles() {}
    void frame(int,const Picture &) {}
    void attachDropTarget(QWidget *) {}
    void pointer(int,QPoint,int,const QImage &,QPoint) {}
    void setComputer(const QString &) {}
    bool canMark() const {return false;}
    void mark(int,int,quint16,quint16) {}
signals:
    void recorded(int display); // Never here, as a phone records nothing.
    void pasteReady();
    void fileActionChanged(QString action);
    void available(bool on);
    void notice(QString message);
private:
    void send(int kind,const QByteArray &body);
    void open(int permissions);
    void deliver(const QByteArray &data);
    void tell(const QString &message);
    // Files
    void nextFile();
    void receiveOffered();
    void keepReceived();
    void settleFiles();
    // Clipboard
    bool syncing() const;
    void syncChanged();
    void syncStatus();
    void share(bool pasting);
    void post(quint32 serial,const QByteArray &packed);
    void place(quint32 serial,const ClipboardContents &contents,quint64 over);
    void copySettled();
    void clipboardMessage(const QByteArray &data);
    struct Arriving {quint32 serial=0;quint64 over=0;QByteArray packed;};
    void unpack(Arriving contents);

    LinkTools *const channel;
    int flags=0;
    bool extended=false,recording=false;
    QWidget *chatPart,*filePart,*clipPart,*speech,*moving;
    ChatView *log;
    QLineEdit *entry;
    Row *choose;
    QPushButton *stopFile;
    QProgressBar *progress;
    QLabel *fileState,*state;
    Toggle *sync;
    FileTransfer files;
    QString lastAction,receiving;
    struct Waiting {QUrl document;QString name;};
    QList<Waiting> queue;
    bool preparing=false;
    std::shared_ptr<bool> alive=std::make_shared<bool>(true); // Until this session ends, for work elsewhere.
    // See the same names in src/collaboration.h.
    Transfer clipOut,clipIn;
    QTimer syncTimer,copyLimit;
    QElapsedTimer copied;
    bool peerSync=false,peerModern=false,withdrawn=false,front=false,pasteHeld=false,unpacking=false;
    quint64 agreed=0,before=0;
    quint32 clipSerial=0,awaited=0,newest=0;
    Arriving incoming,next;
    enum class Echo { None, Text, Image } echo=Echo::None;
    ClipboardText received;
    QImage lastImage;
};
}
