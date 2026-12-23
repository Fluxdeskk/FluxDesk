#pragma once
#include <QJsonObject>
#include <QStringList>
class QBoxLayout;
class QLineEdit;
class QStackedWidget;

namespace flux {
class Team;
// "Ask the workspace assistant" in Help. It appears only while signed in to a workspace whose
// assistant has a language model, and sends the question only when the person clicks.
namespace HelpAssistant {
bool available(const Team *team);
struct Answer {
    QString html;               // Escaped text. The only links are guide:<n> for cited sections.
    QStringList sections,texts; // Cited guide sections and the passages the workspace sent for them.
};
// The workspace's reply checked field by field. Anything unexpected is left out.
Answer render(const QJsonObject &reply);
// Adds the button and the answer page to the Help window when the assistant is available.
void attach(QBoxLayout *layout,QLineEdit *search,QStackedWidget *stack,Team *team);
}
}
