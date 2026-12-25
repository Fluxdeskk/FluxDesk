#pragma once
#include "sha256.h"
#include "folder.h"
#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QSet>
#include <QStringList>
#include <QTemporaryFile>
#include <QVector>
#include <memory>

namespace flux {
// Files and folders as one stream of bytes. It is read from the disk on one
// side while the other writes it, so neither holds more than a block of it.
//
// Every entry has a kind and flags (1 byte each), the length of its path (2),
// its size (8) and time (8, ms since 1970), all in network order, then the
// path in UTF-8 with '/'. The bytes of a file and their SHA-256 follow. An
// entry of kind 0 is the end and has nothing else.
struct BundlePlan {
    struct Item {
        QString source,path;
        qint64 size=0,time=0;
        bool folder=false,program=false;
    };
    QVector<Item> items;
    QString first;      // The name of the first of those that were chosen.
    int chosen=0;       // How many of them can go.
    int left=0;         // Links and what cannot be read stay behind.
    qint64 total=0;     // Bytes of the whole stream.
    QString error;      // Why nothing can go.
};
// Looks at everything that was chosen. May wait on a slow disk.
BundlePlan planBundle(const QStringList &paths);

class BundleSource final : public QIODevice {
public:
    explicit BundleSource(BundlePlan plan):plan(std::move(plan)) {}
    bool start() {return open(QIODevice::ReadOnly|QIODevice::Unbuffered);}
    bool isSequential() const override {return true;}
    qint64 size() const override {return plan.total;}
    // Files that changed or vanished meanwhile. They arrive as damaged, and
    // the other side keeps none of them.
    int failed() const {return broken;}
protected:
    qint64 readData(char *data,qint64 most) override;
    qint64 writeData(const char *,qint64) override {return -1;}
private:
    void next();
    const BundlePlan plan;
    qsizetype at=-1;
    QByteArray words;   // Of a header or a digest, before the bytes that follow.
    qint64 left=0;      // Of the file.
    bool inside=false,spoiled=false;
    int broken=0;
    QFile file;
    Sha256 hash;
};

// Writes what arrives into a folder. The other side made it, so nothing in it
// is taken for granted: no path leaves the folder, and nothing is replaced.
class BundleSink {
public:
    // `most` is how many files and folders were announced.
    explicit BundleSink(QString folder,int most=1000000):into(std::move(folder)),most(most) {}
    ~BundleSink();
    // False ends it: this is no bundle, or it cannot be saved. See error.
    bool write(QByteArrayView data);
    bool complete() const {return ended;}
    QString error,detail;
    QStringList places; // What was chosen on the other side, where it is now.
    int damaged=0;
private:
    bool header();
    bool begin();
    bool finish(QByteArrayView digest);
    bool settle();      // The folder that was being filled is complete.
    bool fail(const QString &why,const QString &more={});
    const QString into;
    const int most;
    int entries=0,tops=0;
    QByteArray words;
    enum class Part { Header, Path, Data, Digest } part=Part::Header;
    int kind=0,flags=0,length=0;
    qint64 size=0,time=0,left=0;
    QString path;
    bool ended=false;
    QString top;                            // The folder that is being filled.
    std::unique_ptr<GrowingFolder> work;
    QSet<QString> names;
    std::unique_ptr<QFile> file;            // Inside of it, or
    std::unique_ptr<QTemporaryFile> loose;  // one that was chosen itself.
    Sha256 hash;
};
}
