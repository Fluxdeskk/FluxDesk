#include "helpassistant.h"
#include "language.h"
#include "helpindex.h"
#include "log.h"
#include "team.h"
#include <QBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QUrl>
#include <memory>

namespace flux {
namespace HelpAssistant {
namespace {
// Text from the workspace stays text. Line breaks survive and nothing else becomes markup.
QString escaped(const QString &text) {return text.toHtmlEscaped().replace('\n',"<br>");}
}
bool available(const Team *team) {
    return team && team->signedIn() && team->directory()["features"].toObject()["assistant"].toObject()["model"].toBool();
}
Answer render(const QJsonObject &reply) {
    Answer out;
    for (const auto &value:reply["sources"].toArray()) {
        const auto source=value.toObject();
        const auto section=source["section"].toString().simplified(),text=source["text"].toString();
        if (out.sections.size()>=8 || section.isEmpty() || section.size()>200 || text.size()>2000 || out.sections.contains(section)) continue;
        out.sections<<section;out.texts<<text;
    }
    const auto answer=reply["answer"].toString().trimmed(),model=reply["model"].toString().simplified().left(128);
    QString body;
    if (reply["generated"].toBool() && !answer.isEmpty() && answer.size()<=4000) {
        body=escaped(answer);
        // Only citations of sections the workspace also sent become links.
        for (int i=0;i<out.sections.size();++i) {
            const auto cited="["+out.sections[i].toHtmlEscaped()+"]";
            body.replace(cited,QString("<a href=\"guide:%1\">%2</a>").arg(QString::number(i),cited));
        }
        body="<p>"+body+"</p><p><small>"+tr("Written by %1 from the guides. Check it against the cited sections.").arg(model.isEmpty()?tr("the workspace's language model"):escaped(model))+
             "</small></p>";
    } else {
        const auto error=reply["error"].toString().simplified().left(200);
        body="<p>"+(error.isEmpty()?tr("The workspace assistant gave no answer."):tr("The workspace assistant gave no answer: %1.").arg(escaped(error)))+" "+
             (out.sections.isEmpty()?tr("Try the offline search instead."):tr("These guide sections match the question."))+QString("</p>");
    }
    if (!out.sections.isEmpty()) {
        body+="<p><b>Sources</b></p><ul>";
        for (int i=0;i<out.sections.size();++i)
            body+=QString("<li><a href=\"guide:%1\">%2</a></li>").arg(QString::number(i),out.sections[i].toHtmlEscaped());
        body+="</ul>";
    }
    out.html=body;
    return out;
}
void attach(QBoxLayout *layout,QLineEdit *search,QStackedWidget *stack,Team *team) {
    if (!available(team)) return;
    auto *row=new QHBoxLayout;row->setSpacing(10);
    auto *ask=new QPushButton(tr("Ask the workspace assistant"));ask->setObjectName("askAssistant");ask->setAutoDefault(false);
    auto *hint=new QLabel(tr("Sends only the question in the search field to %1, and only when you ask.").arg(team->title()));
    hint->setObjectName("note");hint->setWordWrap(true);hint->setTextFormat(Qt::PlainText);
    row->addWidget(ask);row->addWidget(hint,1);
    layout->insertLayout(layout->indexOf(search)+1,row);
    auto *view=new QTextBrowser;view->setObjectName("assistantAnswer");view->setAccessibleName(tr("Workspace assistant answer"));
    view->setOpenLinks(false);view->setOpenExternalLinks(false);
    stack->addWidget(view);
    auto answer=std::make_shared<Answer>();
    auto update=[ask,hint,search,team]{
        const bool on=available(team);
        ask->setVisible(on);hint->setVisible(on);
        ask->setEnabled(on && !search->text().trimmed().isEmpty());
    };
    QObject::connect(search,&QLineEdit::textChanged,ask,update);
    QObject::connect(team,&Team::changed,ask,update);
    update();
    QObject::connect(view,&QTextBrowser::anchorClicked,view,[view,answer](const QUrl &url){
        if (url.scheme()=="back") return view->setHtml(answer->html);
        bool number=false;
        const int i=url.path().toInt(&number);
        if (url.scheme()!="guide" || !number || i<0 || i>=answer->sections.size()) return;
        // The bundled guide of this version, or the passage the workspace quoted when its guides differ.
        auto text=guideSection(answer->sections[i]);
        const bool bundled=!text.isEmpty();
        if (!bundled) text=answer->texts[i];
        view->setHtml("<p><a href=\"back:\">"+tr("Back to the answer")+"</a></p><h3>"+answer->sections[i].toHtmlEscaped()+"</h3><p>"+
                      escaped(text).replace("<br><br>","</p><p>")+"</p>"+
                      (bundled?QString():tr("<p><small>Quoted by the workspace from its copy of the guides.</small></p>")));
    });
    QObject::connect(ask,&QPushButton::clicked,view,[=]{
        const auto question=search->text().simplified().left(300);
        if (question.isEmpty() || !available(team)) return;
        ask->setEnabled(false);
        view->setHtml(tr("<p>Asking the workspace assistant…</p>"));
        stack->setCurrentWidget(view);
        team->call("assistant-ask",{{"question",question}},view,[=](QJsonObject reply,QString error){
            // The question and the answer stay out of the log. Only why the model gave none.
            if (error.isEmpty() && !reply["generated"].toBool() && !reply["error"].toString().isEmpty())
                qCWarning(lcTeam).noquote()<<"The workspace assistant at"<<team->origin().adjusted(QUrl::RemovePath).toString()
                    <<"answered without its language model:"<<reply["error"].toString().simplified().left(200);
            *answer=error.isEmpty()?render(reply):Answer{"<p>"+escaped(error)+"</p>",{},{}};
            view->setHtml(answer->html);
            stack->setCurrentWidget(view);
            update();
        },90000);
    });
}
}
}
