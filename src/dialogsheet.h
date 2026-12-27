#pragma once
#include "design.h"
#include "language.h"
#include "parts.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

namespace flux {
// What the small dialogs have in common: a title, a page that scrolls, a place
// for what is wrong, and buttons below it.
class Sheet : public QDialog {
public:
    Sheet(QWidget *parent,const QString &name,const QString &title,int width=480):QDialog(parent) {
        setObjectName(name);setWindowTitle(title);setMinimumWidth(ui::dp(width));setAttribute(Qt::WA_DeleteOnClose);
        auto *all=parts::column(this,0,0);
        inside=new QWidget;page=parts::column(inside,22,14);
        auto *area=new QScrollArea;area->setWidgetResizable(true);area->setFrameShape(QFrame::NoFrame);area->setWidget(inside);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);all->addWidget(area,1);
        page->addWidget(parts::label(title,"heading"));
        foot=new QWidget;auto *f=parts::column(foot,0,0);f->addWidget(parts::line());
        problem=parts::label("","error");problem->hide();problem->setContentsMargins(22,10,22,0);f->addWidget(problem);
        buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);buttons->setContentsMargins(22,12,22,16);f->addWidget(buttons);
        save=buttons->button(QDialogButtonBox::Save);save->setText(tr("Save"));save->setObjectName("primary");
        all->addWidget(foot);
        QObject::connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
    }
protected:
    void finish(int most=720) {
        page->addStretch();ui::fitHeight(this);
        resize(width(),qMin(ui::dp(most),inside->sizeHint().height()+foot->sizeHint().height()+4));
    }
    void grow() {resize(width(),qBound(height(),inside->sizeHint().height()+foot->sizeHint().height()+4,qMin(ui::dp(720),screen()->availableGeometry().height()-60)));}
    void complain(const QString &text) {problem->setText(text);problem->show();ui::announce(problem,text);}
    QWidget *inside,*foot;
    QVBoxLayout *page;
    QLabel *problem;
    QDialogButtonBox *buttons;
    QPushButton *save;
};
// A line to type in, with its name for people who cannot see it.
inline QLineEdit *typing(const QString &name,const QString &hint={},int most=200) {
    auto *f=new QLineEdit;f->setAccessibleName(name);f->setPlaceholderText(hint);f->setMaxLength(most);f->setMinimumHeight(ui::dp(38));
    return f;
}
}
