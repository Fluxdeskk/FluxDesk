#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QRgb>
#include <QSize>
#include <QVector>
#include <functional>
#include <memory>

namespace flux {
// The visible part of a remote terminal. See net/src/ssh/screen.rs.
struct TermPicture {
    struct Cell {quint32 ch=0,fg=0,bg=0,flags=0;};
    struct Mark {quint32 cell=0,ch=0;bool operator==(const Mark &) const=default;}; // Sits on the character of that cell.
    struct Info {
        quint32 columns=0,lines=0;
        qint32 cursorColumn=-1,cursorLine=-1;
        quint32 cursorShape=0,cursorBlinks=0,mode=0,offset=0,history=0,selected=0;
    } info;
    QVector<Cell> cells;
    QVector<Mark> marks;
};
// One SSH connection with its terminals, tunnels and files. The work happens
// on a thread of its own in net/src/ssh. What arrives comes as signals here.
class SshSession final : public QObject {
    Q_OBJECT
public:
    explicit SshSession(QObject *parent=nullptr);
    ~SshSession() override;
    // The settings are those of Settings::read in net/src/ssh/mod.rs.
    bool open(const QJsonObject &settings);
    void close();
    bool live() const {return ssh;}
    void answer(const QJsonObject &question,QJsonObject reply);
    void reconnect();
    void stay(); // Stop trying to come back.
    quint32 openShell(QSize cells,QSize cell,const QString &command={});
    void endShell(quint32 id);
    bool type(quint32 id,const QByteArray &bytes);
    void resizeShell(quint32 id,QSize cells,QSize cell);
    bool picture(quint32 id,TermPicture &to) const;
    enum Act { Scroll, ScrollTo, Select, Extend, SelectAll, Deselect, ClearHistory, Reset };
    void act(quint32 id,Act act,int a=0,int b=0,int c=0);
    enum class Text { Selection, Everything, Link };
    QString text(quint32 id,Text what,QPoint cell={}) const;
    bool find(quint32 id,const QString &text,bool up);
    void setPalette(const QVector<QRgb> &colors);
    void shareClipboard(bool on); // Programs there may copy to the clipboard here.
    quint32 openTunnel(QJsonObject tunnel,quint32 id=0);
    void endTunnel(quint32 id);
    quint32 files(QJsonObject request);
    void stopFiles(quint32 id);
    // One command without a terminal, with the text it is given to read.
    // ran() tells what it prints and how it ended. See net/src/ssh/run.rs.
    quint32 run(const QString &command,const QString &input={});
    void stopRun(quint32 id);
    // A new Ed25519 key pair: {"public"} or {"error"}. Any thread.
    static QJsonObject createKey(const QString &path,const QString &passphrase,const QString &comment);
signals:
    void stateChanged(QString state,QString text,QJsonObject facts);
    void question(QJsonObject question);
    void note(QString text);
    void silent(bool on); // Typing gets no answer, or does again.
    void banner(QString text);
    void shellChanged(quint32 id,QJsonObject what);
    void titleChanged(quint32 id,QString title);
    void bell(quint32 id);
    void copied(QString text);
    void pictured(quint32 id);
    void tunnelChanged(quint32 id,QJsonObject what);
    void filesDone(quint32 id,QJsonObject reply);
    void filesProgress(quint32 id,QJsonObject progress);
    // {"state":"running"|"ended","out","err"}, at the end with "status",
    // "signal" or "error".
    void ran(quint32 id,QJsonObject news);
private:
    bool order(const QJsonObject &order) const;
    void hear(const QJsonObject &event);
    struct Relay;
    static void receive(uintptr_t user,quint32 kind,quint32 id,const uint8_t *data,size_t size);
    std::unique_ptr<Relay> relay;
    void *ssh=nullptr;
    quint32 next=1;
};
}
