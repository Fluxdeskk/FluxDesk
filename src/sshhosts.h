#pragma once
#include "saveddevices.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

class QPushButton;
class QWidget;
namespace flux {
// A computer to reach over SSH, as saved here, read from OpenSSH's
// configuration, typed as a command, or a saved FluxDesk computer.
struct SshHost {
    enum class Source { Saved, Config, Device, Typed };
    Source source=Source::Saved;
    QString id,name,group;
    QString host,user;
    int port=22;
    QStringList keys;        // Files with private keys. Empty means the usual ones.
    bool onlyKeys=false;     // Offer nothing but these.
    bool agent=true,forwardAgent=false,x11=false,compress=false;
    int keepalive=15;
    QString jumps;           // "user@host:port,…", from here to there.
    QString command;         // Runs instead of a shell.
    QStringList environment; // NAME=value
    QJsonArray tunnels;      // As SshSession::openTunnel takes them.
    QString agentSocket;
    QByteArray device;       // The key of a saved computer that leads there.
    bool own=false;          // To what FluxDesk offers there itself, without an account.
    int system=0;            // As in Saved::Device.
    QStringList ignored;     // Settings of OpenSSH that are not supported here.
    QString address() const; // user@host:port, without what goes without saying.
    QString title() const {return name.isEmpty()?address():name;}
    QString account() const; // The name of its password in the credential store.
    bool valid(QString *why=nullptr) const;
    QJsonObject json() const;
    static SshHost from(const QJsonObject &o);
    // Everything net/src/ssh needs to connect. `why` tells what is missing.
    QJsonObject settings(QString *why=nullptr) const;
};
namespace SshHosts {
QList<SshHost> saved();
bool save(const SshHost &host); // Adds it, or replaces the one with its ID.
bool remove(const QString &id);
// Host entries of OpenSSH's configuration that name one computer each.
QList<SshHost> configured(const QString &path={});
// What applies to `name`, as `ssh name` would see it.
SshHost resolve(const QString &name,const QString &path={});
// Saved FluxDesk computers: those that offer a terminal, files and ports by
// themselves, and those that lead to their own SSH server. One can be both.
QList<SshHost> devices();
// The way to one of them, with or without an account. Nothing if it has none.
std::optional<SshHost> device(const QByteArray &key,bool own);
bool keepDevice(const SshHost &host); // What was changed for one of them.
// "ssh -p 2222 -i key me@host", "me@host:2222" or "ssh://me@host". Nothing if
// it is not one of these, with the reason in `why` if it looks like one.
std::optional<SshHost> typed(QString text,QString *why=nullptr,const QString &path={});
// "8080:host:80" and the like for -L, -R and -D.
std::optional<QJsonObject> tunnel(const QString &kind,const QString &text);
QString tunnelText(const QJsonObject &tunnel);
QStringList words(const QString &line); // Split as a shell does.
QString configPath();
QString trustedPath();
// The account name to suggest.
QString userName();
// Asks for the details of a connection. True once it is saved.
bool edit(QWidget *parent,SshHost &host);
// Makes a key pair. The path of the private half, or empty.
QString createKey(QWidget *parent,QString *publicLine=nullptr);
// A block for OpenSSH's configuration, so that ssh, scp, git and editors on
// this computer reach a saved FluxDesk computer too.
QString configBlock(const SshHost &host);
// `FluxDesk --ssh-proxy <id>`: standard input and output lead to the SSH
// server there, or with `shell` behind it to what FluxDesk offers itself.
int proxy(int argc,char **argv);
void mainButton(QPushButton *button); // The one a dialog is for.
// Text from a server stays text: no markup, images or links in it.
QString plainTip(const QString &text);
void warn(QWidget *parent,const QString &title,const QString &text);
bool denied(QString *why=nullptr); // By a workspace settings profile.
}
}
