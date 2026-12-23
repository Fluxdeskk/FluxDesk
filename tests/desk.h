#pragma once
// Renders a believable desktop in memory: an editor, a web page, a sheet of
// figures, photographs, menus and a playing video, drawn with real fonts.
// Benchmarks and tests use it in place of capturing anyone's screen.
#include "weave.h"
#include <QAbstractTextDocumentLayout>
#include <QFile>
#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QRegularExpression>
#include <QTextDocument>
#include <cmath>
#include <random>
#include <vector>

class Desk {
public:
    enum Window { Editor, Browser, Sheet, Photos };
    explicit Desk(QSize size={1920,1080},const QString &root=QString(),bool systemPhotos=false)
        : screen(size,QImage::Format_RGB32) {
        wallpaper=photo(systemPhotos?"img0.jpg":QString(),size,3);
        for (int i=0;i<6;++i)
            pictures.push_back(photo(systemPhotos?QStringList{"img4.jpg","img2.jpg","img3.jpg"}[i%3]:QString(),{960,540},11+i));
        code=QFont("Consolas");code.setPixelSize(15);code.setFixedPitch(true);code.setStyleHint(QFont::Monospace);
        ui=QFont("Segoe UI");ui.setPixelSize(13);
        source=read(root+"/src/link.cpp").split('\n');
        if (source.size()<200) {
            source.clear();
            for (int i=0;i<700;++i)
                source << QString("%1if (frame[%2].width > limit) return update(\"row %3\", index + %4); // step %5")
                              .arg(QString(4*(i%5),' ')).arg(i%17).arg(i).arg(i*7%113).arg(i%9);
        }
        source=source.mid(0,700);
        article=read(root+"/guides/desktop.md");
        if (article.size()<4000) {
            article.clear();
            for (int i=0;i<90;++i)
                article+=QString("## Section %1\n\nA remote desktop shows mostly text, and text repeats. Paragraph %1 "
                                 "describes setting %2 with a value of %3 and links to the [next step](x).\n\n* Item %4\n* Item %5\n\n")
                             .arg(i).arg(i*31%97).arg(i*i%1009).arg(i*3).arg(i*5);
        }
        renderCode();renderPage();renderSheet();renderPhotos();
        show(Editor);
    }
    const QImage &frame() const {return screen;}
    weave::View view() const {return {screen.constBits(),screen.width(),screen.height(),int(screen.bytesPerLine())};}
    std::vector<weave::Box> takeDamage() {return std::exchange(damage,{});}
    QRect client() const {
        return current==Editor ? QRect(220,64,screen.width()-220,screen.height()-64-22-bar) :
               QRect(0,82,screen.width(),screen.height()-82-bar);
    }
    QPoint caret() const {return {caretX,caretY()};}
    int advance() const {return QFontMetrics(code).horizontalAdvance('M');}
    Window window() const {return current;}
    // Alt+Tab between maximized windows.
    void show(Window next) {
        current=next;film={};
        QPainter p(&screen);
        const int w=screen.width(),h=screen.height();
        p.setFont(ui);
        if (next==Editor) {
            p.fillRect(0,0,w,32,QColor("#3c3c3c"));
            text(p,{12,0,w,32},"File   Edit   Selection   View   Go   Run   Terminal   Help","#cccccc");
            p.fillRect(0,32,w,32,QColor("#252526"));p.fillRect(220,32,170,32,QColor("#1e1e1e"));
            text(p,{240,32,150,32},"link.cpp    ×","#ffffff");text(p,{410,32,150,32},"stream.cpp","#969696");
            p.fillRect(0,64,220,h-64,QColor("#252526"));
            const QStringList files{"EXPLORER","  docs","  guides","  lib","    weave","  net","  packaging","  src","    audio.cpp",
                "    browser.cpp","    camera.cpp","    clipboard.cpp","    design.cpp","    folder.cpp","    home.cpp","    link.cpp",
                "    link.h","    main.cpp","    media.cpp","    model.h","    portal.cpp","    stream.cpp","    viewer.cpp","  tests"};
            for (int i=0;i<files.size();++i) {
                if (i==15) p.fillRect(0,70+i*22,220,22,QColor("#37373d"));
                text(p,{14,70+i*22,200,22},files[i],"#cccccc");
            }
            p.fillRect(0,h-bar-22,w,22,QColor("#007acc"));
            text(p,{12,h-bar-22,w,22},"main*    0 errors  0 warnings                Ln 214, Col 37    Spaces: 4    UTF-8    LF    C++","#ffffff");
        } else {
            p.fillRect(0,0,w,40,QColor("#dee1e6"));p.fillRect(8,6,240,34,Qt::white);
            const QString title=next==Browser?"FluxDesk guide":next==Sheet?"Budget 2026.xlsx":"Photos";
            text(p,{24,6,220,34},title+"      ×","#202124");
            p.fillRect(0,40,w,42,Qt::white);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);p.setBrush(QColor("#f1f3f4"));p.drawRoundedRect(120,46,w-320,30,15,15);
            p.setRenderHint(QPainter::Antialiasing,false);
            text(p,{140,46,700,30},"https://example.org/"+title.toLower().replace(' ','-'),"#5f6368");
            text(p,{16,40,90,42},"←   →   ⟳","#5f6368");
        }
        taskbar(p);
        p.end();
        paintClient();
        touch(screen.rect());
    }
    // Content moves by whole pixels, as it does in browsers and editors.
    void scroll(int dy) {
        auto &at=offset[current];
        const int limit=qMax(0,strip[current].height()-client().height());
        const int next=qBound(0,at+dy,limit);
        if (next==at) return;
        at=next;paintClient();touch(client());
    }
    int position() const {return offset[current];}
    // One character in the editor, with a bar caret and syntax colour.
    void type(QChar c) {
        const QFontMetrics fm(code);
        const int y=caretRow*line,adv=fm.horizontalAdvance('M');
        QPainter p(&strip[Editor]);p.setFont(code);
        if (c=='\n') {
            p.fillRect(caretX-client().x(),y,2,line,QColor("#1e1e1e"));
            p.end();
            const QRect old(caretX,caretY(),4,line);
            ++caretRow;caretX=client().x()+gutter+adv*8;
            paintClient();touch(old.united({client().x(),caretY(),client().width(),line}));
            return;
        }
        const int x=caretX-client().x();
        p.fillRect(x,y,adv+2,line,QColor("#1e1e1e"));
        if (c=='\b') {
            p.fillRect(x-adv,y,adv+2,line,QColor("#1e1e1e"));
            p.fillRect(x-adv,y,2,line,QColor("#aeafad"));
            p.end();caretX-=adv;
            paintClient();touch({caretX,caretY(),2*adv+2,line});
            return;
        }
        p.setPen(QColor("#d4d4d4"));p.drawText(QPoint(x,y+fm.ascent()+2),QString(c));
        p.fillRect(x+adv,y,2,line,QColor("#aeafad"));p.end();
        const QRect area(caretX,caretY(),adv+2,line);
        caretX+=adv;
        paintClient();touch(area);
    }
    // Put the caret on a blank line in view.
    void startTyping() {
        if (current!=Editor) show(Editor);
        caretRow=(offset[Editor]+client().height()/2)/line;
        QPainter p(&strip[Editor]);
        p.fillRect(gutter,caretRow*line,strip[Editor].width()-gutter,3*line,QColor("#1e1e1e"));p.end();
        caretX=client().x()+gutter+QFontMetrics(code).horizontalAdvance('M')*4;
        paintClient();touch(client());
    }
    void openMenu(QPoint at) {
        menuArea=QRect(at,QSize(260,300));
        under=screen.copy(menuArea);
        QPainter p(&screen);p.setFont(ui);
        p.fillRect(menuArea,QColor("#f9f9f9"));p.setPen(QColor("#c8c8c8"));p.drawRect(menuArea.adjusted(0,0,-1,-1));
        const QStringList items{"Cut","Copy","Paste","Select all","Find…","Replace…","Go to definition","Rename symbol","Format document","Command palette…"};
        for (int i=0;i<items.size();++i) text(p,{at.x()+36,at.y()+4+i*29,200,29},items[i],"#1b1b1b");
        touch(menuArea);
    }
    void hoverMenu(int item) {
        QPainter p(&screen);p.setFont(ui);
        const QRect row(menuArea.x()+4,menuArea.y()+4+item*29,menuArea.width()-8,29);
        p.fillRect(row,QColor("#e5f1fb"));
        touch(row);
    }
    void closeMenu() {
        QPainter(&screen).drawImage(menuArea.topLeft(),under);
        touch(menuArea);
    }
    // Drag a smaller window across the wallpaper.
    void drag(QPoint at) {
        const QSize size(900,600);
        if (floating.isNull()) {
            floating=screen.copy(QRect(QPoint(220,32),size));
            QPainter p(&floating);p.fillRect(0,0,size.width(),32,QColor("#2b579a"));p.setFont(ui);
            text(p,{12,0,400,32},"Notes","#ffffff");p.end();
            screen=wallpaper.copy();QPainter q(&screen);taskbar(q);touch(screen.rect());
            dragged=QRect(at,size);
        }
        const QRect next(at,size);
        QPainter p(&screen);
        p.drawImage(dragged.topLeft(),wallpaper,dragged);
        p.drawImage(next.topLeft(),floating);
        touch(dragged.united(next));dragged=next;
    }
    // Natural motion: a slow pan and zoom over a photograph with film grain.
    void video(int n,QRect area={480,200,960,540}) {
        const double t=n/60.0,zoom=1.15+0.1*std::sin(t*0.9);
        const QSizeF crop(area.width()/zoom,area.height()/zoom);
        const QPointF at((area.width()-crop.width())*(0.5+0.45*std::sin(t*1.3)),
                         (area.height()-crop.height())*(0.5+0.45*std::cos(t*0.8)));
        QPainter p(&screen);p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRectF(area),pictures[0],QRectF(at,crop));p.end();
        std::minstd_rand rng(unsigned(n)+1);
        for (int y=area.top();y<=area.bottom();++y) {
            auto *row=reinterpret_cast<QRgb *>(screen.scanLine(y));
            unsigned r=unsigned(rng());
            for (int x=area.left();x<=area.right();++x) {
                r=r*1664525u+1013904223u;
                const int d=int(r>>30)-1;
                const QRgb c=row[x];
                row[x]=qRgb(qBound(0,qRed(c)+d,255),qBound(0,qGreen(c)+d,255),qBound(0,qBlue(c)+d,255));
            }
        }
        film=screen.copy(area);filmArea=area;
        touch(area);
    }
    static QImage photo(const QString &file,QSize size,unsigned seed) {
        if (!file.isEmpty()) {
            QImage im("C:/Windows/Web/Wallpaper/Windows/"+file);
            if (!im.isNull()) return im.scaled(size,Qt::IgnoreAspectRatio,Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
        }
        // Several octaves of smoothed noise under a light gradient.
        std::mt19937 rng(seed);
        std::vector<float> sum(size_t(size.width())*size.height()*3);
        for (int octave=0;octave<7;++octave) {
            const int cell=256>>octave;
            const int gw=size.width()/cell+2,gh=size.height()/cell+2;
            std::vector<float> grid(size_t(gw)*gh*3);
            for (auto &v:grid) v=float(rng()%2001)/1000.f-1.f;
            const float gain=70.f/float(1<<octave);
            for (int y=0;y<size.height();++y) for (int x=0;x<size.width();++x) {
                const int gx=x/cell,gy=y/cell;
                const float fx=float(x%cell)/cell,fy=float(y%cell)/cell;
                for (int c=0;c<3;++c) {
                    auto g=[&](int i,int j){return grid[(size_t(j)*gw+i)*3+c];};
                    const float a=g(gx,gy)*(1-fx)+g(gx+1,gy)*fx,b=g(gx,gy+1)*(1-fx)+g(gx+1,gy+1)*fx;
                    sum[(size_t(y)*size.width()+x)*3+c]+=gain*(a*(1-fy)+b*fy);
                }
            }
        }
        QImage im(size,QImage::Format_RGB32);
        for (int y=0;y<size.height();++y) {
            auto *row=reinterpret_cast<QRgb *>(im.scanLine(y));
            for (int x=0;x<size.width();++x) {
                const float *v=&sum[(size_t(y)*size.width()+x)*3];
                const float base=90.f+80.f*y/size.height();
                auto b=[](float f){return qBound(0,int(f),255);};
                row[x]=qRgb(b(base+v[0]),b(base+v[1]*0.8f+v[0]*0.4f),b(base+20+v[2]*0.7f+v[0]*0.4f));
            }
        }
        return im;
    }
private:
    static constexpr int bar=48,line=19,gutter=64;
    static QString read(const QString &path) {
        QFile f(path);
        return f.open(QFile::ReadOnly) ? QString::fromUtf8(f.readAll()).remove('\r') : QString();
    }
    static void text(QPainter &p,QRect area,const QString &s,const char *color) {
        p.setPen(QColor(color));p.drawText(area,Qt::AlignVCenter|Qt::AlignLeft|Qt::TextSingleLine,s);
    }
    void touch(QRect r) {
        r&=screen.rect();
        if (!r.isEmpty()) damage.push_back({r.x(),r.y(),r.width(),r.height()});
    }
    int caretY() const {return client().y()+caretRow*line-offset[Editor];}
    void paintClient() {
        const QRect area=client();
        QPainter p(&screen);
        p.drawImage(area.topLeft(),strip[current],QRect(0,offset[current],area.width(),area.height()));
        // A player stays in front of the window behind it.
        if (!film.isNull()) p.drawImage(filmArea.topLeft(),film);
        if (current==Editor || current==Photos) return;
        // A scroll bar is the one part of a scrolled page that doesn't move with it.
        const int track=area.height(),total=strip[current].height();
        p.fillRect(area.right()-13,area.y(),14,track,QColor("#f8f8f8"));
        p.fillRect(area.right()-10,area.y()+int(qint64(offset[current])*track/total),8,qMax(30,int(qint64(track)*track/total)),QColor("#b0b0b0"));
    }
    void taskbar(QPainter &p) {
        const int y=screen.height()-bar;
        p.fillRect(0,y,screen.width(),bar,QColor("#eef2f7"));
        p.setFont(ui);p.setRenderHint(QPainter::Antialiasing);
        const char *colors[]{"#0078d4","#ffb900","#107c10","#d83b01","#5c2d91","#008272","#e3008c","#4a5459"};
        for (int i=0;i<8;++i) {
            p.setPen(Qt::NoPen);p.setBrush(QColor(colors[i]));
            p.drawRoundedRect(screen.width()/2-200+i*50,y+10,28,28,6,6);
        }
        p.setRenderHint(QPainter::Antialiasing,false);
        text(p,{screen.width()-96,y+4,90,20},"10:42 AM","#1b1b1b");text(p,{screen.width()-96,y+22,90,20},"19/12/2026","#1b1b1b");
    }
    void renderCode() {
        const int w=client().width();
        auto &s=strip[Editor];
        s=QImage(w,int(source.size())*line,QImage::Format_RGB32);s.fill(QColor("#1e1e1e"));
        QPainter p(&s);p.setFont(code);
        const QFontMetrics fm(code);
        static const QRegularExpression token(
            R"((//.*$)|("(?:[^"\\]|\\.)*")|\b(if|else|return|for|while|const|auto|void|int|bool|case|switch|static|constexpr|namespace|struct|class|using|template)\b|(\b\d+\b))");
        for (int i=0;i<source.size();++i) {
            const int y=i*line+fm.ascent()+2;
            const QString row=source[i];
            p.setPen(QColor("#858585"));p.drawText(QPoint(gutter-18-fm.horizontalAdvance(QString::number(i+1)),y),QString::number(i+1));
            int at=0;
            auto put=[&](const QString &part,const char *color){
                p.setPen(QColor(color));p.drawText(QPoint(gutter+fm.horizontalAdvance('M')*at,y),part);at+=int(part.size());
            };
            int last=0;
            for (auto it=token.globalMatch(row);it.hasNext();) {
                const auto m=it.next();
                put(row.mid(last,m.capturedStart()-last),"#d4d4d4");
                put(m.captured(),m.capturedStart(1)>=0?"#6a9955":m.capturedStart(2)>=0?"#ce9178":m.capturedStart(3)>=0?"#569cd6":"#b5cea8");
                last=int(m.capturedEnd());
            }
            put(row.mid(last),"#d4d4d4");
        }
    }
    void renderPage() {
        const int w=screen.width(),column=qMin(920,w-160);
        QTextDocument doc;
        QFont body("Segoe UI");body.setPixelSize(16);
        doc.setDefaultFont(body);doc.setMarkdown(article);doc.setTextWidth(column);
        const int h=qMin(16000,int(doc.size().height())+80);
        auto &s=strip[Browser];
        s=QImage(w,h,QImage::Format_RGB32);s.fill(Qt::white);
        QPainter p(&s);p.translate((w-column)/2,40);
        QAbstractTextDocumentLayout::PaintContext context;
        context.palette.setColor(QPalette::Text,QColor("#202124"));
        doc.documentLayout()->draw(&p,context);
    }
    void renderSheet() {
        const int w=screen.width(),rows=400,h=22,cw=88;
        auto &s=strip[Sheet];
        s=QImage(w,rows*h,QImage::Format_RGB32);s.fill(Qt::white);
        QPainter p(&s);QFont f("Calibri");f.setPixelSize(15);p.setFont(f);
        std::mt19937 rng(5);
        p.fillRect(0,0,44,rows*h,QColor("#f3f2f1"));
        for (int r=0;r<rows;++r) {
            p.setPen(QColor("#d9d9d9"));p.drawLine(0,r*h,w,r*h);
            p.setPen(QColor("#444444"));p.drawText(QRect(0,r*h,38,h),Qt::AlignVCenter|Qt::AlignRight,QString::number(r+1));
            p.setPen(QColor("#111111"));
            for (int c=0;44+c*cw<w;++c) {
                const auto v=rng();
                const QString cell=c==0?QString("Item %1").arg(1000+r):QString::number((v%1000000)/100.0,'f',2);
                p.drawText(QRect(44+c*cw+4,r*h,cw-8,h),Qt::AlignVCenter|(c?Qt::AlignRight:Qt::AlignLeft),cell);
            }
        }
        p.setPen(QColor("#d9d9d9"));
        for (int c=0;44+c*cw<w;++c) p.drawLine(44+c*cw,0,44+c*cw,rows*h);
    }
    void renderPhotos() {
        const int w=screen.width(),cell=(w-80)/3,h=cell*9/16;
        auto &s=strip[Photos];
        s=QImage(w,4*(h+50)+40,QImage::Format_RGB32);s.fill(Qt::white);
        QPainter p(&s);p.setFont(ui);p.setRenderHint(QPainter::SmoothPixmapTransform);
        for (int i=0;i<12;++i) {
            const QRect r(20+(i%3)*(cell+20),20+(i/3)*(h+50),cell,h);
            p.drawImage(r,pictures[size_t(i*5+i/3)%pictures.size()],QRect(i*13,i*7,860,484));
            text(p,{r.x(),r.bottom()+4,cell,24},QString("IMG_%1.jpg   ·   4032 × 3024   ·   %2 MB").arg(4100+i).arg(2.1+i*0.3,0,'f',1),"#444444");
        }
    }
    QImage screen,wallpaper,under,floating,film,strip[4];
    std::vector<QImage> pictures;
    std::vector<weave::Box> damage;
    QFont code,ui;
    QStringList source;
    QString article;
    QRect menuArea,dragged,filmArea;
    Window current=Editor;
    int offset[4]{},caretX=0,caretRow=0;
};
