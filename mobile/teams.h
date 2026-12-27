#pragma once
#include "team.h"
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;

namespace flux {
class Group;
class Segments;
class Toggle;
// Teams on a phone: sign in, then connect to the computers of the team that
// this person may support, or with an invitation from someone in it. Running
// the team and sharing a screen stay on the desktop. The sign-in is kept on
// this device unless the person turns that off, and this page uses it again.
class Teams final : public QWidget {
    Q_OBJECT
public:
    explicit Teams(QWidget *parent=nullptr);
    Team *team() const {return client;}
    void refresh();
    void say(const QString &message);
signals:
    // Ready to join. The team server has approved the visit.
    // `computer`: one that answers by itself, and would again. Zero for a person's invitation.
    void join(QString invitation,QString name,int computer,bool control);
protected:
    void changeEvent(QEvent *event) override;
private:
    void fill(const QJsonObject &directory);
    void choose();
    void offer();
    void busy(bool on);
    void enter(bool withDirectory);
    void visit(int computer,bool control,const QString &name);
    void claim(const QString &id,const QString &name);
    bool confirmed(QString &code);
    Team *client;
    QWidget *entrance,*inside,*account,*browser,*codePart;
    Segments *way;
    Toggle *stay;
    QLineEdit *server,*key,*user,*password,*code,*fresh;
    QLabel *state,*name;
    Group *computers,*invitations;
    QPushButton *enterKey,*more;
    bool needsCode=false,stepUp=false;
    bool resumed=false; // Once for each start, and not after someone chose Personal.
};
}
