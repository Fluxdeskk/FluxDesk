#include "connectpages.h"
#include "code.h"
#include "language.h"
#include "brandinfo.h"
#include "computers.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QVariantAnimation>

namespace flux {
namespace {
// A step with its number, as the three of them follow each other.
class Step final : public QWidget {
    const int number;
public:
    Step(int number,const QString &text) : number(number) {
        auto *row=new QHBoxLayout(this);row->setContentsMargins(42,7,0,7);
        row->addWidget(phoneText("step",text));setMinimumHeight(42);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::colors();
        const QRectF round(.75,(height()-27)/2.,27,27);
        p.setPen(QPen(c.outline,1.5));p.drawRect(round);
        p.setPen(c.ink);p.setFont(phoneFont(14,QFont::DemiBold));p.drawText(round,Qt::AlignCenter,QString::number(number));
    }
};
}
JoinPage::JoinPage(QWidget *parent) : QWidget(parent) {
    const auto product=QString::fromUtf8(brand::name);
    auto *all=new QVBoxLayout(this);all->setContentsMargins(0,10,0,0);all->setSpacing(0);
    QPushButton *back=nullptr;
    auto *top=phoneHeader(tr("New connection"),back);all->addWidget(top);
    static_cast<QHBoxLayout *>(top->layout())->setContentsMargins(10,0,20,0);
    auto *v=new QVBoxLayout;v->setContentsMargins(20,0,20,24);v->setSpacing(0);all->addLayout(v,1);
    connect(back,&QPushButton::clicked,this,&JoinPage::closed);
    v->addSpacing(14);
    v->addWidget(new Step(1,tr("On the other computer, open %1 and choose Show code.").arg(product)));
    v->addWidget(new Step(2,tr("Type the 12 digits here. An invitation link works too, and so does the address or name of a computer on your network or on Tailscale.")));
    v->addWidget(new Step(3,tr("Choose Allow on the other computer.")));
    v->addSpacing(22);
    auto *row=new QHBoxLayout;row->setSpacing(8);v->addLayout(row);
    row->addWidget(phoneText("field",tr("Code, invitation link or address")),1);
    clear=phoneButton(tr("Clear"),Weight::Quiet,"clearInvitation");clear->setMinimumHeight(0);clear->setProperty("compact",true);clear->setFixedHeight(36);row->addWidget(clear);
    v->addSpacing(4);
    field=new QPlainTextEdit;field->setObjectName("invitation");
    field->setPlaceholderText("0000 0000 0000");field->setTabChangesFocus(true);
    field->setAccessibleName(tr("Code, invitation link or address"));field->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    field->setFixedHeight(QFontMetrics(phoneFont(16)).lineSpacing()*2+32);
    // The invitation is a secret for a few minutes. Keyboards should not learn it.
    field->setInputMethodHints(Qt::ImhPreferNumbers|Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhSensitiveData);
    field->installEventFilter(this);v->addWidget(field);v->addSpacing(10);
    problem=phoneText("problem");reason=phoneText("body");v->addWidget(problem);v->addWidget(reason);
    problem->hide();reason->hide();
    v->addSpacing(14);
    // One button, for what comes next: an empty field needs an invitation.
    paste=phoneButton(tr("Paste"),Weight::Primary,"pasteInvitation");
    go=phoneButton(tr("Connect"),Weight::Primary,"connectInvitation");
    v->addWidget(paste);v->addWidget(go);v->addSpacing(14);
#ifdef FLUX_PHONE_HOST
    auto *note=phoneText("note",tr("The person there approves the connection, and can allow this device for good. This shows their screen here. To show yours, go back and choose Share this phone."));
#else
    auto *note=phoneText("note",tr("The person there approves the connection, and can allow this device for good. This app never shares this device's own screen."));
#endif
    v->addWidget(note);v->addStretch(1);
    connect(field,&QPlainTextEdit::textChanged,this,[this]{shape();explain({},{});settle();});
    connect(clear,&QPushButton::clicked,this,[this]{field->clear();});
    // One tap is enough for a whole invitation. Anything else stays to be seen.
    connect(paste,&QPushButton::clicked,this,[this]{
        const auto copied=QGuiApplication::clipboard()->text().trimmed();
        if (copied.isEmpty()) return explain(tr("Nothing to paste"),tr("Copy the invitation first, for example from a message."));
        field->setPlainText(copied);
        if (copied.startsWith("flux://")) emit join(copied);
    });
    connect(go,&QPushButton::clicked,this,[this]{emit join(field->toPlainText());});
    settle();
}
// Enter on the keyboard means the button. Nothing that fits in here has a second line.
bool JoinPage::eventFilter(QObject *object,QEvent *event) {
    if (object==field && event->type()==QEvent::KeyPress)
        if (const int key=static_cast<QKeyEvent *>(event)->key();key==Qt::Key_Return || key==Qt::Key_Enter) {
            QGuiApplication::inputMethod()->commit();
            if (!text().trimmed().isEmpty()) go->click();
            return true;
        }
    return QWidget::eventFilter(object,event);
}
QString JoinPage::text() const {return field->toPlainText();}
// Groups of four while someone types, like the other screen shows them.
void JoinPage::shape() {
    const auto text=field->toPlainText();
    const auto digits=Code::digits(text);
    if (digits.isEmpty() || digits.size()>Code::length) return;
    const auto shaped=Code::grouped(digits);
    if (shaped==text) return;
    auto at=field->textCursor();
    const int before=int(Code::digits(text.left(at.position())).size());
    const QSignalBlocker quiet(field);
    field->setPlainText(shaped);
    at=field->textCursor();at.setPosition(before+(before?(before-1)/4:0));field->setTextCursor(at);
}
void JoinPage::setText(const QString &text) {field->setPlainText(text);}
void JoinPage::settle() {
    const bool empty=field->toPlainText().trimmed().isEmpty();
    paste->setVisible(empty);go->setVisible(!empty);clear->setVisible(!empty);
}
void JoinPage::explain(const QString &title,const QString &text,bool calm) {
    problem->setText(title);problem->setVisible(!title.isEmpty());
    problem->setProperty("calm",calm);problem->style()->unpolish(problem);problem->style()->polish(problem);
    reason->setText(text);reason->setVisible(!text.isEmpty());
    field->setProperty("wrong",!title.isEmpty() && !field->toPlainText().isEmpty());
    field->style()->unpolish(field);field->style()->polish(field);
}

Digits::Digits(QWidget *parent) : QWidget(parent) {setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);setObjectName("code");}
void Digits::setText(const QString &text) {
    shown=text.simplified().remove(' ');
    // Read out one by one.
    setAccessibleName(tr("Digits: %1").arg(shown.split(QString(),Qt::SkipEmptyParts).join(' ')));
    updateGeometry();update();
}
QSize Digits::sizeHint() const {return {int(shown.size())*46+(shown.size()==6?14:0),58};}
void Digits::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=ui::colors();
    p.setFont(phoneFont(28,QFont::DemiBold));
    // Six of them read more easily as two times three.
    double x=1;
    for (int i=0;i<shown.size();++i) {
        const QRectF place(x,1,42,56);
        p.setPen(QPen(c.border,1));p.setBrush(c.field);p.drawRect(place);
        p.setPen(c.ink);p.drawText(place,Qt::AlignCenter,shown.mid(i,1));
        x+=46;if (shown.size()==6 && i==2) x+=14;
    }
}

