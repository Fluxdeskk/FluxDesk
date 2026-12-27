#include "filedrag.h"
#include "collaboration.h"
#include "design.h"
#include "dropfolder.h"
#include "language.h"
#include "log.h"
#include "screenmap.h"
#include "tabwindow.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QLabel>
#include <QPainter>
#include <QScreen>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace flux {
namespace {
// What the pointer carries, and where it goes when the button comes up.
class Note final : public QWidget {
    QLabel *what,*where;
public:
    Note():QWidget(nullptr,Qt::ToolTip|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|
                           Qt::WindowTransparentForInput|Qt::WindowDoesNotAcceptFocus) {
        setObjectName("fileDrag");
        setAttribute(Qt::WA_ShowWithoutActivating);setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_MacAlwaysShowToolWindow);
        auto *rows=new QVBoxLayout(this);rows->setContentsMargins(12,8,12,9);rows->setSpacing(2);
        for (auto **line:{&what,&where}) {
            *line=new QLabel;(*line)->setTextFormat(Qt::PlainText);rows->addWidget(*line);
        }
        what->setFont(ui::font(13,QFont::DemiBold));where->setFont(ui::font(12));
    }
    void put(const QString &carried,const QString &target,QPoint at) {
        const auto &c=ui::colors();
        for (auto *line:{what,where}) {
            auto pal=line->palette();
            pal.setColor(QPalette::WindowText,line==what?c.ink:c.muted);
            line->setPalette(pal);
        }
        const auto name=what->fontMetrics().elidedText(carried,Qt::ElideMiddle,ui::dp(300));
        if (what->text()!=name || where->text()!=target) {what->setText(name);where->setText(target);adjustSize();}
        // Beside the pointer and on its monitor, never under it.
        auto place=at+QPoint(18,20);
        if (const auto *screen=QApplication::screenAt(at)) {
            const auto area=screen->geometry();
            if (place.x()+width()>area.right()) place.setX(at.x()-14-width());
            if (place.y()+height()>area.bottom()) place.setY(at.y()-14-height());
        }
        move(place);
        if (!isVisible()) {show();raise();}
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(),ui::colors().raised);
        p.setPen(ui::colors().edge);p.drawRect(rect().adjusted(0,0,-1,-1));
    }
};
}
FileDrag::FileDrag()=default;
FileDrag &FileDrag::here() {
    static QPointer<FileDrag> one;
    if (!one) {one=new FileDrag;one->setParent(qApp);}
    return *one;
}
void FileDrag::begin(Collaboration *from) {
    end();
    if (!from || !from->canFetch()) return;
    source=from;looked.invalidate();
    connect(from,&Collaboration::dragFound,this,[this](int files,const QString &first){
        if (state!=State::Asked && state!=State::Files) return;
        caught=false; // It says each time when it is safe.
        // The button is up here, and where they go is known. If it lost the
        // drag, the drag there ends with Escape, see part().
        if (parting && state==State::Files) return;
        state=files>0?State::Files:State::Nothing;
        count=files;name=first;
        if (parting) {
            // The button is up already, and waited for this.
            if (state==State::Files) return deliver(place);
            end();
            emit released(false);
        } else if (state==State::Files && out) show(QCursor::pos());
        else hide();
    });
    connect(from,&QObject::destroyed,this,[this]{hide();state=State::Idle;caught=edge=out=parting=false;});
    connect(from,&Collaboration::fileActionChanged,this,[this,from](const QString &action){if (action.isEmpty()) withdraw(from);});
    connect(from,&Collaboration::dragReady,this,[this]{
        caught=true;
        if (!parting || state!=State::Files) return;
        state=State::Idle; // The window there stays for the drop.
        end();
        emit released(true);
    });
}
void FileDrag::end() {
    hide();
    if (source) {
        source->disconnect(this);
        // After a drop the window there still takes the files.
        if (state==State::Asked || state==State::Files) source->letDrag();
    }
    source.clear();state=State::Idle;name.clear();count=0;
    caught=edge=out=parting=false;
}
void FileDrag::withdraw(const Collaboration *from) {
    if (!source || source!=from) return;
    const bool carried=state==State::Asked || state==State::Files;
    state=State::Idle; // It cannot be told to take its window away either.
    end();
    if (carried) emit withdrawn(from);
}
void FileDrag::ask() {
    state=State::Asked;caught=false;
    source->askDrag();
}
bool FileDrag::moved(QPoint global,bool outside,bool pushing) {
    if (!source || parting) return false;
    if (outside || !pushing) edge=false;
    if (!outside && !edge) {
        if (std::exchange(out,false)) {
            hide();
            if (state==State::Asked || state==State::Files) source->letDrag();
            state=State::Idle;caught=false;
        }
        return false;
    }
    if (!std::exchange(out,true)) ask();
    if (state!=State::Files) return false;
    show(global);
    return true;
}
bool FileDrag::covered(QPoint global,bool now) {
    if (!source) return false;
    if (now || !looked.isValid() || looked.elapsed()>40) {
        hidden=!ownWindowAt(desktopPoint(global));
        looked.start();
    }
    return hidden;
}
void FileDrag::pushed(QPoint global) {
    if (!source || out) return;
    edge=true;
    moved(global,false,true);
}
FileDrag::Drop FileDrag::dropped(QPoint global,bool outside) {
    place=global;spot=desktopPoint(global);
    if (source && (outside || edge) && (state==State::Asked || state==State::Files)) {
        hide();
        if (state==State::Files) {
            deliver(global);
            if (caught) {state=State::Idle;end();return Drop::Yes;}
        }
        parting=true;
        return Drop::Later;
    }
    end();
    return Drop::No;
}
// The display there. The tab of another computer stands for it as well.
Viewer *FileDrag::displayAt(QPoint global) const {
    if (auto *there=Viewer::at(global)) return there;
    const auto *tabs=qobject_cast<TabWindow *>(QApplication::topLevelAt(global));
    auto *tab=tabs?tabs->tabAt(global):nullptr;
    return tab && Collaboration::of(tab)!=source?tab:nullptr;
}
ViewingSession *FileDrag::sessionAt(QPoint global,QPoint spot) const {
    auto *window=displayAt(global);
    if (!window || !ownWindowAt(spot)) return nullptr;
    for (auto *session:ScreenMap::here().sessions()) if (session->windows().contains(window)) return session;
    return nullptr;
}
void FileDrag::deliver(QPoint global) {
    if (!source) return;
    auto *window=edge?nullptr:displayAt(global);
    auto *session=edge?nullptr:sessionAt(global,spot);
    auto *other=session?Collaboration::of(window):nullptr;
    if (session) {
        // The picture there shows the folder, so that computer looks what it is.
        // A tab stands for the whole computer, and in full screen it lies over the picture.
        const bool picture=Viewer::at(global)==window;
        if (other && other!=source && other->takesFiles()) source->takeDrag(other,picture?other->placeAt(window,window->mapFromGlobal(global)):quint8(0));
        else source->say(tr("%1 does not accept files in this session.").arg(session->name()));
    } else if (edge) source->takeDrag(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
    else source->takeDrag(spot);
    qCInfo(lcFiles)<<"Files dragged out of a session:"<<count<<(session?"for another session.":edge?"for the desktop, at the edge of the monitor.":"for this computer.");
}
void FileDrag::show(QPoint global) {
    if (!note) note=new Note;
    const auto what=count==1 && !name.isEmpty()?name:tr("%1 items").arg(count);
    QString target;
    if (edge) target=tr("Release to copy to the desktop of this computer");
    else if (auto *session=sessionAt(global,desktopPoint(global))) {
        const auto *other=Collaboration::of(displayAt(global));
        target=(other && other->takesFiles()?tr("Copy to %1"):tr("%1 does not accept files")).arg(session->name());
    } else target=tr("Copy to this computer");
    static_cast<Note *>(note.data())->put(what,target,global);
    if (!std::exchange(arrow,true)) QApplication::setOverrideCursor(Qt::DragCopyCursor);
}
void FileDrag::hide() {
    if (note) note->hide();
    if (std::exchange(arrow,false)) QApplication::restoreOverrideCursor();
}
}
