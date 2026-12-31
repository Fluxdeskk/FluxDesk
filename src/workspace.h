#pragma once
#include "team.h"
#include <QDialog>
#include <QJsonArray>
class QLabel;
class QTabWidget;
class QVBoxLayout;
class QTableWidget;

namespace flux {
class ArchiveUpload;
class Library final : public QWidget {
    Q_OBJECT
public:
    enum Section { Computers, History, Recordings, Ssh };
    // With a signed-in team, recordings can also be uploaded to the workspace archive.
    explicit Library(Section section,QWidget *parent=nullptr,Team *team=nullptr);
    static QString title(Section section);
    static QStringList searchIndex(Section section);
    static bool matches(const QString &row,const QStringList &terms);
    void filterBy(const QString &query);
    QString filterText() const;
    void addComputer();
signals:
    void verifiedHost(QString invitation);
private:
    void render(bool keepFilter=true);
    void personal(QVBoxLayout *v);
    void history(QVBoxLayout *v);
    void recordings(QVBoxLayout *v);
    void shells(QVBoxLayout *v); // SSH connections.
    Section section;
    QPointer<Team> team;
    QPointer<ArchiveUpload> sending;
    QWidget *content=nullptr;
    QLabel *status;
};
class Workspace final : public QDialog {
    Q_OBJECT
public:
    Workspace(Team *team,bool canHost,QWidget *parent);
    void selectPage(const QString &title);
    static void log(QString event,QString detail);
    static bool validTarget(QString value);
signals:
    void shareWith(int member);
    void connectTo(QString invitation);
    // The same for a computer that answers by itself, so that it can be asked again later.
    void connectToComputer(QString invitation,int computer,bool control,QString name);
    void beforeSignIn(); // To the dialog for access before anyone signs in here.
    void verifiedHost(QString invitation);
private:
    bool resumed=false; // The remembered sign-in was tried once in this window.
    QVBoxLayout *page(QString title);
    void render();
    void refresh();
    void login();
    void directory();
    void support();
    void devices();
    void vault();
    void unattended(); // In teamunattended.cpp.
    QJsonObject features(QString name) const {return data["features"].toObject()[name].toObject();}
    void ticket(QJsonObject info);
    void policy();
    void audit();
    void editMember(const QJsonObject &existing={});
    void showKey(const QString &secret);
    void execute(QString method,QJsonObject body);
    QString name(int id) const;
    Team *team;
    bool canHost,admin=false;
    QTabWidget *tabs;
    QLabel *status,*heading;
    QJsonObject data;
};
// `lock`: whether this computer locks when the session ends. Not for a team.
void configureShare(QWidget *parent,ShareOptions &options,int allowed,bool *lock=nullptr);
}
