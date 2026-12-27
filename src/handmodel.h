#pragma once
#include <QObject>
#include <QPointer>
#include <memory>
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// The model that finds hands in camera pictures. FluxDesk comes without it.
// It downloads once, from Google, when somebody turns hand control on, and is
// checked before anything reads it.
namespace flux {
class HandModel final : public QObject {
    Q_OBJECT
public:
    enum class State { Missing, Downloading, Checking, Ready, Failed };
    struct Source {QString address;qint64 size=0;QByteArray digest;QString path;}; // Its SHA-256 in hex, and where it goes here.
    static Source official();
    explicit HandModel(QObject *parent=nullptr,Source source=official()); // Another one only in tests.
    ~HandModel() override;
    State state() const {return now;}
    bool ready() const {return now==State::Ready;}
    qint64 received() const {return done;}
    qint64 size() const {return source.size;}
    const Source &from() const {return source;}
    QString problem() const {return why;} // For the person, after Failed.
    // Goes on where an earlier download stopped.
    void download();
    void cancel();
    void remove();
    QByteArray data() const; // Empty if it is gone or no longer the same.
signals:
    void changed();
private:
    void set(State state,const QString &problem={});
    void finish();
    bool right(const QByteArray &bytes) const;
    QString path() const {return source.path;}
    const Source source;
    State now=State::Missing;
    QString why;
    qint64 done=0;
    QNetworkAccessManager *network=nullptr;
    QPointer<QNetworkReply> reply;
    std::unique_ptr<QFile> part;
};
}
