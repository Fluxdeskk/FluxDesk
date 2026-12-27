#pragma once
#include "toolchannel.h"
#include "transfer.h"
#include "filelist.h"
#include "copiedfiles.h"
#include <QPointer>
#include <QFuture>
#include <QHash>
#include "clipboard.h"
#include "davshare.h"
#include <QDialog>
class QFileDialog;
class QMessageBox;
class QLabel;
class QPushButton;
class QPlainTextEdit;
class QTabWidget;
class QComboBox;
class QCheckBox;
class QVBoxLayout;

namespace flux {
class BoardCanvas;
class CameraPane;
class DocLine;
// `channel` carries what the two ends of `line` say to each other.
void carry(ToolChannel *channel,DocLine *line);
class DragCatcher;
class InkOverlay;
class FileList;
class PrintPanel;
class SessionRecorder;
class UsbPanel;
class Collaboration final : public QDialog {
    Q_OBJECT
    friend class McpTools; // AI agents send files, see mcptools.h.
public:
    Collaboration(Link *link,bool host);
    Collaboration(ToolChannel *channel,bool host);
    ~Collaboration() override;
    void present();
    void sendFile();
    // Code that everyone in this session writes together, in a window of its own.
    void openCode();
    bool canCode() const;
    bool codeNews() const; // Someone shares code that nobody has looked at here.
    void setPeer(const QString &name,bool known); // Who is at the other end.
    bool canBrowseFiles() const {return (flags&Files) && listing;}
    void browseFiles();
    QString fileAction() const;
    void openTools(int mask);
    void deliver(QByteArray data);
    void frame(int id,const Picture &picture);
    // Where the host's pointer is and how it looks, for recordings of
    // displays whose pictures leave it out. Outside of the picture for none.
    void pointer(int id,QPoint at,int system,const QImage &image,QPoint hot);
    // Viewer: the videos, clips and sound of this session that are recorded.
    SessionRecorder *recordings() const {return recorder;}
    void setComputer(const QString &name); // For the names of the files.
    // Host: the viewer may no longer record. The other tools stay, unless it
    // is an earlier version, which knows only the end of all of them.
    void withdrawRecording();
    // Whether nobody wanted more than that, so what the viewer may do on its next visits stays.
    bool endedRecordingOnly() const {return onlyRecording;}
    void attachDropTarget(QWidget *target);
    // The session that files dropped on this window go to, if any.
    static Collaboration *of(const QWidget *window);
    bool takesFiles() const {return flags&Files;}
    // Viewer: files that are being dragged on the other computer, see
    // filedrag.h. dragFound() answers askDrag().
    bool canFetch() const {return !hosting && controlled && (peerSkills&DragsOut) && (flags&Files);}
    void askDrag();
    void letDrag();
    // They go to this folder here or to the one at this point of the desktop,
    // or through here to another computer.
    void takeDrag(const QString &folder);
    void takeDrag(QPoint at);
    void takeDrag(Collaboration *to,quint8 place);
    // Viewer: files that were copied on the other computer, for this one or for
    // another session. See copiedfiles.h.
    bool canPasteFiles() const;
    bool copiesUnderway() const;
    QString copiesAction() const; // What the menu says about them, if anything.
    void fetchCopies(bool chosen=true);
    void stopCopies();
    void setFetchLimit(qint64 bytes,qint64 spare) {copies.limit=bytes;copies.spare=spare;} // For tests.
    // A drop on the remote screen. The viewer numbers it and sends its
    // position at once. The host looks up the folder there, then each file of
    // that drop refers to the number. Zero means no particular place.
    quint8 placeAt(QWidget *target,QPoint point);
    void say(const QString &message) {tell(message);}
    // Incoming files go here without a prompt unless the user asks for one.
    void setSaveFolder(const QString &folder) {saveFolder=folder;}
    void setFolderLookup(std::function<QString(QPoint)> lookup) {folderLookup=std::move(lookup);}
    bool enabled() const {return flags!=0;}
    bool canMark() const {return !hosting && (flags&Board);}
    void mark(int id,int mode,quint16 x,quint16 y);
    // Viewer: a window of this session came to the front, or none is.
    void setFront(bool on);
    // Viewer: someone clicks in its picture, so they did not only pass by.
    void clicked() {if (passing) shareClipboard(false);}
    // Viewer: a paste shortcut is on its way to `window`. Sends what was
    // copied here first. True means wait for pasteReady() before the key.
    enum class Paste { Now, Wait, Taken };
    Paste preparePaste(QWidget *window,QPoint at);
    // Viewer: a copy shortcut is on its way. A paste right after it means that copy.
    void expectCopy();
signals:
    void codeArrived(); // Someone shares code here.
    void codeChanged(); // Whether there is any, or news.
    void pasteReady();
    void fileActionChanged(QString action);
    void available(bool on);
    void recorded(int display); // A recording needs pictures of it, also from a hidden window.
    void recordingWithdrawn();  // Host: nobody records this visit anymore, nor whoever comes with the same permission.
    void notice(QString message);
    void outgoing(QByteArray data);
    // How many files are being dragged there, and the name of the first.
    void dragFound(int count,const QString &name);
    // A button that comes up there now puts them nowhere on that computer.
    void dragReady();
private:
    void hideEvent(QHideEvent *event) override;
    void updateFileAction();
    QString lastFileAction;
    void send(Tool kind,QByteArray data);
    void chooseDestination();
    QFileDialog *openFile(bool save,std::function<void(QString)> selected,QString suffix={});
    void buildChat();
    void buildImages(QVBoxLayout *layout);
    void buildFiles();
    bool offerPath(const QString &path,quint8 place=0) {return offerNext({{path},place,{},{}});}
    bool eventFilter(QObject *,QEvent *) override;
    bool canOffer() const;
    bool handleDrop(QDropEvent *event,bool commit,QWidget *target);
    bool sendPaths(const QStringList &paths,quint8 place=0,const std::shared_ptr<void> &hold={});
    void sendNext();
    // What was chosen in one go, or a file on its way to another session.
    // `kept` is where files are that came from one, until all have gone, and so
    // is `hold`. `asked`: the viewer fetches what was copied here.
    struct Outgoing {QStringList paths;quint8 place=0;ForwardCopy copy,kept;std::shared_ptr<void> hold;bool asked=false;};
    bool offerNext(Outgoing next);
    void chooseFolder();
    void replaceFile(const QString &path,bool keep,const QString &partial);
    void passOn(const ForwardCopy &copy,quint8 place);
    QList<Outgoing> queue;
    Outgoing sending;
    int peerSkills=0;       // See FileSkill.
    QString saveFolder;
    std::function<QString(QPoint)> folderLookup;
    void placeMessage(const QByteArray &body);
    void saveOffered();
    QString placeLabel(const QString &folder) const;
    bool controlled=false;
    quint8 lastPlace=0,sendingPlace=0,nextPlace=0,offeredPlace=0;
    QHash<quint8,QFuture<QString>> places;
    QHash<quint8,QString> placeNames;
    QElapsedTimer lastNotice;
    // Files dragged out of the other computer. Only as many as it named may
    // use the place they were dropped on.
    void dragMessage(const QByteArray &body);
    quint8 newFetch();
    void requestDrag(quint8 number);
    std::unique_ptr<DragCatcher> catcher;
    struct Fetch {int left=0;QPointer<Collaboration> to;quint8 place=0;bool passes=false;};
    QHash<quint8,Fetch> fetches;
    quint8 dragNumber=0,lastFetch=0,passingPlace=0;
    int dragCount=0;
    // See copiedfiles.cpp.
    LentFiles lent;
    bool mayLend() const;
    void lend(quint32 serial,const QMimeData *source);
    void lendFiles(const QByteArray &body);
    void refuseFiles(quint8 place,LentFiles::Refusal why);
    void endLending();
    FileCopies copies;
    void expectFiles(quint32 serial);
    bool makeRoom();
    void askForCopies(FileCopies::Request request);
    void forgetCopies(bool all=false);
    void endCopies();
    void copiesFront(bool on);
    bool passCopies(Collaboration *to,QWidget *window,QPoint at);
    bool copiesOffered();
    void copiesRefused(quint8 place,int why);
    QString copiesStatus(const QString &text,int percent);
    void copiesEnded(bool arrived);
    bool confirmForward();
    QPointer<Collaboration> destination;
    FileList::Selection requested;
    QTimer requestTimeout;
    quint64 forwardTicket=0;
    void buildBoard();
    void buildRecorder();
    void showRecordings();
    void tell(QString message);
    // A folder of the viewer shown on the host as a network drive.
    std::unique_ptr<DriveShare> driveShare;
    std::unique_ptr<DriveServer> driveServer;
    QPointer<QMessageBox> driveQuestion;
    QPushButton *driveButton=nullptr;
    void driveMessage(const QByteArray &m);
    void endDrive(const QString &why);
    // A printer at the host for the viewer's printers, see remoteprint.h.
    PrintPanel *printing=nullptr;
    // USB devices of the viewer attached on the host, see usbshare.h.
    UsbPanel *usb=nullptr;
    std::unique_ptr<DocLine> documents;
    ToolChannel *channel;
    bool hosting;
    int flags=0;
    bool negotiating=false,extended=false;
    FileList *listing=nullptr;
    QTabWidget *tabs;
    QWidget *filesPage=nullptr;
    QLabel *status;
    QPlainTextEdit *log=nullptr;
    QPushButton *copy=nullptr;
    QComboBox *target=nullptr;
    BoardCanvas *board=nullptr;
    CameraPane *camera=nullptr;
    QVector<Display> screens;
    std::unique_ptr<InkOverlay> overlay;
    ClipboardText received;
    QCheckBox *sync=nullptr,*format=nullptr;
    // Both sides copy by themselves. See LocalClipboard for who copied what.
    bool peerSync=false,peerModern=false,front=false;
    bool onlyRecording=false; // Host: see endedRecordingOnly().
    bool passing=false;    // The window came to the front a moment ago, maybe on the way to another one.
    quint64 refused=0;     // The revision here with files that cannot go there, once the person knows.
    quint64 agreed=0;      // The revision here that the other side has, or made.
    quint64 before=0;      // What was here when syncing began. Only a paste sends that.
    quint32 clipSerial=0,awaited=0;
    // What comes from the other side, one at a time and never an older one
    // over a newer one. `over` is the revision here when it began to arrive.
    struct Arriving {quint32 serial=0;quint64 over=0;QByteArray packed;} incoming,next;
    quint32 newest=0;
    bool unpacking=false,withdrawn=false;
    void unpack(Arriving contents);
    // A copy shortcut went there, and what it copied has not come yet.
    QElapsedTimer copied;
    QTimer copyLimit;
    bool pasteHeld=false;
    void copySettled();
    enum class Echo { None, Text, Image } echo=Echo::None; // What came from there last, in `received` or `lastImage`.
    QTimer syncTimer;
    Transfer clipOut,clipIn;
    bool syncing() const;
    void syncChanged();
    void shareClipboard(bool pasting);
    void shareDrive(const QString &folder,bool writable);
    void postClipboard(quint32 serial,const QByteArray &packed);
    void placeClipboard(quint32 serial,const ClipboardContents &contents,quint64 over);
    void clipboardMessage(const QByteArray &data);
    void copyLatest(bool quiet=false);
    void syncStatus();
    FileTransfer transfer;
    Transfer images;
    QImage lastImage;
    bool preparingPrint=false,packing=false;
    SessionRecorder *recorder=nullptr;
    QPushButton *filmButton=nullptr,*clipButton=nullptr,*soundButton=nullptr,*showButton=nullptr;
    QLabel *recordingState=nullptr;
    std::array<Picture,maxDisplays> latest;
    QImage shot() const; // The chosen display as a recording shows it.
};
}
