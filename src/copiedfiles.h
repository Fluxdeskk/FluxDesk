#pragma once
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMimeData>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <memory>
#include <utility>

namespace flux {
class Collaboration;
// Files that were copied on the other computer can be pasted on this one.
//
// A clipboard names files, and other programs look for them on the disk of
// this computer. So the viewer fetches them when the person leaves the window
// of the session, into a folder of this app, and then puts their places on the
// clipboard. Copying alone reads and sends nothing: people copy files over
// there to paste them over there as well.
//
// The folder lies under the cache of this account. The other computer names
// the files in it, but neither learns nor chooses where it is.
class CopiedFolder {
    Q_DISABLE_COPY(CopiedFolder)
public:
    // Null if there is no place for one.
    static std::shared_ptr<CopiedFolder> make();
    // Files that nobody could paste yet go at once. Others wait for a while,
    // as a file manager may still copy them after something else was copied.
    ~CopiedFolder();
    const QString &path() const {return place;}
    // What it holds, where every program of this computer finds it.
    QStringList files() const;
    void show() {shown=true;} // Someone can paste them from now on.
    // Removes the folders whose time is over, also those of earlier runs.
    static void sweep();
    static QString home();
private:
    explicit CopiedFolder(QString path):place(std::move(path)) {}
    const QString place;
    bool shown=false;
};
// These files for the clipboard, as file managers expect them.
std::unique_ptr<QMimeData> filesToPaste(const QStringList &paths);
// Keeps the place on the clipboard until the files are here, and names them
// from then on. Wayland needs it, see LocalClipboard::open().
class LaterFiles final : public QMimeData {
public:
    void fill(const QStringList &paths);
    const QStringList &paths() const {return files;}
    QStringList formats() const override;
protected:
    QVariant retrieveData(const QString &type,QMetaType wanted) const override;
private:
    QStringList files;
    QList<QUrl> urls;
};
// Why files that were copied here cannot be pasted in a session, which may or
// may not take files. Nothing if they can, or if something else was copied.
QString cannotPaste(const QMimeData *source,bool allowed);

// What the viewer knows about files that were copied on the host.
struct FileCopies {
    // A question to the host for them. It has a number, like a drop.
    struct Request {
        quint32 serial=0;
        bool wanted=true;       // The clipboard here waits for them.
        bool chosen=false;      // Someone chose them in the menu.
        bool passes=false;      // They go straight on to another session.
        qint64 most=0;          // More than this needs another word from the person.
        QList<std::pair<QPointer<Collaboration>,quint8>> pasted; // In these sessions meanwhile, and where.
    };
    qint64 limit=500'000'000;   // More than this does not come by itself.
    qint64 spare=2'000'000'000; // Nor does more than a tenth of it, if that leaves less than this on the disk.
    quint32 serial=0;           // The newest files there, as the host numbers them, or 0 for none.
    qint64 size=0;              // Of all of them, once the host said it.
    quint64 over=0;             // The revision of the clipboard here that they may replace.
    bool room=false;            // It holds nothing, so that nobody pastes something older.
    bool tried=false;           // They came by themselves already, or should have.
    QPointer<LaterFiles> later;
    QElapsedTimer used;         // Since someone here copied in the session or left it.
    QHash<quint8,Request> requests; // Those without an answer yet.
    // The transfer that brings them, by its ticket, or 0.
    quint64 ticket=0;
    Request coming;
    std::shared_ptr<CopiedFolder> folder;
    int percent=0,damaged=0;
    QString why;                // The last words of that transfer.
};
// What the host keeps of the last files that were copied there, under the
// number that it told the viewer.
struct LentFiles {
    enum Refusal { Later, Gone, TooMany, Unreadable }; // Why the viewer does not get them.
    quint32 serial=0;
    QStringList paths;
    bool many=false;            // More than go at once.
};
}
