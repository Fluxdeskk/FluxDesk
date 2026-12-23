#include "chatview.h"
#include "language.h"
#include "phonewidgets.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>
#include <memory>

namespace flux {
class ChatView::Bubble final : public QWidget {
public:
    const QString text;
    const bool mine;
    QTimer hold;
    int widest=280;
    Bubble(const QString &text,bool mine,std::function<void()> held) : text(text),mine(mine) {
        QSizePolicy s(QSizePolicy::Fixed,QSizePolicy::Fixed);setSizePolicy(s);
        setAccessibleName((mine?tr("You: "):tr("The other computer: "))+text);
        hold.setSingleShot(true);hold.setInterval(500);QObject::connect(&hold,&QTimer::timeout,this,std::move(held));
    }
    // Between words, and inside one only if it is longer than a line, as links are.
    std::unique_ptr<QTextDocument> page(const QColor &ink,double room) const {
        auto d=std::make_unique<QTextDocument>();
        QTextOption o;o.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        d->setDocumentMargin(0);d->setDefaultFont(phoneFont(15));d->setDefaultTextOption(o);d->setTextWidth(room);
        d->setDefaultStyleSheet({});d->setPlainText(text);
        QTextCursor all(d.get());all.select(QTextCursor::Document);QTextCharFormat f;f.setForeground(ink);all.mergeCharFormat(f);
        return d;
    }
    QSize sizeHint() const override {
        const auto d=page(Qt::black,widest-28);
        return {qCeil(d->idealWidth())+29,qCeil(d->size().height())+18};
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::colors();
        p.setPen(Qt::NoPen);p.setBrush(mine?c.primary:c.field);p.drawRect(rect());
        p.translate(14,9);page(mine?c.onAccent:c.ink,width()-28)->drawContents(&p);
    }
    void mousePressEvent(QMouseEvent *) override {hold.start();}
    void mouseReleaseEvent(QMouseEvent *) override {hold.stop();}
};
ChatView::ChatView(QWidget *parent) : QWidget(parent),column(new QVBoxLayout(this)) {
    setObjectName("messages");
    column->setContentsMargins(0,0,0,0);column->setSpacing(6);
    nothing=phoneText("body",tr("Nothing said yet. Messages last as long as this connection."));column->addWidget(nothing);
}
void ChatView::add(const QString &text,bool mine) {
    nothing->hide();
    auto *b=new Bubble(text,mine,[this,text]{QGuiApplication::clipboard()->setText(text);emit copied();});
    b->widest=qMax(160,width()*4/5);
    column->addWidget(b,0,mine?Qt::AlignRight:Qt::AlignLeft);bubbles.append(b);said.append(text);
    // Long conversations keep their end.
    if (said.size()>500) {said.removeFirst();auto *old=bubbles.takeFirst();column->removeWidget(old);old->hide();old->deleteLater();}
    QTimer::singleShot(0,this,&ChatView::added);
}
void ChatView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    for (auto *b:std::as_const(bubbles)) {b->widest=qMax(160,width()*4/5);b->updateGeometry();}
}
}
