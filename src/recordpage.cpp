#include "recordpage.h"
#include "language.h"
#include "managed.h"
#include "parts.h"
#include "recording.h"
#include "whenshown.h"
#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QStorageInfo>
#include <QUrl>
#include <QtConcurrent>

namespace flux {
using namespace parts;
RecordPage::RecordPage(QVBoxLayout *c):QObject(c->parentWidget()) {
    auto *every=new ui::Switch(QString());
    every->setObjectName("recordSessions");every->setAccessibleName(tr("Record every session"));
    every->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(every,44,30);
    every->setChecked(Recordings::automatic());
    if (Managed::locked("recordSessions")) {every->setEnabled(false);every->setToolTip(tr("Set by your workspace."));}
    c->addWidget(option(tr("Record every session"),
        tr("A video of each display starts by itself when you connect to a computer that allows it. People there see that you record."),every));
    connect(every,&QCheckBox::toggled,this,[](bool on){Recordings::setAutomatic(on);});
    first=every;
    c->addWidget(line());
    auto *change=button(tr("Change"));change->setObjectName("recordingFolder");change->setAccessibleName(tr("Change the folder for recordings"));
    c->addWidget(option(tr("Folder for recordings"),tr("Nothing in it is ever deleted by itself."),change));
    connect(change,&QPushButton::clicked,this,&RecordPage::choose);
    auto *box=frame("well");auto *r=horizontal(box,12);r->setContentsMargins(12,9,9,9);
    r->addWidget(tile(Icon::Folder,34,18));
    auto *words=column(nullptr,0,2);r->addLayout(words,1);
    place=new Elided({},"rowTitle");words->addWidget(place);
    room=label({},"subtle");words->addWidget(room);
    auto *open=button(tr("Open"),"link");open->setAccessibleName(tr("Open the folder for recordings"));r->addWidget(open);
    connect(open,&QPushButton::clicked,this,[this]{
        const auto folder=Recordings::folder();
        if (QDir().mkpath(folder)) QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        show();
    });
    c->addWidget(box);
    const auto kinds=MovieFile::kinds();
    if (kinds.size()>1) {
        c->addWidget(line());
        format=new ui::Combo;format->setObjectName("recordingFormat");format->setAccessibleName(tr("Format"));
        format->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(format,178,0);
        for (const auto kind:kinds) format->addItem(MovieFile::title(kind),int(kind));
        format->setCurrentIndex(qMax(0,format->findData(int(Recordings::kind()))));
        c->addWidget(option(tr("Format"),tr("MP4 plays everywhere. WebM is free of patents and takes more work to make."),format));
        connect(format,&QComboBox::activated,this,[this]{Recordings::setKind(MovieFile::Kind(format->currentData().toInt()));});
    } else if (kinds.first()==MovieFile::Kind::AVI) {
        c->addWidget(line());
        c->addWidget(label(tr("This edition records AVI, which needs a lot of space while something moves. The Full edition makes much smaller files."),"note"));
    }
    place->say(QDir::toNativeSeparators(Recordings::folder()));
    new WhenShown(room,this,[this]{show();},true);
}
void RecordPage::show() {
    const auto folder=Recordings::folder();
    place->say(QDir::toNativeSeparators(folder));
    // A folder on another computer can take long to answer, so the window does not wait.
    auto *search=new QFutureWatcher<double>(this);
    connect(search,&QFutureWatcherBase::finished,this,[this,search,folder]{
        search->deleteLater();
        if (folder!=Recordings::folder()) return;
        const auto free=search->result();
        room->setText(free>=0?tr("%1 GB free").arg(free,0,'f',1):tr("This folder is not there now."));
    });
    search->setFuture(QtConcurrent::run([folder]{
        // It may only be made with the first recording.
        QString there=folder;
        while (!QFileInfo::exists(there) && QFileInfo(there).absolutePath()!=there) there=QFileInfo(there).absolutePath();
        const QStorageInfo disk(there);
        return disk.isValid() && disk.isReady()?double(disk.bytesAvailable())/(1LL<<30):-1.;
    }));
}
void RecordPage::choose() {
    auto *dialog=new QFileDialog(first->window(),tr("Choose the folder for recordings"),Recordings::folder());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::Directory);dialog->setOption(QFileDialog::ShowDirsOnly);
    connect(dialog,&QFileDialog::fileSelected,this,[this](const QString &path){Recordings::setFolder(path);show();});
    dialog->open();
}
}
