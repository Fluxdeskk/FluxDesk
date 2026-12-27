#pragma once
#include "ssh.h"
#include <QAbstractScrollArea>
#include <QBasicTimer>
#include <QPointer>

namespace flux {
// The window of one remote terminal: paints its cells, and turns keys, text
// and the mouse into what programs there expect.
class TerminalView final : public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit TerminalView(SshSession *session,QWidget *parent=nullptr);
    void start(const QString &command={}); // Opens a shell of the size shown.
    quint32 id() const {return shell;}
    SshSession *session() const {return link;}
    bool running() const {return open;}
    void setRunning(bool on) {open=on;viewport()->update();}
    QSize cells() const;
    QSize cellSize() const {return cell;}
    void copy();
    void paste(QString text,bool ask=true);
    void setZoom(int pixels);
    void useMeta(); // Follow the setting for the Option key.
    int zoom() const {return size;}
    bool find(const QString &text,bool up);
    void clearHistory();
    void present(const TermPicture &picture); // Shows this one, for tests.
    void reset(); // Out of a state in which it seems stuck.
    QString everything() const {return link?link->text(shell,SshSession::Text::Everything):QString();}
    bool hasSelection() const {return shown.info.selected;}
    // Bytes for a key as xterm sends them, or empty for a key it has none
    // for. `ctrl` and `alt` are the keys with these names, on a Mac too.
    static QByteArray keyBytes(int key,const QString &text,bool shift,bool ctrl,bool alt,quint32 mode);
    // Bytes for a mouse event: `button` as xterm counts them, 64 and 65 for the wheel.
    static QByteArray mouseBytes(int button,QPoint at,bool down,bool motion,Qt::KeyboardModifiers modifiers,quint32 mode);
    // Text to paste. Nothing in it can end a bracketed paste early.
    static QByteArray pasteBytes(QString text,bool bracketed);
    static QVector<QRgb> palette(bool dark);
    enum Mode : quint32 { Visible=1, AppCursor=2, AppKeypad=4, Clicks=8, Bracketed=16, Sgr=32, Motion=64, FocusReports=1<<11,
                          Alternate=1<<12, Drags=1<<13, Utf8Mouse=1<<14, AlternateScroll=1<<15 };
signals:
    void zoomed(int pixels);
    void linkActivated(QString url);
    void typedAfterEnd(); // A key while no shell runs.
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool event(QEvent *) override;
    bool viewportEvent(QEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void timerEvent(QTimerEvent *) override;
    void changeEvent(QEvent *) override;
    void inputMethodEvent(QInputMethodEvent *) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void scrollContentsBy(int,int) override {}
private:
    void refresh(bool whole=false);
    void present(bool whole);
    QRect reach(int row) const;
    QRect cursorBox() const;
    QRect aroundCursor() const;
    void measure();
    void fit();
    void send(const QByteArray &bytes);
    QPoint at(QPointF position,bool *right=nullptr) const;
    bool reports(const QMouseEvent *event) const;
    void report(const QMouseEvent *event,bool down,bool motion);
    void select(QPointF position,int kind);
    void hover(QPointF position,Qt::KeyboardModifiers modifiers);
    QRgb color(quint32 code) const;
    void block(QPainter &p,const QRect &box,quint32 ch,QColor ink) const;
    QPointer<SshSession> link;
    quint32 shell=0;
    TermPicture shown,next; // What is on the screen, and room for the one after it.
    QVector<QRgb> colors;
    QFont face,bold,italic,both;
    QSize cell{8,16};
    int size=13,ascent=12,wheel=0,clicks=0;
    bool open=false,blink=true,selecting=false,stale=false,following=false;
    Qt::MouseButton pressed=Qt::NoButton;
    QPoint last{-1,-1};
    QPointF pull;
    qint64 clickedAt=0;
    QString composing;
    QBasicTimer blinker,frame,puller;
};
}
