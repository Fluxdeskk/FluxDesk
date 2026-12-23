#pragma once
#include <QHash>
#include <QImage>
#include <QList>
#include <QRegion>
#include <QString>
#include <deque>

namespace flux {
// Shows a typed letter at once and lets the other computer confirm it later.
//
// It knows nothing about fonts or applications. It watches what each key draws
// and where the caret goes, then repeats that in the next place. Nothing is
// shown until it has been right twice in a row where the person is typing now.
// A letter learned somewhere else also waits until two such letters have come
// out as expected in this place, so a password field, which answers every key
// with the same dot, never shows one. Any click, shortcut or surprise starts
// over.
class Foresight {
public:
    struct Ghost {
        QRect area;
        QImage pixels;
    };
    // Start from what is on the screen now.
    void begin(const QImage &picture) {before=picture.copy();reset();shown.clear();}
    // A key on its way. `number` counts all keys sent in this session. `text`
    // is what it should write, "\b" for Backspace, "\x0e" for a modifier that
    // writes nothing, or empty for anything else.
    // Returns the places to repaint, as do the calls below.
    QRegion press(const QString &text,quint32 number,qint64 now);
    // Something else may have moved the caret.
    QRegion interrupt() {reset();return refresh();}
    // The true picture changed within `area`. The host had handled `keys`
    // keys when it was taken.
    QRegion observe(const QImage &picture,QRect area,quint32 keys,qint64 now);
    // Give up on predictions that nothing has confirmed.
    QRegion expire(qint64 now);
    const QList<Ghost> &ghosts() const {return shown;}
    // Predictions are pointless when the answer is as quick.
    void setDelay(double ms) {slow=ms>=35;}
    int right=0,wrong=0,drawn=0;
private:
    struct Caret {
        QRect bar;          // Empty while unknown.
        QRgb ink=0,paper=0;
    };
    struct Glyph {
        QImage pixels;
        QRgb paper=0;
        // Letters advance by fractions of a pixel. The average over many
        // whole steps finds the fraction.
        double advance=0;
        int seen=0;
        int run=0;          // Where it was last seen to be right.
    };
    struct Press {
        QString text;
        quint32 number=0;
        qint64 at=0,handled=0;
        QRect cell;         // Where it should appear. Empty if not predicted.
        QImage look;
        double advance=0;   // How far the caret moves.
        bool visible=false;
    };
    void reset();
    static QRect difference(const QImage &a,const QImage &b,QRect area);
    QList<QRect> places(const QImage &picture,QRect area) const;
    bool findCaret(const QImage &picture,QRect changed,Caret &found) const;
    bool blank(QRect area) const;
    // How far off the prediction was, in pixels, or `unlike`.
    static constexpr int unlike=99;
    int compare(const QImage &picture,const Press &press) const;
    void remember(const QString &text,const QImage &pixels,double advance,QRgb paper);
    void predict(Press &press);
    void learn(const QImage &picture,const Press &press,const Caret &next);
    QRegion refresh();
    QImage before;
    Caret caret;
    std::deque<Press> pending;
    QList<int> line;        // Widths typed since the caret was last placed.
    QHash<QString,Glyph> glyphs;
    QList<Ghost> shown;
    int trust=0;
    int run=1,proof=0;      // This place, and older letters that were right here.
    bool slow=false;
};
}