// Something moves for as long as the app works on it.
class ProgressPage::Track final : public QWidget {
    QVariantAnimation motion;
public:
    explicit Track(QWidget *parent=nullptr) : QWidget(parent) {
        setFixedSize(132,3);
        motion.setStartValue(0.);motion.setEndValue(1.);motion.setDuration(1300);motion.setLoopCount(-1);motion.setEasingCurve(QEasingCurve::InOutSine);
        connect(&motion,&QVariantAnimation::valueChanged,this,qOverload<>(&QWidget::update));
    }
    void showEvent(QShowEvent *) override {motion.start();}
    void hideEvent(QHideEvent *) override {motion.stop();}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);
        p.setBrush(ui::colors().border);p.drawRect(rect());
        const double at=motion.currentValue().toDouble(),part=46;
        p.setClipRect(rect());p.setBrush(ui::colors().accent);
        p.drawRect(QRectF(at*(width()+part)-part,0,part,3));
    }
};
ProgressPage::ProgressPage(QWidget *parent) : QWidget(parent),screen(new ScreenView),track(new Track),digits(new Digits) {
    auto *v=new QVBoxLayout(this);v->setContentsMargins(24,24,24,24);v->setSpacing(0);
    v->addStretch(3);
    stage=new QWidget;auto *frame=new QVBoxLayout(stage);frame->setContentsMargins(0,0,0,26);
    screen->setFixedSize(176,110);frame->addWidget(screen,0,Qt::AlignHCenter);v->addWidget(stage);
    v->addWidget(track,0,Qt::AlignHCenter);v->addSpacing(26);
    state=phoneText("connectTitle");detail=phoneText("body");
    for (auto *l:{state,detail}) {l->setAlignment(Qt::AlignCenter);v->addWidget(l);v->addSpacing(8);}
    detail->setContentsMargins(14,0,14,0);
    v->addSpacing(14);v->addWidget(digits,0,Qt::AlignHCenter);
    v->addStretch(4);
    retry=phoneButton(tr("Try again"),Weight::Primary,"tryAgain");
    cancel=phoneButton(tr("Cancel"),Weight::Soft,"cancelConnection");close=phoneButton(tr("Close"),Weight::Soft,"closeProgress");
    v->addWidget(retry);v->addSpacing(10);v->addWidget(cancel);v->addWidget(close);
    v->addSpacing(14);v->addWidget(phoneMaker());
    for (QWidget *w:{static_cast<QWidget *>(digits),static_cast<QWidget *>(retry),static_cast<QWidget *>(close)}) w->hide();
    connect(cancel,&QPushButton::clicked,this,&ProgressPage::cancelled);
    connect(retry,&QPushButton::clicked,this,&ProgressPage::again);
    connect(close,&QPushButton::clicked,this,&ProgressPage::closed);
}
// Held sideways a phone has room for the words and the digits only.
void ProgressPage::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    stage->setVisible(height()>=500);
}
void ProgressPage::aim(const QImage &picture) {screen->show(picture);}
void ProgressPage::tell(const QString &title,const QString &text,const QString &code,const QString &stop) {
    state->setText(title);detail->setText(text);detail->setVisible(!text.isEmpty());
    digits->setText(code);digits->setVisible(!code.isEmpty());
    screen->setDim(false);track->show();
    cancel->setText(stop);cancel->show();retry->hide();close->hide();
}
void ProgressPage::fail(const QString &title,const QString &text,const QString &again) {
    state->setText(title);detail->setText(text);detail->setVisible(!text.isEmpty());
    digits->hide();screen->setDim(true);track->hide();
    cancel->hide();close->show();retry->setText(again);retry->setVisible(!again.isEmpty());
}
QString ProgressPage::title() const {return state->text();}
}
