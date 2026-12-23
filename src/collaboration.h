#pragma once
#include "toolchannel.h"
#include "transfer.h"
#include "filelist.h"
#include <QPointer>
#include <QFuture>
#include <QHash>
#include "recording.h"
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
class InkOverlay;
class FileList;
class PrintPanel;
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
    bool canBrowseFiles() const {return (flags&Files) && listing;}
    void browseFiles();
    QString fileAction() const;
    void openTools(int mask);
    void deliver(QByteArray data);
    void frame(int id,const Picture &picture);
    // Draws the host's pointer where its pictures leave it out.
    std::function<void(int id,QImage &image)> addPointer;
    void attachDropTarget(QWidget *target);
    // Incoming files go here without a prompt unless the user asks for one.
    void setSaveFolder(const QString &folder) {saveFolder=folder;}
    void setFolderLookup(std::function<QString(QPoint)> lookup) {folderLookup=std::move(lookup);}
    bool enabled() const {return flags!=0;}
    bool canMark() const {return !hosting && (flags&Board);}
    void mark(int id,int mode,quint16 x,quint16 y);
    // Viewer: a window of this session came to the front, or none is.
    void setFront(bool on);
    // Viewer: a paste shortcut is on its way to `window`. Sends what was
    // copied here first. True means wait for pasteReady() before the key.
    enum class Paste { Now, Wait, Taken };
    Paste preparePaste(QWidget *window,QPoint at);
    // Viewer: a copy shortcut is on its way. A paste right after it means that copy.
    void expectCopy();
signals:
    void pasteReady();
    void fileActionChanged(QString action);
    void available(bool on);
    void notice(QString message);
    void outgoing(QByteArray data);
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
    bool offerPath(const QString &path,quint8 place=0);
    bool eventFilter(QObject *,QEvent *) override;
    bool canOffer() const;
    bool handleDrop(QDropEvent *event,bool commit,QWidget *target);
    bool sendPaths(const QStringList &paths,quint8 place=0);
    void sendNext();
    struct Outgoing {QString path;quint8 place;};
    QList<Outgoing> queue;
    QString saveFolder;
    std::function<QString(QPoint)> folderLookup;
    // A drop on the remote screen. The viewer numbers it and sends its
    // position at once. The host looks up the folder there, then each file of
    // that drop refers to the number. Zero means no particular place.
    quint8 placeAt(QWidget *target,QPoint point);
    void placeMessage(const QByteArray &body);
    void saveOffered();
    QString placeLabel(const QString &folder) const;
    bool controlled=false;
    quint8 lastPlace=0,sendingPlace=0,nextPlace=0,offeredPlace=0;
    QHash<quint8,QFuture<QString>> places;
    QHash<quint8,QString> placeNames;
    QElapsedTimer lastNotice;
    bool confirmForward();
    QPointer<Collaboration> destination;
    FileList::Selection requested;
    QTimer requestTimeout;
    quint64 forwardTicket=0;
    void buildBoard();
    void buildRecorder();
    void endRecording();
    void endAudio();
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
    ToolChannel *channel;
    Link *transport=nullptr; // For recording what the other computer plays.
    bool hosting;
    int flags=0;
    bool negotiating=false,extended=false;
    FileList *listing=nullptr;
    QTabWidget *tabs;
    QWidget *filesPage=nullptr;
    QLabel *status;
    QPlainTextEdit *log=nullptr;
    QPushButton *copy=nullptr,*record=nullptr;
    QComboBox *target=nullptr;
    BoardCanvas *board=nullptr;
    CameraPane *camera=nullptr;
    QVector<Display> screens;
    std::unique_ptr<InkOverlay> overlay;
    ClipboardText received;
    QCheckBox *sync=nullptr,*format=nullptr;
    // Both sides copy by themselves. See LocalClipboard for who copied what.
    bool peerSync=false,peerModern=false,front=false;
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
    ClipWriter clip;
    WaveWriter wave;
    MovieWriter movie;
    QTimer movieTimer;
    qint64 movieStart=0;
    QPushButton *movieButton=nullptr;
    void endMovie();
    QPushButton *audioButton=nullptr;
    quint64 audioId=0;
    QTimer audioLimit;
    std::array<Picture,maxDisplays> latest;
    QImage shot() const; // The chosen display as a recording shows it.
    QTimer capture;
};
}
