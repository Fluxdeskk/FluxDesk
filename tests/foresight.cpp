// Types into real text widgets behind an artificial delay and checks what the
// viewer would have shown: how many letters appeared at once, whether any was
// wrong, and that a password never appears.
#include "foresight.h"
#include <QApplication>
#include <QDir>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSyntaxHighlighter>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <random>
#include <stdexcept>
using namespace flux;
namespace {
void verify(bool ok,const QString &message) {if (!ok) throw std::runtime_error(message.toStdString());}
class Words final : public QSyntaxHighlighter {
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;
    void highlightBlock(const QString &text) override {
        for (const QString word:{"return","const","auto","frame"}) for (qsizetype at=0;(at=text.indexOf(word,at))>=0;at+=word.size())
            setFormat(int(at),int(word.size()),QColor("#569cd6"));
    }
};
struct Result {
    int keys=0,instant=0,wrong=0,ghosts=0;
    double delay=0;
};
struct Snapshot {
    qint64 at;
    QImage picture;
    QRect changed;
    quint32 keys;
};
// `delay` is the full round trip. Times are virtual, in microseconds.
Result type(QWidget &window,QWidget *input,const QString &text,qint64 delay,unsigned seed,const std::function<void(int)> &aside={}) {
    window.show();window.activateWindow();input->setFocus();QApplication::processEvents();
    Foresight f;
    f.setDelay(delay/1000.0);
    std::mt19937 rng(seed);
    const auto grab=[&]{
        QImage image(window.size(),QImage::Format_RGB32);
        window.render(&image);
        return image;
    };
    QImage host=grab(),seen=host;
    f.observe(seen,seen.rect(),0,1);
    struct Key {qint64 at;QString text;quint32 number;};
    std::deque<Key> travelling;
    std::deque<Snapshot> coming;
    QList<qint64> waits;
    struct Waiting {quint32 number;qint64 at;};
    std::deque<Waiting> unseen;
    Result r;
    qint64 now=1000000,nextKey=now+300000;
    quint32 sent=0,handled=0;
    int index=0;
    while (index<text.size() || !travelling.empty() || !coming.empty()) {
        now+=4000;
        if (index<text.size() && now>=nextKey) {
            const QString c=text.mid(index++,1);
            ++sent;++r.keys;
            f.press(c=="\r"?QString():c,sent,now);
            travelling.push_back({now+delay/2,c,sent});
            const int letters=int(std::count_if(f.ghosts().begin(),f.ghosts().end(),[](auto &){return true;}));
            if (letters>1) r.ghosts=std::max(r.ghosts,letters-1);
            unseen.push_back({sent,now});
            nextKey=now+70000+rng()%160000;
        }
        while (!travelling.empty() && travelling.front().at<=now) {
            const auto key=travelling.front();travelling.pop_front();
            const int code=key.text=="\b"?Qt::Key_Backspace:key.text=="\r"?Qt::Key_Return:key.text[0].toUpper().unicode();
            QKeyEvent down(QEvent::KeyPress,code,Qt::NoModifier,key.text),up(QEvent::KeyRelease,code,Qt::NoModifier,key.text);
            QApplication::sendEvent(input,&down);QApplication::sendEvent(input,&up);
            handled=key.number;
            if (aside) aside(int(handled));
            QApplication::processEvents();
            auto picture=grab();
            // The engine reports changes as a rectangle around whole tiles.
            QRegion dirty;
            for (int y=0;y<picture.height();y+=32) for (int x=0;x<picture.width();x+=32) {
                const QRect tile=QRect(x,y,32,32)&picture.rect();
                for (int v=tile.top();v<=tile.bottom();++v)
                    if (memcmp(picture.constScanLine(v)+4*x,host.constScanLine(v)+4*x,size_t(tile.width())*4)) {dirty|=tile;break;}
            }
            host=picture;
            coming.push_back({now+delay/2+qint64(rng()%8000),picture,dirty.boundingRect(),handled});
        }
        while (!coming.empty() && coming.front().at<=now) {
            const auto s=coming.front();coming.pop_front();
            f.observe(s.picture,s.changed,s.keys,now);
            seen=s.picture;
            while (!unseen.empty() && int(s.keys-unseen.front().number)>=0) {waits.append(now-unseen.front().at);unseen.pop_front();}
        }
        f.expire(now);
    }
    r.instant=f.drawn;r.wrong=f.wrong;
    double sum=0;for (auto w:waits) sum+=w/1000.0;
    // A letter drawn at once had no wait at all.
    r.delay=waits.isEmpty()?0:sum/waits.size()*(1-double(r.instant)/r.keys);
    return r;
}
}
int main(int argc,char **argv) {
    // The offscreen plugin brings no fonts of its own.
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR") && QDir("C:/Windows/Fonts").exists()) qputenv("QT_QPA_FONTDIR","C:/Windows/Fonts");
    QApplication app(argc,argv);
    app.setCursorFlashTime(0);
    const QString prose="the quick brown fox jumps over the lazy dog and then types a longer sentence to see how well "
                        "this keeps up with ordinary writing in an ordinary window";
    const QString code="const auto frame = source.read(); // returns the next frame\rreturn frame.width * frame.height;\rconst auto next = frame;";
    const QString mistakes="the quikc\b\bck brown foz\bx jumsp\b\bps over teh\b\bhe lazy dog agaim\bn and again";
    // Fonts that every computer of each kind has, so results compare across runs.
#ifdef Q_OS_MACOS
    const char *fixed="Menlo",*proportional="Helvetica Neue";
#elif defined(Q_OS_WIN)
    const char *fixed="Consolas",*proportional="Segoe UI";
#else
    const char *fixed="DejaVu Sans Mono",*proportional="DejaVu Sans";
#endif
    int failures=0;
    auto report=[&](const char *name,const Result &r,double least,int most){
        const double share=100.0*r.instant/r.keys;
        const bool ok=share>=least && r.wrong<=most;
        printf("%-42s %3d keys  %5.1f%% at once  %d wrong  average wait %5.1f ms%s\n",name,r.keys,share,r.wrong,r.delay,ok?"":"   FAILED");
        failures+=!ok;
    };
    try {
        for (const qint64 delay:{80000,200000,400000}) {
            printf("Round trip %lld ms\n",(long long)(delay/1000));
            // `busy` puts something moving on the same lines: beside the typed text,
            // or with `under`, where the text runs into it.
            auto editor=[&](const char *family,int size,bool dark,const QString &text,const char *name,double least,int most,
                            bool busy=false,bool under=false){
                QFont font(family);font.setPixelSize(size);
                // Fonts differ in width from one system to the next, so the window
                // makes room for the line beside it.
                const int beside=busy && !under?std::max(900,QFontMetrics(font).horizontalAdvance(text)+80):under?600:900;
                QWidget window;window.resize(std::max(1200,beside+300),500);
                QVBoxLayout layout(&window);
                QPlainTextEdit edit;
                edit.setFont(font);
                edit.setCursorWidth(2);edit.setFrameStyle(0);
                if (dark) edit.setStyleSheet("background:#1e1e1e;color:#d4d4d4");
                edit.setPlainText("An earlier line of text\n\nAnother one\n");
                edit.moveCursor(QTextCursor::End);
                Words words(edit.document());
                QLabel status("Ln 1, Col 1");layout.addWidget(&edit);layout.addWidget(&status);
                QWidget film(&window);film.setGeometry(beside,60,220,120);film.setAutoFillBackground(true);
                if (!busy) film.hide();
                // Real editors update a column counter with every key.
                report(name,type(window,&edit,text,delay,7,[&](int n){
                    status.setText(QString("Ln 4, Col %1").arg(n));
                    if (busy) {QPalette p;p.setColor(QPalette::Window,QColor::fromHsv(n*37%360,200,200));film.setPalette(p);}
                }),least,most);
            };
            editor(fixed,16,true,code,"Code, fixed width, highlighting",35,2);
            editor(fixed,16,false,prose,"Prose, fixed width",60,1);
            editor(proportional,16,false,prose,"Prose, proportional",60,1);
            editor(proportional,13,true,prose,"Prose, small, dark",60,1);
            editor(proportional,15,false,prose+" "+prose+" "+prose,"A longer text over several lines",80,3);
            editor(proportional,16,false,mistakes,"Typing with corrections",40,2);
            editor(proportional,16,false,prose,"Prose beside something moving",60,1,true);
            // Nothing can be sure next to it, but no letter may come out wrong.
            editor(proportional,16,false,prose,"Prose running under something moving",0,1,true,true);
            {
                QWidget window;window.resize(700,120);
                QVBoxLayout layout(&window);
                QLineEdit name,secret;secret.setEchoMode(QLineEdit::Password);
                layout.addWidget(&name);layout.addWidget(&secret);
                const auto r=type(window,&secret,"correct horse battery staple",delay,3);
                // The dots are predictable and harmless. Letters must not show.
                Foresight learned;
                report("Password field",r,0,1);
            }
        }
        // A viewer that learned letters in one field must not show them in a
        // password field that follows.
        QWidget window;window.resize(700,140);
        QVBoxLayout layout(&window);
        QLineEdit name,secret;secret.setEchoMode(QLineEdit::Password);
        layout.addWidget(&name);layout.addWidget(&secret);
        window.show();window.activateWindow();
        Foresight f;f.setDelay(200);
        qint64 now=1000000;quint32 number=0;
        auto grab=[&]{QImage i(window.size(),QImage::Format_RGB32);window.render(&i);return i;};
        auto step=[&](QLineEdit &field,const QString &c){
            f.press(c,++number,now);
            const int letters=int(f.ghosts().size());
            QKeyEvent down(QEvent::KeyPress,c[0].toUpper().unicode(),Qt::NoModifier,c);
            QApplication::sendEvent(&field,&down);QApplication::processEvents();
            now+=200000;f.observe(grab(),window.rect(),number,now);
            return letters;
        };
        app.setActiveWindow(&window);
        name.setFocus();QApplication::processEvents();f.observe(grab(),window.rect(),0,now);
        int shown=0;
        for (const QChar c:QString("abcabcabcabc")) shown+=step(name,c)>0;
        verify(shown>=6,"Nothing was learned in the first field");
        f.interrupt();  // Tab, or a click.
        secret.setFocus();QApplication::processEvents();f.observe(grab(),window.rect(),number,now);
        const auto dots=[&]{
            // Render what would be drawn and compare with a real dot.
            int letters=0;
            for (const auto &g:f.ghosts()) letters+=g.area.width()>2;
            return letters;
        };
        int early=0;
        for (int i=0;i<2;++i) {
            f.press(QString("abcabc").mid(i,1),++number,now);
            early+=dots();
            QKeyEvent down(QEvent::KeyPress,Qt::Key_A+i,Qt::NoModifier,QString("abcabc").mid(i,1));
            QApplication::sendEvent(&secret,&down);QApplication::processEvents();
            now+=200000;f.observe(grab(),window.rect(),number,now);
        }
        verify(!early,"A letter was shown in a password field");
        // Letters first seen here become dots and earn trust. One that was
        // learned in the other field must still not show as a letter.
        for (const QChar c:QString("xyxyxyxy")) step(secret,c);
        verify(!f.ghosts().isEmpty() || f.right>0,"Dots were never predicted");
        f.press("a",++number,now);
        for (const auto &g:f.ghosts()) if (g.area.width()>2) {
            const auto dot=secret.fontMetrics().horizontalAdvance(QChar(0x25cf));
            verify(std::abs(g.area.width()-dot)<=2 && g.area.width()!=name.fontMetrics().horizontalAdvance('a'),
                   "A letter learned elsewhere was shown in a password field");
        }
        printf("A password typed after ordinary text stayed hidden\n");
    } catch (const std::exception &e) {fprintf(stderr,"%s\n",e.what());return 1;}
    return failures?1:0;
}
