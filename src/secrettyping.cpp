#include "secrettyping.h"
#include "language.h"
#include "log.h"
#include "team.h"
#include "viewingsession.h"
#include <QApplication>
#include <QBoxLayout>
#include <QDialog>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <algorithm>

namespace flux {
namespace SecretTyping {
QList<qint32> scalars(const QString &text) {
    if (text.isEmpty() || text.size()>2*maxLength || !text.isValidUtf16()) return {};
    QList<qint32> out;
    for (const auto c:text.toUcs4()) {
        // Control characters, including line breaks and tabs, would act as keys there.
        if (!textScalar(qint32(c))) return {};
        out.append(qint32(c));
    }
    return out.size()<=maxLength?out:QList<qint32>();
}
bool type(ViewingSession *session,const QString &text) {
    const auto codes=scalars(text);
    if (!session || !session->acceptsText() || codes.isEmpty()) return false;
    // Let go of anything held there first, so no letter turns into a shortcut.
    session->deliver(0,{Action::Release});
    for (const auto code:codes) session->deliver(0,{Action::Text,0,0,code});
    return true;
}
QList<ViewingSession *> sessions() {
    QList<ViewingSession *> found;
    for (auto *window:QApplication::topLevelWidgets())
        for (auto *session:window->findChildren<ViewingSession *>(Qt::FindDirectChildrenOnly))
            if (session->acceptsText()) found<<session;
    return found;
}
void offer(QDialog *dialog,QBoxLayout *row,Team *team,int checkout,const QString *secret,QLabel *note) {
    auto *button=new QPushButton(tr("Type into session…"));button->setAutoDefault(false);row->addWidget(button);
    if (scalars(*secret).isEmpty()) {
        button->setEnabled(false);
        button->setToolTip(tr("Only a single line of up to 1,024 characters without control characters can be typed."));
        return;
    }
    button->setToolTip(tr("Types the secret where the cursor is in a session that allows control and text input. The clipboard is not used."));
    QObject::connect(button,&QPushButton::clicked,dialog,[dialog,team,checkout,secret,note,button]{
        // Any of them may end while a question is open.
        QList<QPointer<ViewingSession>> found;
        for (auto *session:sessions()) found<<session;
        if (found.isEmpty()) return note->setText(tr("No open session accepts typed text. It needs control, and a Windows, macOS or X11 Linux computer on the other side."));
        QStringList labels;
        for (const auto &session:found) labels<<session->label();
        int pick=0;
        if (found.size()>1) {
            bool ok=false;
            const auto choice=QInputDialog::getItem(dialog,tr("Type into session"),tr("Session"),labels,0,false,&ok);
            if (!ok) return;
            pick=int(labels.indexOf(choice));
        }
        const auto target=found.value(pick);
        if (!target) return;
        QMessageBox ask(QMessageBox::Question,tr("Type into session"),tr("Type the secret into %1? Put the cursor in the field there first. The workspace records that you typed it, without the secret.").arg(labels.value(pick)),
            QMessageBox::Yes|QMessageBox::Cancel,dialog);
        ask.setTextFormat(Qt::PlainText);ask.setDefaultButton(QMessageBox::Cancel);
        if (ask.exec()!=QMessageBox::Yes || !target) return;
        button->setEnabled(false);
        // Recorded first: without the workspace's answer nothing is typed.
        team->call("vault-type",{{"checkout",checkout}},dialog,[target,secret,note,button,checkout](QJsonObject,QString error){
            button->setEnabled(true);
            if (!error.isEmpty()) return note->setText(error);
            if (!type(target,*secret)) {
                qCWarning(lcTeam).noquote()<<"Could not type the secret of vault checkout"<<checkout<<"because the session ended or no longer accepts typed text.";
                return note->setText(tr("The session ended or no longer accepts typed text. Nothing was typed."));
            }
            qCInfo(lcTeam).noquote()<<"Typed the secret of vault checkout"<<checkout<<"into"<<target->label().section("    ·",0,0)+".";
            note->setText(tr("Typed into %1. Check the credential in when you are done.").arg(target->label().section("    ·",0,0)));
        });
    });
}
}
}
