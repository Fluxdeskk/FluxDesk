#include "quickkeys.h"
#include "language.h"
#include "collaboration.h"
#include "phonewidgets.h"
#include "sheet.h"
#include <QClipboard>
#include <QDialog>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace flux {
namespace {
constexpr int longest=4000; // Characters typed in one go.
// One place of the pad. The pad itself draws the lines between them.
class PadKey final : public QPushButton {
public:
    PadKey(const QString &text,const QString &name) : QPushButton(text) {
        setObjectName("padKey");setProperty("key",name);setAccessibleName(text);setFocusPolicy(Qt::NoFocus);setAutoDefault(false);
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);setFixedHeight(46);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::nightColors();
        if (isDown()) {p.setPen(Qt::NoPen);p.setBrush(c.outline);p.drawRect(QRectF(rect()).adjusted(3,3,-3,-3));}
        auto f=phoneFont(14,QFont::Medium);
        for (int size=13;size>=12 && QFontMetrics(f).horizontalAdvance(text())>width()-6;--size) f.setPixelSize(size);
        p.setFont(f);p.setPen(c.ink);p.drawText(rect(),Qt::AlignCenter,QFontMetrics(f).elidedText(text(),Qt::ElideRight,width()-6));
    }
};
}
QuickKeys::QuickKeys(KeyboardHost host,bool security,bool types,QWidget *parent) : QWidget(parent),types(types) {
    auto *grid=new QGridLayout(this);grid->setContentsMargins(0,0,0,0);grid->setSpacing(1);
    for (int i=0;i<4;++i) grid->setColumnStretch(i,1);
    // Qt calls the shortcut key Control. On a Mac that is Command, and Meta is Control.
    const bool mac=host==KeyboardHost::Apple;
    constexpr int main=Qt::Key_Control,meta=Qt::Key_Meta,alt=Qt::Key_Alt,shift=Qt::Key_Shift;
    struct Entry {QString text,name;QList<int> keys;};
    QList<Entry> list{{tr("Copy"),"copy",{main,Qt::Key_C}},{tr("Paste"),"paste",{}},{tr("Cut"),"cut",{main,Qt::Key_X}},{tr("Undo"),"undo",{main,Qt::Key_Z}},
                      {tr("Select all"),"all",{main,Qt::Key_A}},{tr("Esc"),"escape",{Qt::Key_Escape}},{tr("Enter"),"enter",{Qt::Key_Return}},{tr("Del"),"delete",{Qt::Key_Delete}}};
    if (mac) list+={{"Spotlight","search",{main,Qt::Key_Space}},{tr("Switch app"),"switch",{main,Qt::Key_Tab}},
                    {tr("Close"),"close",{main,Qt::Key_W}},{tr("Quit app"),"quit",{main,Qt::Key_Q}}};
    else {
        list+={{host==KeyboardHost::X11?"Super":tr("Start"),"start",{meta}},{tr("Switch app"),"switch",{alt,Qt::Key_Tab}},
               {tr("Desktop"),"desktop",{meta,Qt::Key_D}},{tr("Close app"),"close",{alt,Qt::Key_F4}}};
    }
    int at=0;
    for (const auto &e:std::as_const(list)) {
        auto *b=new PadKey(e.text,e.name);
        grid->addWidget(b,at/4,at%4);++at;
        if (e.name=="paste") connect(b,&QPushButton::clicked,this,&QuickKeys::paste);
        else connect(b,&QPushButton::clicked,this,[this,keys=e.keys]{emit chord(keys);});
    }
    if (host!=KeyboardHost::Windows) return;
    auto *tasks=new PadKey(tr("Task Manager"),"tasks");
    grid->addWidget(tasks,at/4,0,1,security?2:4);
    connect(tasks,&QPushButton::clicked,this,[this]{emit chord({main,shift,Qt::Key_Escape});});
    if (!security) return;
    auto *secure=new PadKey("Ctrl+Alt+Del","security");
    grid->addWidget(secure,at/4,2,1,2);
    connect(secure,&QPushButton::clicked,this,&QuickKeys::securityRequested);
}
void QuickKeys::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=ui::nightColors();
    p.setPen(Qt::NoPen);p.setBrush(c.rollover);p.drawRect(rect());
    p.setRenderHint(QPainter::Antialiasing,false);
    auto thin=c.outline;thin.setAlpha(110);
    for (const auto *k:findChildren<QPushButton *>("padKey")) {
        if (k->x()>0) p.fillRect(QRect(k->x()-1,k->y(),1,k->height()),thin);
        if (k->y()>0) p.fillRect(QRect(k->x(),k->y()-1,k->width(),1),thin);
    }
}
// With a shared clipboard the other computer gets what was copied here before
// the keys arrive. Without one, the text itself goes, so that it works anyway.
void QuickKeys::paste() {
    const auto here=QGuiApplication::clipboard()->text();
    if (!Collaboration::sharing() && types && !here.trimmed().isEmpty() && here.size()<=longest) emit text(here);
    else emit chord({Qt::Key_Control,Qt::Key_V});
}
void QuickKeys::compose() {
    emit writing();
    auto *d=new QDialog(window());d->setObjectName("composer");d->setProperty("night",true);d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(tr("Write text"));
    auto *v=new QVBoxLayout(d);v->setContentsMargins(16,16,16,16);v->setSpacing(12);
    auto *head=new QHBoxLayout;v->addLayout(head);
    auto *names=new QVBoxLayout;names->setSpacing(3);head->addLayout(names,1);
    names->addWidget(phoneText("sheetTitle",tr("Write text")));
    auto *note=phoneText("body",tr("It is typed where the cursor is on the other computer."));names->addWidget(note);
    auto *close=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::Close,18,c.ink);},tr("Close"),"composerClose");head->addWidget(close,0,Qt::AlignTop);
    // Suggestions, swiping and dictation work here, as the text goes only when it is ready.
    auto *field=new QPlainTextEdit;field->setObjectName("composed");field->setMinimumHeight(110);field->setTabChangesFocus(true);
    field->setAccessibleName(tr("Text to type"));v->addWidget(field,1);
    auto *row=new QHBoxLayout;row->setSpacing(10);v->addLayout(row);
    auto *insert=phoneButton(tr("Paste"),Weight::Soft,"composerPaste"),*send=phoneButton(tr("Type it"),Weight::Primary,"typeIt");
    insert->setMinimumHeight(52);row->addWidget(insert,1);row->addWidget(send,2);
    connect(close,&QPushButton::clicked,d,&QDialog::reject);
    connect(insert,&QPushButton::clicked,field,[field]{field->insertPlainText(QGuiApplication::clipboard()->text());field->setFocus();});
    connect(send,&QPushButton::clicked,this,[this,d,field,note]{
        const auto written=field->toPlainText();
        if (written.size()>longest) return note->setText(tr("Up to %1 characters go at once. This has %2.").arg(longest).arg(written.size()));
        d->accept();
        if (!written.isEmpty()) emit text(written);
    });
    // Near the top, because the keyboard covers the rest.
    const auto room=window()->size();
    d->resize(qMin(520,room.width()-16),qMin(300,room.height()/2+60));
    d->move(window()->mapToGlobal(QPoint((room.width()-d->width())/2,8)));
    d->open();writeIn(field);
}
}
