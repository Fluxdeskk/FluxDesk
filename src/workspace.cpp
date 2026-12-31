#include "workspace.h"
#include "language.h"
#include "brandinfo.h"
#include "parts.h"
#include "startup.h"
#include "deviceid.h"
#include "calendar.h"
#include "recordingindex.h"
#include "browser.h"
#include "design.h"
#include "log.h"
#include "managed.h"
#include "archivequeue.h"
#include "secrettyping.h"
#include "vnc.h"
#include "secretstore.h"
#include "sshwindow.h"
#include "rdp.h"
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QMimeData>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QPlainTextEdit>
#include <QScreen>
#include <QShortcut>
#include <QUuid>
#include <QThread>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QProcess>
#ifdef _WIN32
#include <windows.h>
#endif
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStorageInfo>
#include <QStyleOptionSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QUdpSocket>
#include <QVBoxLayout>
#include <algorithm>

namespace flux {
namespace {
QLabel *caption(QString text,QString style="note") {
    auto *l=new QLabel(text);l->setObjectName(style);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);return l;
}
QPushButton *action(QLayout *layout,QString name,std::function<void()> run,QString style={}) {
    auto *b=new QPushButton(name);b->setObjectName(style);b->setAutoDefault(false);layout->addWidget(b);
    b->setCursor(Qt::PointingHandCursor);
    QObject::connect(b,&QPushButton::clicked,b,std::move(run));return b;
}
QHBoxLayout *bar(QVBoxLayout *col) {
    auto *r=new QHBoxLayout;col->addLayout(r);return r;
}
// Keep the native step targets and keyboard behavior. Fusion drops the
// step symbols when a stylesheet supplies the button backgrounds.
class NumberField final : public QSpinBox {
    void paintEvent(QPaintEvent *event) override {
        QSpinBox::paintEvent(event);
        QStyleOptionSpinBox opt;initStyleOption(&opt);
        QPainter p(this);
        auto step=[&](QStyle::SubControl part,StepEnabledFlag flag,ui::Icon icon) {
            const auto box=style()->subControlRect(QStyle::CC_SpinBox,&opt,part,this);
            const bool active=isEnabled() && opt.stepEnabled.testFlag(flag);
            const auto color=active?ui::colors().accent:ui::colors().disabled;
            p.drawPixmap(box.center()-QPoint(7,7),ui::symbol(icon,15,color));
        };
        step(QStyle::SC_SpinBoxUp,StepUpEnabled,ui::Icon::Plus);
        step(QStyle::SC_SpinBoxDown,StepDownEnabled,ui::Icon::Minus);
    }
};
QSpinBox *number(int value,int min,int max,QString suffix={}) {
    auto *s=new NumberField;s->setButtonSymbols(QAbstractSpinBox::PlusMinus);
    s->setRange(min,max);s->setSuffix(suffix);s->setValue(value);return s;
}
class Records final : public QTableWidget {
public:
    using QTableWidget::QTableWidget;
    QString emptyText;
    bool filteredOut=false;
    void paintEvent(QPaintEvent *event) override {
        QTableWidget::paintEvent(event);
        if ((rowCount() && !filteredOut) || emptyText.isEmpty()) return;
        QPainter p(viewport());p.setPen(ui::colors().muted);
        p.drawText(viewport()->rect().adjusted(10,0,-10,0),Qt::AlignCenter|Qt::TextWordWrap,
                   filteredOut?tr("No matches. Try another name or clear the filter."):emptyText);
    }
};
Records *table(QVBoxLayout *layout,QStringList labels) {
    auto *t=new Records(0,int(labels.size()));t->setHorizontalHeaderLabels(labels);
    t->verticalHeader()->hide();t->verticalHeader()->setDefaultSectionSize(35);
    t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    // Half a date says nothing, so these take what they need.
    const QStringList dates{tr("When"),tr("Expires"),tr("Last check-in"),tr("Check-in"),tr("Saved"),tr("Appointment")};
    for (int i=0;i<labels.size();++i) if (dates.contains(labels[i])) t->horizontalHeader()->setSectionResizeMode(i,QHeaderView::ResizeToContents);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);t->setShowGrid(false);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setAlternatingRowColors(true);t->setMinimumHeight(78);layout->addWidget(t,1);return t;
}
void add(QTableWidget *t,QStringList row,QVariant id) {
    const int r=t->rowCount();t->insertRow(r);
    for (int i=0;i<row.size();++i) {
        auto *item=new QTableWidgetItem(row.at(i));item->setToolTip(row.at(i));item->setData(Qt::UserRole,id);
        t->setItem(r,i,item);
    }
}
QVariant selected(QTableWidget *t) {
    auto *item=t->currentItem();
    return item && !t->isRowHidden(item->row()) ? item->data(Qt::UserRole) : QVariant();
}
QHBoxLayout *filter(QVBoxLayout *layout,Records *t,QString placeholder=tr("Search all columns")) {
    auto *box=new QLineEdit;box->setClearButtonEnabled(true);box->setPlaceholderText(placeholder);
    box->setObjectName("filter");box->setAccessibleName(placeholder);
    box->addAction(ui::glyph(ui::Icon::Search),QLineEdit::LeadingPosition);
    auto *r=new QHBoxLayout;layout->insertLayout(layout->indexOf(t),r);r->addWidget(box,1);
    QObject::connect(box,&QLineEdit::textChanged,t,[t](QString text){
        int count=0;
        const auto terms=text.simplified().split(' ',Qt::SkipEmptyParts);
        for (int r=0;r<t->rowCount();++r) {
            QString values;
            for (int c=0;c<t->columnCount();++c) values+=" "+t->item(r,c)->text();
            const bool matches=Library::matches(values,terms);
            if (matches) ++count;
            t->setRowHidden(r,!matches);
        }
        t->filteredOut=!count && t->rowCount();
        if (t->currentRow()>=0 && t->isRowHidden(t->currentRow())) t->setCurrentItem(nullptr);
        t->viewport()->update();
    });
    return r;
}
void needsSelection(QTableWidget *t,QPushButton *button,std::function<bool(QVariant)> fits={}) {
    button->setEnabled(false);
    QObject::connect(t,&QTableWidget::currentItemChanged,button,[t,button,fits=std::move(fits)]{
        const auto id=selected(t);
        button->setEnabled(!button->property("busy").toBool() && id.isValid() && (!fits || fits(id)));
    });
}
QString date(qint64 stamp) {
    return stamp?QDateTime::fromSecsSinceEpoch(stamp).toString("yyyy-MM-dd  HH:mm"):"—";
}
void exportData(QWidget *parent,QJsonArray rows) {
    auto file=QFileDialog::getSaveFileName(parent,tr("Export activity"),"FluxDesk-activity.json",tr("JSON (*.json)"));
    if (file.isEmpty()) return;
    QSaveFile out(file);auto payload=QJsonDocument(rows).toJson();
    if (!out.open(QIODevice::WriteOnly) || out.write(payload)!=payload.size() || !out.commit()) {
        qCWarning(lcTeam).noquote()<<"Could not export"<<QDir::toNativeSeparators(file)+":"<<out.errorString();
        QMessageBox::warning(parent,tr("Export failed"),out.errorString());
    }
}
QJsonArray load(QString key) {return QJsonDocument::fromJson(QSettings().value(key).toByteArray()).array();}
bool store(QString key,QJsonArray rows) {
    QSettings prefs;prefs.setValue(key,QJsonDocument(rows).toJson(QJsonDocument::Compact));prefs.sync();
    return prefs.status()==QSettings::NoError;
}
QDialogButtonBox *finishButtons(QVBoxLayout *layout,QDialog *dialog) {
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    return buttons;
}
// Shown in the language of the app, which starts after this list exists.
const char *const permissions[]{QT_TR_NOOP("Chat"),QT_TR_NOOP("Clipboard text and images"),QT_TR_NOOP("Files and PDF printing"),QT_TR_NOOP("Whiteboard and live marks"),QT_TR_NOOP("Save video, audio or snapshots"),
                              QT_TR_NOOP("Keyboard and mouse"),QT_TR_NOOP("System audio"),QT_TR_NOOP("Microphones"),QT_TR_NOOP("Camera assistance")};
QList<QCheckBox *> toggles(QVBoxLayout *v,int flags,int mask,int count) {
    auto *grid=new QGridLayout;v->addLayout(grid);QList<QCheckBox *> list;
    for (int i=0;i<count;++i) {
        auto *box=new QCheckBox(tr(permissions[i]));
        box->setEnabled(mask&(1<<i));box->setChecked(flags&mask&(1<<i));list.append(box);grid->addWidget(box,i/2,i%2);
    }
    return list;
}
int bits(QList<QCheckBox *> boxes) {
    int flags=0;
    for (int i=0;i<boxes.size();++i) if (boxes[i]->isChecked()) flags|=1<<i;
    return flags;
}
void copySecret(const QString &secret) {
    auto *mime=new QMimeData;mime->setText(secret);
    // Ask clipboard managers to skip the secret where the platform has a convention for it.
    mime->setData("x-kde-passwordManagerHint","secret");
#ifdef Q_OS_WIN
    mime->setData("application/x-qt-windows-mime;value=\"ExcludeClipboardContentFromMonitorProcessing\"",QByteArray(4,0));
    mime->setData("application/x-qt-windows-mime;value=\"CanIncludeInClipboardHistory\"",QByteArray(4,0));
#endif
    QGuiApplication::clipboard()->setMimeData(mime);
}
// The address of a team server as people type it. Only one on this computer goes without encryption.
QUrl typedServer(QString text) {
    text=text.trimmed();
    static const QRegularExpression here("^(127\\.0\\.0\\.1|localhost)([:/]|$)",QRegularExpression::CaseInsensitiveOption);
    if (!text.isEmpty() && !text.contains("://")) text.prepend(here.match(text).hasMatch()?"http://":"https://");
    QUrl url(text,QUrl::StrictMode);
    if (url.scheme()=="http" && url.host()=="localhost") url.setHost("127.0.0.1");
    return url;
}
// What the server says about a member, in the language of the app.
QString aboutMember(const QString &error) {
    if (error=="Invalid name.") return tr("Use only letters, digits, spaces and these signs: %1").arg(". @ ( ) + - _ '");
    if (error=="Invalid team." || error=="Invalid scope.") return tr("Use only letters, digits, spaces and these signs: %1").arg(". @ ( ) + - _");
    if (error=="Name already exists.") return tr("There is already a member with this name.");
    if (error=="This name belonged to a former member. Ask the owner.") return tr("This name belonged to a former member. Ask the owner.");
    if (error=="Workspace seat limit reached.") return tr("All seats of this workspace are taken.");
    return error;
}
// Shows a checked-out secret once. It is never logged or saved, and a copy is
// cleared after 30 seconds unless the clipboard has changed since.
void reveal(QWidget *parent,QString title,QString secret,qint64 until,Team *team,int checkout) {
    QDialog dialog(parent);dialog.setWindowTitle(title);dialog.setMinimumWidth(480);
    auto *v=new QVBoxLayout(&dialog);v->setContentsMargins(22,22,22,22);
    auto *note=caption(tr("Checked out until %1. Check it in when you are done. FluxDesk does not save this secret.").arg(date(until)));
    v->addWidget(note);
    auto *text=new QPlainTextEdit(secret);text->setReadOnly(true);text->setUndoRedoEnabled(false);
    text->setAccessibleName(tr("Secret"));text->setMaximumHeight(secret.contains('\n')?200:64);v->addWidget(text);
    auto *row=bar(v);row->addStretch();
    action(row,tr("Copy"),[&secret,note]{
        copySecret(secret);
        QTimer::singleShot(30000,qApp,[digest=QCryptographicHash::hash(secret.toUtf8(),QCryptographicHash::Sha256)]{
            auto *clip=QGuiApplication::clipboard();
            if (QCryptographicHash::hash(clip->text().toUtf8(),QCryptographicHash::Sha256)==digest) clip->clear();
        });
        note->setText(tr("Copied. FluxDesk clears the clipboard in 30 seconds."));
    },"primary");
    if (team && checkout>0) SecretTyping::offer(&dialog,row,team,checkout,&secret,note);
    action(row,tr("Done"),[&dialog]{dialog.accept();});
    dialog.exec();
    text->clear();secret.fill(QChar(0));
}
}
void configureShare(QWidget *parent,ShareOptions &options,int allowed,bool *lock) {
    QDialog dialog(parent);dialog.setWindowTitle(tr("Session options"));dialog.setMinimumWidth(470);
    auto *v=new QVBoxLayout(&dialog);v->setContentsMargins(24,22,24,22);v->setSpacing(15);
    v->addWidget(caption(tr("Collaboration"),"heading"));
    v->addWidget(caption(tr("Choose what to allow for the next share. Files are saved where they are dropped, or in Downloads > FluxDesk. Images require acceptance. Copied text and images follow both ways while the clipboard is on.")));
    // A settings profile can turn tools off and fix the invitation lifetime and watermark of this computer.
    const int denied=Managed::deniedTools();
    auto boxes=toggles(v,options.tools,Team::tools(allowed)&~denied,5);
    for (int i=0;i<boxes.size();++i) if (denied&(1<<i)) boxes[i]->setToolTip(tr("Set by your workspace."));
    auto *camera=new QCheckBox(tr("Camera assistance · each person starts their own camera"));
    camera->setEnabled(allowed&256);camera->setChecked((allowed&256) && (options.tools&Camera));
    v->addWidget(camera);
    auto *locks=new QCheckBox(tr("Lock this computer when the session ends"));locks->setObjectName("lockAfterShare");
    locks->setToolTip(tr("Whoever sits here then has to sign in again. If the connection breaks, it locks after 20 seconds."));
    locks->setChecked(lock && *lock);locks->setVisible(lock);v->addWidget(locks);
    auto *form=new QFormLayout;v->addLayout(form);
    auto *ttl=number(options.invitationSeconds/60,1,10,tr(" min"));
    auto *duration=number(options.durationSeconds/60,0,1440,tr(" min"));
    auto *idle=number(options.idleSeconds/60,0,1440,tr(" min"));
    for (auto *n:{duration,idle}) n->setSpecialValueText(tr("No local limit"));
    auto *mark=new QLineEdit(options.watermark);mark->setMaxLength(48);mark->setPlaceholderText(tr("Optional visible text"));
    form->addRow(tr("Invitation lifetime"),ttl);form->addRow(tr("Session length"),duration);form->addRow(tr("Inactivity timeout"),idle);
    form->addRow(tr("Watermark"),mark);
    for (auto [field,key]:{std::pair<QWidget *,const char *>{ttl,"invitationMinutes"},{mark,"watermark"}})
        if (Managed::locked(key)) {field->setEnabled(false);field->setToolTip(tr("Set by your workspace."));}
    v->addWidget(caption(tr("Idle time counts from the last remote input or collaboration action. Viewing alone counts as idle. Team limits and required watermarks take precedence.")));
    finishButtons(v,&dialog);
    if (dialog.exec()!=QDialog::Accepted) return;
    if (lock) *lock=locks->isChecked();
    options.tools=bits(boxes)|(camera->isChecked()?Camera:0);options.watermark=mark->text().trimmed();
    options.invitationSeconds=ttl->value()*60;options.durationSeconds=duration->value()*60;options.idleSeconds=idle->value()*60;
    Managed::enforce(options);
}
Workspace::Workspace(Team *client,bool available,QWidget *parent) : QDialog(parent),team(client),canHost(available) {
    setWindowTitle(tr("FluxDesk workspaces"));setObjectName("workspaces");
    setAttribute(Qt::WA_DeleteOnClose);resize(QSize(900,615).boundedTo(screen()->availableSize()-QSize(36,65)));setMinimumSize(710,470);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(22,18,22,18);v->setSpacing(12);
    auto *top=bar(v);heading=caption("","heading");top->addWidget(heading,1);
    auto *reload=action(top,tr("Refresh"),[this]{if (team->signedIn()) refresh();else render();},"quiet");
    // Both lead back to Personal. Only one of them ends the sign-in on this computer.
    const auto stays=[this]{return !team->managed() && team->signedIn() && Team::remembered(team->origin());};
    auto *out=action(top,tr("Sign out"),[this]{resumed=true;team->signOut();render();},"link");
    out->setObjectName("teamSignOut");out->setVisible(stays());
    connect(team,&Team::changed,out,[out,stays]{out->setVisible(stays());});
    auto *leave=action(top,team->managed()?tr("Sign out"):tr("Use Personal"),[this,stays]{resumed=true;team->signOut(stays());render();},"link");
    leave->setEnabled(available);leave->setToolTip(tr("Disconnect all sessions before switching workspaces."));
    action(top,tr("Done"),[this]{accept();});
    tabs=new QTabWidget;v->addWidget(tabs,1);
    status=caption("","warning");status->setMinimumHeight(20);
    auto *foot=bar(v);foot->addWidget(status,1);foot->addWidget(parts::label(brand::madeBy(),"maker"));
    auto update=[=,this]{leave->setVisible(team->signedIn());reload->setVisible(team->signedIn());};
    connect(team,&Team::changed,this,update);update();render();
    connect(this,&QDialog::finished,team,[client](int){if (!client->signedIn()) client->signOut();});
    if (team->signedIn()) refresh();
}
QVBoxLayout *Workspace::page(QString title) {
    auto *w=new QWidget;auto *col=new QVBoxLayout(w);col->setContentsMargins(16,16,16,16);col->setSpacing(10);
    tabs->addTab(w,title);return col;
}
void Workspace::render() {
    auto selected=tabs->tabText(tabs->currentIndex());
    while (tabs->count()) {auto *w=tabs->widget(0);tabs->removeTab(0);ui::discard(w);}
    status->clear();tabs->setEnabled(true);
    if (team->signedIn()) {
        data=team->directory();
        admin=team->role()=="owner" || team->role()=="admin";
        const auto department=data["department"].toString();
        heading->setText(team->title()+"    /    "+name(data["me"].toInt())+" · "+team->role()
                         +(department.isEmpty()?QString():tr(" · Department: %1").arg(department)));
        directory();devices();unattended();support();if (features("vault")["enabled"].toBool()) vault();policy();if (admin) audit();
    } else {
        heading->setText(team->managed()?tr("Managed workspace"):tr("Personal workspace"));
        login();
    }
    for (auto section:{Library::Computers,Library::History,Library::Recordings}) {
        if (section==Library::Computers && (team->signedIn() || team->managed())) continue;
        auto *library=new Library(section,nullptr,team);
        page(Library::title(section))->addWidget(library);
        connect(library,&Library::verifiedHost,this,[this](QString link){accept();emit verifiedHost(link);});
    }
    selectPage(selected);
}
void Workspace::selectPage(const QString &title) {
    for (int i=0;i<tabs->count();++i) if (tabs->tabText(i)==title) tabs->setCurrentIndex(i);
}
QString Workspace::name(int id) const {return team->member(id)["name"].toString(id?QString("#%1").arg(id):tr("Unassigned"));}
void Workspace::refresh() {execute("directory",{});}
void Workspace::execute(QString method,QJsonObject body) {
    if (!tabs->isEnabled()) return;
    tabs->setEnabled(false);status->setText(tr("Contacting workspace…"));
    team->call(method,body,this,[this,method](QJsonObject reply,QString error){
        tabs->setEnabled(true);status->setText(error);
        if (!error.isEmpty()) return;
        if (method=="directory") return render();
        if (method=="claim") {
            auto link=reply["link"].toString();
            if (!Invite::parse(link).valid()) {
                qCWarning(lcTeam).noquote()<<"The workspace at"<<team->origin().adjusted(QUrl::RemovePath).toString()<<"sent an invitation that is not valid.";
                return status->setText(tr("Invalid team invitation."));
            }
            accept();emit connectTo(link);return;
        }
        if (const auto key=reply["key"].toString();!key.isEmpty()) showKey(key);
        refresh();
    });
}
void Workspace::showKey(const QString &secret) {
    QDialog dialog(this);dialog.setWindowTitle(tr("New workspace key"));
    auto *v=new QVBoxLayout(&dialog);v->setContentsMargins(22,22,22,22);
    v->addWidget(caption(tr("Send this private key to its recipient over a trusted channel. You cannot retrieve it again.")));
    auto *form=new QFormLayout;v->addLayout(form);
    auto *server=new QLineEdit(team->origin().toString()),*key=new QLineEdit(secret);
    for (auto *line:{server,key}) {line->setReadOnly(true);line->setMinimumWidth(440);line->setCursorPosition(0);}
    key->setObjectName("newKey");
    form->addRow(tr("Team server"),server);form->addRow(tr("Workspace key"),key);
    auto *row=bar(v);row->addStretch();
    auto *copy=new QPushButton(tr("Copy"));copy->setObjectName("primary");row->addWidget(copy);
    connect(copy,&QPushButton::clicked,copy,[copy,secret]{copySecret(secret);copy->setText(tr("Copied"));});
    action(row,tr("Done"),[&dialog]{dialog.accept();});
    copy->setFocus();dialog.exec();
}
void Workspace::login() {
    auto *v=page(tr("Teams"));
    v->addStretch();v->addWidget(caption(tr("Join a team"),"heading"));
    v->addWidget(caption(tr("Enter your team server. Use your private key or open single sign-on and paste the temporary key here.")));
    auto *server=new QLineEdit;server->setPlaceholderText("https://team.example.com");server->setAccessibleName(tr("Team server"));
    server->setText(team->managed()?team->managedOrigin():QSettings().value("teamOrigin").toString());
    server->setReadOnly(team->managed());server->setObjectName("teamOrigin");v->addWidget(server);
    auto *key=new QLineEdit;key->setPlaceholderText(tr("Workspace key or one-time SSO key"));key->setEchoMode(QLineEdit::Password);
    key->setObjectName("teamKey");key->setAccessibleName(tr("Workspace key"));v->addWidget(key);
    auto *code=new QLineEdit;code->setMaxLength(6);code->setPlaceholderText(tr("6-digit authenticator code, if enabled"));
    code->setAccessibleName(tr("Authenticator code"));v->addWidget(code);
    auto *device=new QCheckBox(tr("Use a device certificate (.p12 or .pfx) for this sign-in"));
    v->addWidget(device);
    auto *stay=new QCheckBox(tr("Stay signed in on this computer"));stay->setObjectName("teamRemember");
    stay->setChecked(QSettings().value("teamRemember",true).toBool());v->addWidget(stay);
    connect(stay,&QCheckBox::toggled,this,[this](bool on){QSettings().setValue("teamRemember",on);team->remember(on);});
    team->remember(stay->isChecked());
    auto *row=bar(v);
    auto joined=[this](QUrl url){
        return [w=QPointer<Workspace>(this),url](QJsonObject,QString error){
            if (!w) return;
            w->tabs->setEnabled(true);
            if (!error.isEmpty()) return w->status->setText(error);
            if (!w->team->managed()) QSettings().setValue("teamOrigin",url.toString());
            w->render();
        };
    };
    auto *go=action(row,tr("Join workspace"),[this,server,key,code,device,joined]{
        const auto url=typedServer(server->text());const auto token=key->text().trimmed().toLatin1();
        QString certificate;
        QByteArray password;
        if (device->isChecked()) {
            if (!team->permitsOrigin(url) || url.scheme()!="https") return status->setText(tr("Enter your team's HTTPS server first."));
            certificate=QFileDialog::getOpenFileName(this,tr("Choose a device certificate"),{},tr("PKCS #12 (*.p12 *.pfx)"));
            if (certificate.isEmpty()) return;
            bool ok=false;
            password=QInputDialog::getText(this,tr("Device certificate"),tr("Certificate password for %1").arg(url.toDisplayString()),
                                            QLineEdit::Password,{},&ok).toUtf8();
            if (!ok) return;
        }
        // With a wrong address nothing is sent, and nobody has to find the key again.
        const auto digits=code->text().trimmed();
        if (team->permitsOrigin(url) && token.size()==43) {key->clear();code->clear();}
        tabs->setEnabled(false);status->setText(tr("Signing in…"));
        team->signIn(url,token,joined(url),digits,certificate,password);
    },"primary");
    go->setEnabled(canHost);connect(key,&QLineEdit::returnPressed,go,&QPushButton::click);
    action(row,tr("Single sign-on"),[this,server,key]{
        auto url=typedServer(server->text());
        if (!team->permitsOrigin(url) || url.scheme()!="https") return status->setText(tr("Enter your team's HTTPS server first."));
        url.setPath("/sso/start");
        if (!QDesktopServices::openUrl(url)) {
            qCWarning(lcTeam).noquote()<<"Could not open the browser for single sign-on at"<<url.adjusted(QUrl::RemovePath).toString()+".";
            return status->setText(tr("Unable to open the browser."));
        }
        key->clear();key->setFocus();status->setText(tr("Paste the single-use key from your browser within 90 seconds."));
    })->setEnabled(canHost);
    action(row,tr("Directory sign-in"),[this,server,code,joined]{
        const auto url=typedServer(server->text());
        if (!team->permitsOrigin(url)) return status->setText(tr("Enter your team server first."));
        bool ok=false;
        const auto user=QInputDialog::getText(this,tr("Directory sign-in"),tr("Directory username for %1").arg(url.toDisplayString()),
                                              QLineEdit::Normal,{},&ok).trimmed();
        if (!ok || user.isEmpty()) return;
        auto password=QInputDialog::getText(this,tr("Directory sign-in"),tr("Directory password for %1").arg(user),QLineEdit::Password,{},&ok);
        if (!ok || password.isEmpty()) return;
        tabs->setEnabled(false);status->setText(tr("Signing in…"));
        team->directorySignIn(url,user,password,joined(url),code->text().trimmed());
        password.fill(QChar(0));code->clear();
    })->setEnabled(canHost);
    connect(code,&QLineEdit::returnPressed,go,&QPushButton::click);
    row->addWidget(caption(canHost?tr("Your key is never saved. The workspace decides how long a sign-in lasts and can end it at any time."):tr("Disconnect active sessions to switch workspaces.")),1);
    v->addStretch();v->addWidget(caption(tr("Running your own team? The included Teams guide covers server setup, roles and policy.")));
    // Someone who stayed signed in here is asked for nothing.
    const auto last=typedServer(server->text());
    if (canHost && !resumed && Team::remembered(last)) {
        resumed=true;tabs->setEnabled(false);status->setText(tr("Signing in…"));
        team->resume(last,joined(last));
    }
}
void Workspace::directory() {
    auto *in=page(tr("Sessions"));
    in->addWidget(caption(tr("Invitations for you"),"field"));
    auto *inbox=table(in,{tr("From"),tr("Access"),tr("Connection"),tr("Expires")});
    for (auto item:data["inbox"].toArray()) {
        auto s=item.toObject();
        add(inbox,{name(s["host"].toInt()),s["preapproved"].toBool()?tr("Preapproved view"):Team::describe(s["flags"].toInt()),s["lan"].toBool()?tr("Local only"):tr("Automatic"),
                   date(s["until"].toInteger())},s["id"].toString());
    }
    auto *r=bar(in);r->addWidget(caption(inbox->rowCount()?tr("Select an invitation to connect."):tr("No pending invitations. Refresh to check again.")),1);
    needsSelection(inbox,action(r,tr("Connect"),[this,inbox]{
        auto id=selected(inbox);if (!id.isValid()) return;
        QJsonObject req{{"id",id.toString()}};
        if (data["stepUp"].toBool()) {
            bool ok=false;
            auto code=QInputDialog::getText(this,tr("Confirm identity"),tr("Enter a fresh workspace authenticator code."),
                                            QLineEdit::Password,{},&ok);
            if (!ok) return;
            req["code"]=code.trimmed();
        }
        // Device compliance checks on the server need the enrolled installation.
        if (const auto installation=Managed::installation(team->origin());!installation.isEmpty()) req["installation"]=installation;
        execute("claim",req);
    },"primary"));
    if (inbox->rowCount()==1) inbox->selectRow(0);
    in->addWidget(caption(tr("Workspace sessions"),"field"));
    auto *live=table(in,{tr("Host"),tr("Recipient"),tr("Status"),tr("Expires")});
    for (auto item:data["sessions"].toArray()) {
        auto s=item.toObject();
        add(live,{name(s["host"].toInt()),s["viewer"].toInt()?name(s["viewer"].toInt()):tr("Browser guest"),s["state"].toString(),date(s["until"].toInteger())},s["id"].toString());
    }
    r=bar(in);r->addStretch();
    if (canHost && data["browserGuests"].toBool()) {
        action(r,tr("Share with browser guest"),[this]{
            auto *dialog=new BrowserShare(team,this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::ApplicationModal);
            dialog->show();
        });
    }
    needsSelection(live,action(r,tr("End selected session"),[this,live]{
        auto id=selected(live);
        if (id.isValid() && QMessageBox::question(this,tr("End session"),tr("Withdraw this invitation or end this session?"))==QMessageBox::Yes)
            execute("end",{{"id",id.toString()}});
    },"danger"));
    auto *members=page(tr("Members"));
    members->addWidget(caption(tr("Each key identifies a person or workstation. Select a recipient to share this device.")));
    auto *list=table(members,{tr("Name"),tr("Access group"),tr("Role"),tr("Last check-in"),tr("Expires")});filter(members,list);
    for (auto item:data["members"].toArray()) {
        auto m=item.toObject();const int id=m["id"].toInt();
        const auto scope=m["scope"].toString();
        add(list,{name(id)+(id==data["me"].toInt()?"  (you)":""),m["team"].toString(),m["profile"].toString(m["role"].toString())+(scope.isEmpty()?"":" · "+scope)
                  +(m["mfa"].toBool()?" · MFA":"")+(m["scim"].toBool()?" · SCIM":""),
                  date(m["seen"].toInteger()),date(m["expires"].toInteger())},id);
    }
    auto *row=new parts::Wrap;members->addLayout(row);
    const auto others=[me=data["me"].toInt()](const QVariant &id){return id.toInt()!=me;};
    // As the server decides it. Nobody changes their own access or the owner's.
    const auto managed=[this,others](const QVariant &id){
        const auto role=team->member(id.toInt())["role"].toString();
        return others(id) && role!="owner" && (team->role()=="owner" || role!="admin");
    };
    auto *share=action(row,tr("Share with selected"),[this,list]{
        auto id=selected(list).toInt();
        if (!id || id==data["me"].toInt()) return status->setText(tr("Select another member first."));
        accept();emit shareWith(id);
    },"primary");
    if (canHost && (admin || team->role()=="member")) needsSelection(list,share,others);else share->setEnabled(false);
    if (team->rules()["allow"].toInt()&Chat) needsSelection(list,action(row,tr("Messages"),[this,list]{
        const int id=selected(list).toInt();
        if (!id || id==data["me"].toInt()) return status->setText(tr("Choose another member to message."));
        if (!(team->permissions(id)&Chat)) return status->setText(tr("Chat is disabled for this contact."));
        auto *dialog=new QDialog(this);dialog->setWindowTitle(tr("Messages · %1").arg(name(id)));
        dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->resize(550,390);
        auto *col=new QVBoxLayout(dialog);
        col->addWidget(caption(tr("The workspace stores the last 100 messages for this pair. Keep secrets and invitations out.")));
        auto *history=new QPlainTextEdit;history->setReadOnly(true);col->addWidget(history);
        auto *line=bar(col);
        auto *entry=new QLineEdit;entry->setMaxLength(500);line->addWidget(entry,1);
        auto load=[this,id,history,entry](bool send) {
            if (!entry->isEnabled()) return;
            QJsonObject body{{"member",id}};
            if (send) {
                if (entry->text().trimmed().isEmpty()) return;
                body["message"]=entry->text().trimmed();
            }
            entry->setEnabled(false);
            team->call(send?"message":"messages",body,entry,[this,history,entry,send](QJsonObject reply,QString error){
                entry->setEnabled(true);history->setPlainText(error);
                if (!error.isEmpty()) return;
                if (send) entry->clear();
                for (auto item:reply["messages"].toArray()) {
                    auto msg=item.toObject();
                    history->appendPlainText(date(msg["stamp"].toInteger())+" · "+name(msg["author"].toInt())+"   "+msg["message"].toString());
                }
                entry->setFocus();
            });
        };
        action(line,tr("Refresh"),[load]{load(false);});
        auto *send=action(line,tr("Send"),[load]{load(true);},"primary");
        connect(entry,&QLineEdit::returnPressed,send,&QPushButton::click);
        dialog->open();load(false);
    }),others);
    if (!admin) return;
    action(row,tr("Add member"),[this]{editMember();});
    needsSelection(list,action(row,tr("Edit"),[this,list]{if (int id=selected(list).toInt()) editMember(team->member(id));}),managed);
    for (const bool revoke:{false,true}) needsSelection(list,action(row,revoke?tr("Revoke"):tr("Rotate"),[this,list,revoke]{
        int id=selected(list).toInt();
        if (team->member(id)["scim"].toBool()) return status->setText(tr("Use your identity provider to manage this account."));
        if (id && QMessageBox::question(this,revoke?tr("Revoke key"):tr("Rotate key"),(revoke?tr("Revoke the key for %1 and end their sessions?"):tr("Rotate the key for %1 and end their sessions?")).arg(name(id)))==QMessageBox::Yes)
            execute(revoke?"revoke":"rotate",{{"id",id}});
    },revoke?"danger":""),managed);
}
// Constant, as reading a missing field of an object that can change adds it, and a new member would then count as an existing one.
void Workspace::editMember(const QJsonObject &existing) {
    const bool fresh=existing.isEmpty();const int id=existing["id"].toInt();
    auto *dialog=new QDialog(this);dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setWindowTitle(fresh?tr("Add member"):tr("Edit access"));
    auto *v=new QVBoxLayout(dialog);v->setContentsMargins(22,22,22,22);dialog->setMinimumWidth(420);
    auto *form=new QFormLayout;v->addLayout(form);
    auto *label=new QLineEdit(existing["name"].toString());label->setMaxLength(48);label->setEnabled(fresh);
    auto *group=new QLineEdit(existing["team"].toString("General"));group->setMaxLength(48);
    auto *role=new ui::Combo;role->addItems({"viewer","member"});
    if (!existing["scim"].toBool()) {role->addItem("guest");if (team->role()=="owner") role->addItem("admin");}
    if (!existing["scim"].toBool()) role->addItems(data["customRoles"].toObject().keys());
    role->setCurrentText(existing["profile"].toString(existing["role"].toString("viewer")));
    // Saving starts the time again, so an edit offers what is left of it.
    const auto until=existing["expires"].toInteger();
    const int left=fresh?30:until?int(std::clamp<qint64>((until-QDateTime::currentSecsSinceEpoch()+86399)/86400,1,365)):0;
    auto *days=number(left,0,365,tr(" days"));days->setSpecialValueText(tr("No expiry"));
    auto adjust=[role,days]{bool guest=role->currentText()=="guest";days->setRange(guest?1:0,guest?30:365);};
    connect(role,&QComboBox::currentTextChanged,dialog,adjust);adjust();
    form->addRow(tr("Name"),label);form->addRow(tr("Access group"),group);form->addRow(tr("Role"),role);form->addRow(tr("Access from now"),days);
    // Only the owner may limit an administrator to one department; an empty field removes the limit.
    auto *scope=new QLineEdit(existing["scope"].toString());scope->setMaxLength(48);
    scope->setPlaceholderText(tr("All groups"));scope->setAccessibleName(tr("Department (group)"));
    const bool owner=team->role()=="owner";
    if (owner) form->addRow(tr("Department (group)"),scope);
    auto department=[form,role,scope,owner]{if (owner) form->setRowVisible(scope,role->currentText()=="admin");};
    connect(role,&QComboBox::currentTextChanged,dialog,department);department();
    v->addWidget(caption(tr("Viewers and guests can watch, chat and draw when allowed. Members may host. Changing access replaces the expiry and ends active sessions.")));
    auto *wrong=caption("","warning");wrong->hide();v->addWidget(wrong);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);v->addWidget(buttons);
    auto *save=buttons->button(QDialogButtonBox::Save);
    const auto ready=[label,group,save]{save->setEnabled(!label->text().trimmed().isEmpty() && !group->text().trimmed().isEmpty());};
    for (auto *line:{label,group}) connect(line,&QLineEdit::textChanged,save,ready);
    ready();
    connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    // The server may have done it although its answer was lost. Then the list shows it.
    connect(dialog,&QDialog::rejected,this,[this,dialog]{if (dialog->property("tried").toBool()) refresh();});
    // The window stays until the server agrees, so nothing has to be typed again.
    connect(buttons,&QDialogButtonBox::accepted,dialog,[=,this]{
        QJsonObject body{{"name",label->text().trimmed()},{"team",group->text().trimmed()},{"role",role->currentText()},{"days",days->value()}};
        if (!fresh) body["id"]=id;
        if (owner && role->currentText()=="admin") body["scope"]=scope->text().trimmed();
        // Cancel stays, as a sign-in that ends meanwhile gets no answer.
        const QList<QWidget *> fields{label,group,role,days,scope,save};
        for (auto *field:fields) field->setEnabled(false);
        wrong->hide();dialog->setProperty("tried",true);
        team->call(fresh?"issue":"update",body,this,[=,this,open=QPointer<QDialog>(dialog)](QJsonObject reply,QString error){
            if (!error.isEmpty()) {
                if (!open) return status->setText(aboutMember(error));
                for (auto *f:fields) f->setEnabled(f!=label || fresh);
                wrong->setText(aboutMember(error));wrong->show();
                auto *field=error=="Invalid team."?group:error=="Invalid scope."?scope:fresh?label:group;
                field->setFocus();return field->selectAll();
            }
            if (open) open->accept();
            // Shown even if the window was closed meanwhile, as the key exists only here.
            if (const auto key=reply["key"].toString();!key.isEmpty()) showKey(key);
            refresh();
        });
    });
    (fresh?label:group)->setFocus();dialog->open();
}
void Workspace::devices() {
    auto *v=page(tr("Devices"));
    v->addWidget(caption(tr("These are self-reported devices in your access groups. A recent check-in does not grant access. Ask the owner to send an invitation.")));
    if (admin && !data["wakeTargets"].toArray().isEmpty()) {
        auto *wakeRow=bar(v);
        auto *targets=new ui::Combo;
        for (auto item:data["wakeTargets"].toArray()) targets->addItem(item.toString());
        wakeRow->addWidget(targets,1);
        action(wakeRow,tr("Wake via team server"),[this,targets]{
            const auto target=targets->currentText();
            if (QMessageBox::question(this,tr("Wake device"),tr("Send a wake request for %1 on the server’s network?").arg(target),
                QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
            team->call("wake",{{"target",target}},this,[this](QJsonObject reply,QString error){
                status->setText(reply["sent"].toBool()?tr("Packet sent. Check with the device owner to confirm startup."):error);
            });
        });
    }
    auto *t=table(v,{tr("Device"),tr("Owner"),tr("System"),tr("Version"),tr("Check-in"),tr("Health")});filter(v,t);
    auto *info=caption(tr("Load the directory to see enrolled devices."));v->addWidget(info);
    auto *row=new parts::Wrap;v->addLayout(row);
    action(row,tr("Load devices"),[this,t,info]{
        team->call("devices",{},t,[this,t,info](QJsonObject reply,QString error){
            t->setRowCount(0);
            if (!error.isEmpty()) return info->setText(error);
            int alerts=0;
            for (auto entry:reply["devices"].toArray()) {
                auto d=entry.toObject();
                auto system=tr("%1 · %2 · %3 threads · %4 display(s)").arg(d["platform"].toString(),d["arch"].toString())
                            .arg(d["cores"].toInt()).arg(d["screens"].toInt());
                const auto h=d["health"].toObject();
                QString health="—";
                if (!h.isEmpty()) {
                    health=tr("%1%2 / %3 MiB free · %4 · Qt %5 · Kernel %6 · %7")
                        .arg(h["lowSpace"].toBool()?tr("Low space · "):"").arg(h["freeMiB"].toInteger())
                        .arg(h["totalMiB"].toInteger()).arg(h["edition"].toString(),h["qt"].toString(),
                            h["kernel"].toString(),date(h["at"].toInteger()));
                }
                if (!d["recent"].toBool() || h["lowSpace"].toBool()) ++alerts;
                add(t,{d["name"].toString(),name(d["owner"].toInt()),system,d["version"].toString(),
                       d["recent"].toBool()?tr("Recent"):tr("Stale · %1").arg(date(d["seen"].toInteger())),health},d["id"].toInt());
            }
            info->setText(tr("%1 visible · %2 device limit · %3 stale or low on space. Hover for details.").arg(t->rowCount()).arg(reply["quota"].toInt()).arg(alerts));
        });
    });
    auto *health=new QCheckBox(tr("Also report home disk space, kernel, Qt and edition to the owner and admins"));
    v->insertWidget(v->indexOf(info),health);
    auto *device=team->device();
    auto *fleet=new QCheckBox(tr("Also report hardware, installed software, update status and security settings"));
    fleet->setChecked(device->reporting());fleet->setEnabled(!Managed::locked("fleetReports"));
    fleet->setToolTip(fleet->isEnabled()?tr("Sent with check-ins at most every 15 minutes, or when something changes."):tr("Set by your workspace."));
    v->insertWidget(v->indexOf(info),fleet);
    connect(fleet,&QCheckBox::toggled,device,[device](bool on){device->setReporting(on);});
    if (const auto summary=device->settingsSummary();!summary.isEmpty()) v->insertWidget(v->indexOf(info),caption(summary));
    if (features("jobs")["enabled"].toBool()) {
        auto *jobs=new QHBoxLayout;v->insertLayout(v->indexOf(info),jobs);
        jobs->addWidget(caption(tr("Allow approved maintenance from this workspace")),1);
        auto *level=new ui::Combo;level->addItems({tr("Diagnostics only"),tr("Maintenance")});
        const auto consent=device->consent();
        level->setCurrentIndex(consent==Managed::Maintenance?1:0);jobs->addWidget(level);
        action(jobs,consent==Managed::Off?tr("Allow"):tr("Change"),[this,device,level]{
            if (level->currentIndex() && QMessageBox::question(this,tr("Allow maintenance"),
                tr("Allow administrators to run signed maintenance scripts, install signed software packages and run signed workflows "
                "on this device while FluxDesk runs? Diagnostics only collects information."))!=QMessageBox::Yes) return;
            device->allowJobs(level->currentIndex()?Managed::Maintenance:Managed::Diagnostics,[w=QPointer<Workspace>(this)](QString error){
                if (!w) return;
                w->render();w->status->setText(error.isEmpty()?tr("Allowed. This device checks for approved jobs every minute while FluxDesk runs."):error);
            });
        },"primary");
        action(jobs,tr("Stop allowing"),[this,device]{
            device->stopJobs([w=QPointer<Workspace>(this)](QString error){
                if (!w) return;
                w->render();w->status->setText(error.isEmpty()?tr("Background jobs are off for this device."):error);
            });
        },"danger")->setEnabled(consent!=Managed::Off);
        auto *runs=new QPlainTextEdit;runs->setReadOnly(true);runs->setMaximumHeight(84);runs->setAccessibleName(tr("Job history"));
        runs->setPlaceholderText(tr("Jobs that run on this device are listed here."));
        runs->setPlainText(device->history().mid(0,20).join('\n'));
        v->insertWidget(v->indexOf(info),runs);
        connect(device,&Managed::changed,runs,[device,runs]{runs->setPlainText(device->history().mid(0,20).join('\n'));});
    }
    action(row,tr("Enroll this device"),[this,health,fleet]{
        bool ok=false;
        auto name=QInputDialog::getText(this,tr("Enroll this device"),
            tr("Share an alias, OS, architecture, CPU thread count, display count and app version with your workspace.\n"
            "Check in every minute until you sign out. The listing remains until removed.\n\nDevice alias"),
            QLineEdit::Normal,{},&ok).trimmed();
        if (!ok || name.isEmpty()) return;
        const auto id=Managed::installation(team->origin(),true);
        if (id.isEmpty()) return status->setText(tr("Sign in to the workspace again."));
        QJsonObject body{{"installation",id},{"name",name},{"version",qApp->applicationVersion().isEmpty()?"development":qApp->applicationVersion()},
                        {"platform",QSysInfo::prettyProductName()},{"arch",QSysInfo::currentCpuArchitecture()},
                        {"cores",qMax(QThread::idealThreadCount(),0)},{"screens",int(QApplication::screens().size())}};
        const bool monitor=health->isChecked();
        if (monitor) {
            auto metrics=Team::deviceHealth();
            if (metrics.isEmpty()) return status->setText(tr("Disk information unavailable. Turn off health reporting to enroll."));
            body["health"]=metrics;
        }
        const bool inventory=fleet->isChecked();
        team->call("enroll",body,this,[this,id,monitor,inventory](QJsonObject reply,QString error){
            if (!error.isEmpty()) return status->setText(error);
            if (reply["id"].toInt()<=0) return status->setText(tr("Invalid enrollment response."));
            team->checkIn(id,reply["id"].toInt(),monitor);render();
            qCInfo(lcTeam).noquote()<<QString("Enrolled this device in the workspace at %1 as device #%2, with health reports %3 and inventory reports %4.")
                .arg(team->origin().adjusted(QUrl::RemovePath).toString()).arg(reply["id"].toInt()).arg(monitor?"on":"off",inventory?"on":"off");
            status->setText(QString(monitor?tr("Enrolled with health reporting for this sign-in."):tr("Enrolled. Check-ins are on for this sign-in."))
                            +(inventory?tr(" The device inventory is being collected."):""));
        });
    },"primary");
    action(row,tr("Stop check-ins"),[this]{team->checkIn({},0);render();})->setEnabled(team->reporting()>0);
    needsSelection(t,action(row,tr("Remove listing"),[this,t]{
        int id=selected(t).toInt();
        if (id && QMessageBox::question(this,tr("Remove device"),tr("End check-ins and remove the selected listing?"))==QMessageBox::Yes) {
            const bool own=team->reporting()==id;
            if (own) team->checkIn({},0);
            execute("forget",{{"id",id}});
            // Without its listing this device is no longer managed, so its settings profile ends as well.
            if (own) team->device()->forget();
        }
    },"danger"));
}
void Workspace::ticket(QJsonObject info) {
    const int id=info["id"].toInt();
    auto *d=new QDialog(this);d->setWindowTitle(tr("Support · %1").arg(info["subject"].toString()));d->setAttribute(Qt::WA_DeleteOnClose);
    auto *col=new QVBoxLayout(d);col->setContentsMargins(18,18,18,18);d->resize(680,460);
    bool closed=info["closed"].toInt();
    auto *summary=caption(tr("%1 · %2 · %3\nFirst reply target %4   ·   Appointment %5")
                .arg(translated(info["priority"].toString()),name(info["assigned"].toInt()),closed?tr("Closed"):info["responded"].toInteger()?tr("Responded"):
                     info["overdue"].toBool()?tr("Overdue"):tr("Open"),date(info["due"].toInteger()),date(info["appointment"].toInteger())));
    col->addWidget(summary);
    auto *log=new QPlainTextEdit;log->setReadOnly(true);col->addWidget(log,1);
    auto load=[this,log,id]{
        team->call("conversation",{{"id",id}},log,[log](QJsonObject reply,QString error){
            log->setPlainText(error);
            for (auto item:reply["replies"].toArray()) {
                auto r=item.toObject();
                log->appendPlainText(date(r["stamp"].toInteger())+"   "+r["name"].toString()+"   ·   "+r["message"].toString());
            }
        });
    };
    load();
    auto *row=bar(col);
    action(row,tr("Reload"),load);
    auto bookings=info["bookings"].toArray();
    if (!closed && !bookings.isEmpty()) {
        summary->setText(tr("%1%2").arg(summary->text(),tr(" · %1 booked").arg(bookings.size())));
        action(row,tr("Calendar"),[this,id,d,bookings]{
            QString path=QFileDialog::getSaveFileName(d,tr("Export appointments"),"FluxDesk.ics",tr("Calendar (*.ics)"));
            if (path.isEmpty()) return;
            const auto calendar=Calendar::exportBookings(team->origin(),id,bookings);
            QSaveFile out(path);
            if (!out.open(QIODevice::WriteOnly) || out.write(calendar)!=calendar.size() || !out.commit()) {
                qCWarning(lcTeam).noquote()<<"Could not export the appointments to"<<QDir::toNativeSeparators(path)+":"<<out.errorString();
                QMessageBox::warning(d,tr("Export failed"),out.errorString());
            }
        });
    }
    if (!closed) {
        auto *line=new QLineEdit;line->setMaxLength(500);line->setPlaceholderText(tr("Stored in the workspace. Keep secrets out."));row->addWidget(line,1);
        action(row,tr("Diagnostics"),[line]{
            if (!line->text().isEmpty()) return line->setFocus();
            auto disk=QStorageInfo::root();
            line->setText(tr("FluxDesk %1 · %2 · %3 · %4 threads · %5 displays · %6 GiB free on system volume")
                .arg(qApp->applicationVersion(),QSysInfo::prettyProductName(),QSysInfo::currentCpuArchitecture())
                .arg(QThread::idealThreadCount()).arg(QApplication::screens().size()).arg(disk.bytesAvailable()/(1LL<<30)));
            line->setFocus();line->selectAll();
        })->setToolTip(tr("Draft system details here for review. Send with Reply."));
        auto *send=action(row,tr("Reply"),[this,line,id,load,summary]{
            auto message=line->text().trimmed();if (message.isEmpty() || !line->isEnabled()) return;
            line->setEnabled(false);
            team->call("reply",{{"id",id},{"message",message}},line,[line,load,summary](QJsonObject,QString error){
                line->setEnabled(true);if (!error.isEmpty()) return summary->setText(error);
                line->clear();load();
            });
        },"primary");
        connect(line,&QLineEdit::returnPressed,send,&QPushButton::click);
        if (admin) {
            auto *tech=new ui::Combo;
            for (auto entry:data["members"].toArray()) {
                auto m=entry.toObject();
                if (QStringList{"owner","admin"}.contains(m["role"].toString())) tech->addItem(m["name"].toString(),m["id"].toInt());
            }
            row=bar(col);row->addWidget(tech,1);
            action(row,tr("Assign and clear booking"),[this,d,id,tech]{
                execute("assign",{{"id",id},{"member",tech->currentData().toInt()}});d->accept();
            });
            if (!bookings.isEmpty()) action(row,tr("Import calendar edits…"),[this,d,id,bookings]{
                auto path=QFileDialog::getOpenFileName(d,tr("Select edited appointments"),{},tr("Calendar (*.ics)"));
                if (path.isEmpty()) return;
                QFile file(path);
                auto edits=file.open(QIODevice::ReadOnly)?
                    Calendar::readEdits(file.read(65537),team->origin(),id,bookings):QJsonArray{};
                if (edits.isEmpty()) {
                    if (!file.isOpen()) qCWarning(lcTeam).noquote()<<"Could not read the calendar edits in"<<QDir::toNativeSeparators(path)+":"<<file.errorString();
                    QMessageBox::warning(d,tr("Cannot import"),tr("Use the current export for this ticket with the same event IDs and 30-minute UTC times."));
                    return;
                }
                if (edits==bookings) {
                    QMessageBox::information(d,tr("Calendar"),tr("These appointments already match."));
                    return;
                }
                QString review=tr("Replace this ticket’s appointments with these local start times?\n");
                for (auto value:edits) review+="\n"+date(value.toInteger());
                if (QMessageBox::question(d,tr("Review calendar edits"),review,QMessageBox::Yes|QMessageBox::Cancel,
                        QMessageBox::Cancel)!=QMessageBox::Yes) return;
                execute("schedule",{{"id",id},{"bookings",edits},{"previous",bookings}});d->accept();
            });
            row=bar(col);auto *when=new QDateTimeEdit(QDateTime::currentDateTime().addSecs(3600));
            when->setCalendarPopup(true);when->setDisplayFormat("yyyy-MM-dd HH:mm");row->addWidget(when,1);
            auto *weeks=number(1,1,12,tr(" weeks"));weeks->setSpecialValueText(tr("Once"));row->addWidget(weeks);
            weeks->setToolTip(tr("Recur every seven days at the same UTC time."));
            action(row,tr("Book 30 min (local time)"),[this,d,id,when,weeks]{
                execute("schedule",{{"id",id},{"when",when->dateTime().toSecsSinceEpoch()},{"weeks",weeks->value()}});d->accept();
            });
            action(row,tr("Clear"),[this,d,id]{execute("schedule",{{"id",id},{"when",0}});d->accept();});
        }
    } else if (info["author"]==data["me"] && !info["rating"].toInt()) {
        auto *score=number(5,1,5," / 5");row->addWidget(score);
        action(row,tr("Submit rating"),[this,d,id,score]{execute("survey",{{"id",id},{"rating",score->value()}});d->accept();});
    }
    d->open();
}
void Workspace::support() {
    auto *v=page(tr("Support"));
    auto *row=bar(v);auto *topic=new QLineEdit;topic->setMaxLength(48);topic->setPlaceholderText(tr("Brief topic without secrets or invitation links"));row->addWidget(topic,1);
    auto *priority=new ui::Combo;priority->setMinimumWidth(110);row->addWidget(priority);
    // The server knows them by their English names.
    for (const auto *level:{QT_TR_NOOP("Normal"),QT_TR_NOOP("High"),QT_TR_NOOP("Urgent"),QT_TR_NOOP("Low")}) priority->addItem(tr(level),QString(level));
    auto *request=action(row,tr("Request help"),[this,topic,priority]{execute("request",{{"subject",topic->text()},{"priority",priority->currentData().toString()}});},"primary");
    const bool offered=data["supportEnabled"].toBool(true);request->setEnabled(false);
    if (offered) connect(topic,&QLineEdit::textChanged,request,[request](const QString &text){request->setEnabled(!text.trimmed().isEmpty());});
    connect(topic,&QLineEdit::returnPressed,request,&QPushButton::click);
    request->setToolTip(offered?tr("Up to %1 open cases per member.").arg(data["caseLimit"].toInt(5)):tr("Contact an administrator for support access."));
    auto *t=table(v,{tr("Priority"),tr("Requester"),tr("Topic"),tr("Assigned to"),tr("Appointment"),tr("Status")});
    QHash<int,QJsonObject> tickets;
    for (auto key:{"requests","closed"}) for (auto it:data[key].toArray()) {
        auto r=it.toObject();tickets.insert(r["id"].toInt(),r);
        auto state=r["rating"].toInt()?tr("Rated %1/5").arg(r["rating"].toInt()):r["closed"].toInt()?tr("Closed"):
                   r["responded"].toInteger()?tr("Responded"):r["overdue"].toBool()?tr("Overdue"):tr("Open");
        add(t,{translated(r["priority"].toString()),name(r["author"].toInt()),r["subject"].toString(),name(r["assigned"].toInt()),date(r["appointment"].toInteger()),state},r["id"].toInt());
    }
    row=bar(v);row->addWidget(caption(tr("No access granted. Times are local.")),1);
    const auto going=[tickets](const QVariant &id){return !tickets.value(id.toInt())["closed"].toInt();};
    needsSelection(t,action(row,tr("Conversation"),[this,t,tickets]{if (int id=selected(t).toInt()) ticket(tickets.value(id));}));
    if (admin) needsSelection(t,action(row,tr("Assign to me"),[this,t]{if (int id=selected(t).toInt()) execute("take",{{"id",id}});}),going);
    needsSelection(t,action(row,tr("Close request"),[this,t]{if (int id=selected(t).toInt()) execute("close",{{"id",id}});}),going);
}
void Workspace::vault() {
    auto *v=page(tr("Vault"));
    v->addWidget(caption(tr("Check out a credential for a stated reason. Each checkout is audited and the secret is shown only in this window.")));
    auto *t=table(v,{tr("Name"),tr("Kind"),tr("Target"),tr("State")});filter(v,t);
    t->emptyText=tr("No credentials are shared with you.");
    auto *row=bar(v);auto *info=caption(tr("Loading credentials…"));row->addWidget(info,1);
    Records *approvals=nullptr;
    if (admin) {
        v->addWidget(caption(tr("Pending approvals"),"field"));
        approvals=table(v,{tr("Requester"),tr("Credential"),tr("Reason"),tr("Requested")});
        approvals->emptyText=tr("No requests are waiting for you.");
    }
    auto load=[this,t,info,approvals]{
        team->call("vault-list",{},t,[this,t,info,approvals](QJsonObject reply,QString error){
            t->setRowCount(0);
            if (approvals) approvals->setRowCount(0);
            if (error.isEmpty() && !reply["entries"].isArray()) error=tr("Invalid vault response.");
            if (!error.isEmpty()) return info->setText(error);
            QHash<int,QString> requests;
            for (auto item:reply["requests"].toArray()) {
                const auto r=item.toObject();
                if (r["state"].toString()=="pending" || r["state"].toString()=="approved") requests.insert(r["entry"].toInt(),r["state"].toString());
            }
            for (auto item:reply["entries"].toArray()) {
                const auto e=item.toObject();const int id=e["id"].toInt();
                if (id<=0) continue;
                const auto mine=e["mine"].toInteger();
                const auto state=mine?tr("Checked out until %1").arg(date(mine)):requests.contains(id)?tr("Request %1").arg(requests.value(id)):
                                 e["checkouts"].toInt() && e["exclusive"].toBool()?tr("In use"):
                                 e["approval"].toBool()?tr("Needs approval"):tr("Available");
                add(t,{e["name"].toString(),e["kind"].toString(),e["target"].toString(),state},id);
            }
            for (auto item:reply["approvals"].toArray()) {
                const auto a=item.toObject();
                if (approvals && a["id"].toInt()>0)
                    add(approvals,{name(a["member"].toInt()),a["name"].toString(),a["reason"].toString(),date(a["requested"].toInteger())},a["id"].toInt());
            }
            info->setText(tr("%1 credential(s). Secrets are never saved on this device.").arg(t->rowCount()));
        });
    };
    auto *out=action(row,tr("Check out"),[this,t,load]{
        const int id=selected(t).toInt();
        if (!id) return;
        const auto title=t->item(t->currentRow(),0)->text();
        bool ok=false;
        const auto reason=QInputDialog::getText(this,tr("Check out %1").arg(title),tr("Reason for the audit log"),QLineEdit::Normal,{},&ok).simplified().left(200);
        if (!ok) return;
        if (reason.isEmpty()) return status->setText(tr("Enter a reason to check out this credential."));
        team->call("vault-checkout",{{"id",id},{"reason",reason}},this,[this,title,load](QJsonObject reply,QString error){
            load();status->setText(error);
            if (!error.isEmpty()) return;
            if (reply["state"].toString()=="requested") return status->setText(tr("Approval requested. Check out again after an administrator approves it."));
            auto secret=reply["secret"].toString();
            if (reply["state"].toString()!="released" || secret.isEmpty()) return status->setText(tr("Invalid vault response."));
            reveal(this,title,std::exchange(secret,{}),reply["until"].toInteger(),team,reply["checkout"].toInt());
        });
    },"primary");
    needsSelection(t,out);
    needsSelection(t,action(row,tr("Check in"),[this,t,load]{
        if (const int id=selected(t).toInt()) team->call("vault-checkin",{{"id",id}},this,[this,load](QJsonObject,QString error){
            status->setText(error.isEmpty()?tr("Checked in."):error);load();
        });
    }));
    action(row,tr("Refresh"),load);
    if (approvals) {
        auto *line=bar(v);line->addStretch();
        for (bool approve:{true,false}) needsSelection(approvals,action(line,approve?tr("Approve"):tr("Deny"),[this,approvals,approve,load]{
            if (const int id=selected(approvals).toInt()) team->call("vault-approve",{{"request",id},{"approve",approve}},this,[this,load](QJsonObject reply,QString error){
                status->setText(!error.isEmpty()?error:reply["state"].toString()=="approved"?tr("Request approved."):tr("Request denied."));load();
            });
        },approve?"":"danger"));
    }
    load();
}
void Workspace::policy() {
    auto *v=page(tr("Policy"));auto p=team->rules();bool owner=team->role()=="owner";
    v->addWidget(caption(tr("Allowed in team shares"),"field"));
    auto boxes=toggles(v,p["allow"].toInt(),511,9);
    auto *row=bar(v);
    auto *water=new QCheckBox(tr("Require viewer watermark")),*lan=new QCheckBox(tr("Same network only"));
    water->setChecked(p["watermark"].toBool());lan->setChecked(p["lan"].toBool());row->addWidget(water);row->addWidget(lan);
    auto *grid=new QGridLayout;v->addLayout(grid);
    QList<QSpinBox *> fields;
    QStringList names{"duration","idle","displays","start","end"},titles{tr("Duration (min)"),tr("Idle (min, 0 off)"),tr("Displays"),tr("From (UTC)"),tr("Until (UTC)")};
    for (int i=0;i<5;++i) {
        auto *n=number(p[names[i]].toInt(),i==1||i==3?0:1,QList<int>{1440,1440,31,23,24}[i]);
        grid->addWidget(caption(titles[i]),i/2,(i%2)*2);grid->addWidget(n,i/2,(i%2)*2+1);fields.append(n);
    }
    v->addStretch();v->addWidget(caption(tr("Daily access window. The end hour is exclusive. Only owners can change this policy.")));
    if (!owner) {v->parentWidget()->setEnabled(false);return;}
    action(v,tr("Save team policy"),[=,this]{
        if (QMessageBox::question(this,tr("Update policy"),tr("Save policy and end all team sessions and invitations?"))!=QMessageBox::Yes) return;
        QJsonObject body{{"allow",bits(boxes)},{"lan",lan->isChecked()},{"watermark",water->isChecked()}};
        for (int i=0;i<5;++i) body[names[i]]=fields[i]->value();
        execute("policy",body);
    });
}
void Workspace::audit() {
    auto *v=page(tr("Audit"));auto *t=table(v,{tr("When"),tr("Actor"),tr("Action"),tr("Details")});filter(v,t);
    v->addWidget(caption(tr("Latest 500 events. Hover for full details.")));
    auto *row=new parts::Wrap;v->addLayout(row);
    action(row,tr("Usage report"),[this]{
        auto *dialog=new QDialog(this);dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->resize(720,420);
        dialog->setWindowTitle(tr("Team usage"));
        auto *col=new QVBoxLayout(dialog);auto *line=bar(col);
        auto *days=number(30,1,365,tr(" days"));line->addWidget(days);
        auto *tableView=table(col,{tr("Host"),tr("Approvals"),tr("Viewers"),tr("Seconds"),tr("Control"),tr("Peak displays")});
        auto *note=caption(tr("Select a period and run the report."));col->addWidget(note);
        auto *save=action(line,tr("Export JSON"),[tableView]{exportData(tableView,tableView->property("events").toJsonArray());});save->setEnabled(false);
        action(line,tr("Run report"),[this,days,tableView,note,save]{
            team->call("usage",{{"days",days->value()}},tableView,[tableView,note,save](QJsonObject data,QString error){
                tableView->setRowCount(0);auto rows=data["rows"].toArray();
                save->setEnabled(!rows.isEmpty());tableView->setProperty("events",rows);
                note->setText(!error.isEmpty()?error:rows.isEmpty()?tr("No approvals during this period."):
                              tr("Seconds are measured between approval and the last successful authorization check."));
                for (auto item:rows) {
                    auto r=item.toObject();QStringList columns;
                    for (auto key:{"name","approvals","viewers","seconds","control","screens"}) columns.append(r[key].toVariant().toString());
                    add(tableView,columns,0);
                }
            });
        },"primary");
        dialog->open();
    });
    auto *save=action(row,tr("Export JSON"),[t]{exportData(t,t->property("events").toJsonArray());});save->setEnabled(false);
    action(row,tr("Load audit log"),[this,t,save]{
        team->call("audit",{},t,[this,t,save](QJsonObject result,QString error){
            status->setText(error);t->setRowCount(0);
            auto events=result["events"].toArray();t->setProperty("events",events);save->setEnabled(!events.isEmpty());
            for (auto item:events) {
                auto e=item.toObject();add(t,{date(e["at"].toInteger()),e["actor"].toString(),e["action"].toString(),e["detail"].toString()},e["id"].toInt());
            }
        });
    });
}
void Workspace::log(QString event,QString detail) {
    if (!QSettings().value("saveActivity",true).toBool()) return;
    auto rows=load("activity");
    rows.prepend(QJsonObject{{"at",QDateTime::currentSecsSinceEpoch()},{"event",event},{"detail",detail}});
    while (rows.size()>500) rows.removeLast();
    if (!store("activity",rows)) qCWarning(lcApp).noquote()<<"Could not save the local activity history in"<<QSettings().fileName()+".";
}
Library::Library(Section page,QWidget *parent,Team *client):QWidget(parent),section(page),team(client) {
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    status=caption("","warning");v->addWidget(status);
    render();
}
QString Library::title(Section section) {
    return QStringList{tr("Computers"),tr("Local history"),tr("Recordings"),"SSH"}.at(section);
}
// Saved connections, then saved computers that offer SSH, then OpenSSH's own list.
static QList<SshHost> sshHosts() {
    auto list=SshHosts::saved();
    if (!Managed::denied("personal")) list+=SshHosts::devices();
    return list+SshHosts::configured();
}
static QStringList sshColumns(const SshHost &h) {
    return {h.title(),h.device.isEmpty()?h.address():h.user,h.source==SshHost::Source::Saved?h.group:QString(),
            h.own?tr("Through FluxDesk"):h.source==SshHost::Source::Device?tr("Through FluxDesk, with an account"):h.source==SshHost::Source::Config?tr("OpenSSH configuration"):tr("Saved here")};
}
static QStringList columns(Library::Section section,const QJsonObject &entry) {
    switch (section) {
    case Library::Ssh: break;
    case Library::Computers:
        return {entry["name"].toString(),entry["group"].toString(),entry["mac"].toString(),
                entry["host"].toString(),entry["deviceId"].toString()};
    case Library::History:
        return {date(entry["at"].toInteger()),entry["event"].toString(),entry["detail"].toString(),entry["note"].toString()};
    case Library::Recordings:
        return {date(entry["at"].toInteger()),entry["format"].toString(),entry["path"].toString(),
                QLocale().formattedDataSize(entry["bytes"].toInteger()),entry["keep"].toBool()?tr("Protected"):tr("Standard")};
    }
    return {};
}
QStringList Library::searchIndex(Section section) {
    QStringList index;
    if (section==Ssh) {
        for (const auto &h:sshHosts()) index.append(sshColumns(h).join(' '));
        return index;
    }
    const auto rows=section==Recordings?RecordingIndex::entries():load(section==Computers?"computers":"activity");
    for (const auto &row:rows) index.append(columns(section,row.toObject()).join(' '));
    return index;
}
bool Library::matches(const QString &row,const QStringList &terms) {
    return std::all_of(terms.cbegin(),terms.cend(),[&](const QString &term){
        return row.contains(term,Qt::CaseInsensitive);
    });
}
void Library::filterBy(const QString &query) {
    auto *search=content->findChild<QLineEdit *>("filter");
    search->setText(query);search->setFocus();search->selectAll();
}
QString Library::filterText() const {
    return content->findChild<QLineEdit *>("filter")->text();
}
void Library::addComputer() {
    if (auto *add=content->findChild<QPushButton *>("primary");add && section==Computers) add->click();
}
void Library::render(bool keepFilter) {
    const auto previous=content && keepFilter?filterText():QString();
    if (content) {content->hide();content->deleteLater();}
    status->clear();
    content=new QWidget;
    auto *v=new QVBoxLayout(content);v->setContentsMargins(0,0,0,0);v->setSpacing(10);
    static_cast<QVBoxLayout *>(layout())->insertWidget(0,content,1);
    switch (section) {
    case History: history(v);break;
    case Recordings: recordings(v);break;
    case Computers: personal(v);break;
    case Ssh: shells(v);break;
    }
    if (!previous.isEmpty()) filterBy(previous);
}
void Library::history(QVBoxLayout *v) {
    // Activity is local to the OS profile and can be disabled independently
    // of team-server audit events.
    auto *t=table(v,{tr("When"),tr("Event"),tr("Details"),tr("Private note")});
    t->emptyText=tr("No activity yet. Completed connections and shares will appear here when history is on.");
    filter(v,t,tr("Filter by date, event, device or note"));
    auto rows=load("activity");
    for (int i=0;i<rows.size();++i) add(t,columns(History,rows.at(i).toObject()),i);
    auto *row=new parts::Wrap;v->addLayout(row);
    auto *keep=new QCheckBox(tr("Save the last 500 events"));
    keep->setChecked(QSettings().value("saveActivity",true).toBool());
    if (Managed::locked("saveActivity")) {keep->setEnabled(false);keep->setToolTip(tr("Set by your workspace."));}
    connect(keep,&QCheckBox::toggled,this,[](bool save){QSettings().setValue("saveActivity",save);});
    row->addWidget(keep);
    needsSelection(t,action(row,tr("Edit note"),[this,t,rows]() mutable {
        if (!selected(t).isValid()) return;
        int id=selected(t).toInt();auto e=rows.at(id).toObject();bool ok=false;
        auto note=QInputDialog::getText(this,tr("Session note"),tr("Local note without secrets"),QLineEdit::Normal,e["note"].toString(),&ok);
        if (!ok) return;
        auto current=load("activity");
        if (current!=rows) {render();return status->setText(tr("History changed. Select the event again."));}
        e["note"]=note.left(256);current[id]=e;
        if (store("activity",current)) render();else status->setText(tr("Cannot save note."));
    }));
    action(row,tr("Export JSON"),[this,rows]{exportData(this,rows);})->setEnabled(!rows.isEmpty());
    action(row,tr("Clear"),[this]{
        if (QMessageBox::question(this,tr("Clear local history"),tr("Delete all local activity and notes?"))==QMessageBox::Yes) {
            if (store("activity",{})) render();else status->setText(tr("Cannot clear history."));
        }
    },"danger")->setEnabled(!rows.isEmpty());
}
void Library::recordings(QVBoxLayout *v) {
    auto *index=new ui::Switch({});index->setChecked(QSettings().value("indexRecordings",false).toBool());
    v->addWidget(parts::option(tr("Index the last 500 new recordings on this device"),{},index));
    if (Managed::locked("indexRecordings")) {index->setEnabled(false);index->setToolTip(tr("Set by your workspace."));}
    connect(index,&QCheckBox::toggled,this,[](bool on){QSettings().setValue("indexRecordings",on);});
    if (auto *uploads=ArchiveQueue::controls(team)) v->addWidget(uploads);
    v->addWidget(caption(tr("Forget removes the local entry and keeps the file. Review cleanup skips protected, missing or changed files.")));
    auto rows=RecordingIndex::entries();
    auto *t=table(v,{tr("Saved"),tr("Format"),tr("Local file"),tr("Size"),tr("Retention")});
    t->emptyText=tr("New recordings will appear here when indexing is on.");
    auto *search=filter(v,t,tr("Filter by date, file, format or protection"));
    for (int i=0;i<rows.size();++i) add(t,columns(Recordings,rows.at(i).toObject()),i);
    auto *r=new parts::Wrap;v->addLayout(r);
    needsSelection(t,action(r,tr("Show folder"),[this,t,rows]{
        if (!selected(t).isValid()) return;
        auto entry=rows.at(selected(t).toInt()).toObject();
        if (!RecordingIndex::unchanged(entry)) return status->setText(tr("Recording moved, changed or unavailable."));
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(entry["path"].toString()).absolutePath())))
            status->setText(tr("Could not open the local folder."));
    }));
    auto change=[this,t,rows](bool forget) mutable {
        if (!selected(t).isValid()) return;
        if (RecordingIndex::entries()!=rows) {render();return status->setText(tr("Recordings changed. Select the file again."));}
        int i=selected(t).toInt();
        if (forget) rows.removeAt(i);
        else {
            auto item=rows.at(i).toObject();item["keep"]=!item["keep"].toBool();rows[i]=item;
        }
        if (!RecordingIndex::save(rows)) return status->setText(tr("Could not update the recording index."));
        render();
    };
    auto *protect=action(r,tr("Protect"),[change]() mutable {change(false);});
    needsSelection(t,protect);
    connect(t,&QTableWidget::currentItemChanged,protect,[t,protect,rows]{
        auto id=selected(t);
        protect->setText(id.isValid() && rows.at(id.toInt()).toObject()["keep"].toBool()?tr("Unprotect"):tr("Protect"));
    });
    needsSelection(t,action(r,tr("Forget"),[change]() mutable {change(true);}));
    action(search,tr("Refresh"),[this]{render();})->setIcon(ui::glyph(ui::Icon::Refresh));
    auto *archive=new QPushButton(tr("Archive copy…"));
    needsSelection(t,archive);
    archive->setAutoDefault(false);r->addWidget(archive);
    connect(archive,&QPushButton::clicked,this,[this,t,rows,archive]{
        if (!selected(t).isValid()) return status->setText(tr("Select a recording first."));
        auto entry=rows.at(selected(t).toInt()).toObject();
        const auto folder=QFileDialog::getExistingDirectory(this,tr("Select a local or mounted archive folder"));
        if (folder.isEmpty()) return;
        QMessageBox review(QMessageBox::Question,tr("Archive recording"),
            tr("Copy %1 to %2? People with access to that folder can read the recording. Local cleanup will leave this copy in place.").arg(entry["path"].toString(),folder),
            QMessageBox::Yes|QMessageBox::Cancel,this);
        review.setTextFormat(Qt::PlainText);review.setDefaultButton(QMessageBox::Cancel);
        if (review.exec()!=QMessageBox::Yes) return;
        if (RecordingIndex::entries()!=rows) return status->setText(tr("Recordings changed. Refresh and select again."));
        archive->setProperty("busy",true);archive->setEnabled(false);
        status->setText(tr("Copying and verifying the recording…"));
        auto *job=new QFutureWatcher<QString>(this);
        connect(job,&QFutureWatcherBase::finished,archive,[this,t,archive,job]{
            archive->setProperty("busy",false);archive->setEnabled(selected(t).isValid());
            const auto path=job->result();
            status->setText(path.isEmpty()?tr("Archive failed. Check the recording, folder and existing copies."):
                tr("Archive verified · %1").arg(QFileInfo(path).fileName()));
        });
        connect(job,&QFutureWatcherBase::finished,job,&QObject::deleteLater);
        job->setFuture(QtConcurrent::run(&RecordingIndex::archive,entry,folder));
    });
    const auto archiving=team && team->signedIn()?team->directory()["features"].toObject()["archive"].toObject():QJsonObject();
    if (archiving["enabled"].toBool() && archiving["upload"].toBool()) {
        auto *upload=new QPushButton(sending?tr("Cancel archive upload"):tr("Archive to workspace"));upload->setAutoDefault(false);r->addWidget(upload);
        if (!sending) needsSelection(t,upload);
        connect(upload,&QPushButton::clicked,this,[this,t,rows,kinds=archiving["kinds"].toArray()]{
            if (sending) return sending->cancel();
            if (!selected(t).isValid() || !team || !team->signedIn()) return;
            const auto entry=rows.at(selected(t).toInt()).toObject();
            const QFileInfo file(entry["path"].toString());
            if (!RecordingIndex::unchanged(entry)) return status->setText(tr("Recording moved, changed or unavailable."));
            const auto kind=file.suffix().toLower();
            if (!kinds.contains(kind)) return status->setText(tr("The workspace archive does not accept .%1 files.").arg(kind));
            QMessageBox review(QMessageBox::Question,tr("Archive to workspace"),tr("Upload a copy of %1 to the %2 archive? People with archive access in the workspace can download it.").arg(file.fileName(),team->title()),QMessageBox::Yes|QMessageBox::Cancel,this);
            review.setTextFormat(Qt::PlainText);review.setDefaultButton(QMessageBox::Cancel);
            if (review.exec()!=QMessageBox::Yes || !team || !team->signedIn()) return;
            const auto now=QDateTime::currentSecsSinceEpoch();
            sending=team->device()->archive(file.absoluteFilePath(),kind,qBound<qint64>(0,file.lastModified().toSecsSinceEpoch(),now));
            connect(sending,&ArchiveUpload::progress,this,[this](qint64 sent,qint64 total){
                status->setText(tr("Uploading to the workspace archive… %1%").arg(sent*100/qMax<qint64>(total,1)));
            });
            connect(sending,&ArchiveUpload::finished,this,[this](QString error,QJsonObject){
                sending.clear();render();
                status->setText(error.isEmpty()?tr("Archived. The workspace verified the upload."):error);
            });
            render();status->setText(tr("Checking the recording before upload…"));
        });
    }
    auto *retention=new parts::Wrap;v->addLayout(retention);
    retention->addWidget(caption(tr("Retention period"),"field"));
    auto *days=number(QSettings().value("recordingDays",0).toInt(),0,3650,tr(" days"));
    days->setSpecialValueText(tr("Keep all"));days->setMinimumWidth(ui::dp(170));retention->addWidget(days);
    connect(days,&QSpinBox::valueChanged,this,[](int n){QSettings().setValue("recordingDays",n);});
    action(retention,tr("Review cleanup"),[this,rows,days]{
        const auto expired=RecordingIndex::expired(rows,days->value(),QDateTime::currentSecsSinceEpoch());
        if (expired.isEmpty()) return status->setText(tr("No unchanged recordings qualify for cleanup."));
        QDialog review(this);review.setWindowTitle(tr("Review recording cleanup"));review.resize(640,360);
        auto *layout=new QVBoxLayout(&review);
        layout->addWidget(caption(tr("Move these %1 recordings to the system trash? This includes files hidden by the search filter.").arg(expired.size())));
        auto *paths=new QPlainTextEdit;paths->setReadOnly(true);layout->addWidget(paths);
        for (auto item:expired) paths->appendPlainText(item.toObject()["path"].toString());
        auto *buttons=bar(layout);
        action(buttons,tr("Cancel"),[&review]{review.reject();})->setDefault(true);
        action(buttons,tr("Move to trash"),[&review]{review.accept();},"danger");
        if (review.exec()!=QDialog::Accepted) return;
        auto current=RecordingIndex::entries();
        if (current!=rows) {render();return status->setText(tr("Recordings changed. Review cleanup again."));}
        int moved=0;
        for (int i=int(current.size())-1;i>=0;--i) {
            auto item=current.at(i).toObject();
            if (expired.contains(item) && RecordingIndex::unchanged(item) && QFile::moveToTrash(item["path"].toString())) {
                current.removeAt(i);++moved;
            }
        }
        const bool saved=RecordingIndex::save(current);
        render();status->setText(tr("%1 moved to trash. %2 skipped.").arg(moved).arg(expired.size()-moved)+
                                 (saved?QString():" "+tr("Could not update the index.")));
    });
}
bool Workspace::validTarget(QString value) {
    if (value.size()>259 || value.count(':')>1) return false;
    const auto host=value.section(':',0,0);
    if (host.size()>253) return false;
    if (value.contains(':')) {
        const auto port=value.section(':',1);
        if (!QRegularExpression(R"(\A[0-9]{1,5}\z)").match(port).hasMatch() || port.toInt()<1 || port.toInt()>65535)
            return false;
    }
    static const QRegularExpression label(R"(\A[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?\z)");
    for (auto part:host.split('.')) if (!label.match(part).hasMatch()) return false;
    if (QRegularExpression(R"(\A[0-9.]+\z)").match(host).hasMatch()) {
        const QHostAddress address(host);
        return address.protocol()==QAbstractSocket::IPv4Protocol && address.toString()==host &&
               !address.isMulticast() && address!=QHostAddress::AnyIPv4 && address!=QHostAddress::Broadcast;
    }
    return true;
}
void Library::shells(QVBoxLayout *v) {
    v->addWidget(caption(tr("Terminals, files and ports on any computer with an SSH server. Saved FluxDesk computers need no address, and no server or account where that was allowed.")));
    QString why;
    if (SshHosts::denied(&why)) {
        v->addWidget(caption(why,"warning"));
        auto *none=table(v,{tr("Name"),tr("Address"),tr("Group"),tr("From")});filter(v,none);
        return;
    }
    auto *quick=bar(v);
    auto *command=new QLineEdit;command->setObjectName("sshCommand");command->setPlaceholderText(tr("ssh me@server.example.org"));
    command->setAccessibleName(tr("SSH address or command"));command->setClearButtonEnabled(true);quick->addWidget(command,1);
    const auto run=[this,command]{
        QString why;
        auto text=command->text().trimmed();
        if (text.isEmpty()) return status->setText(tr("Enter an address, such as me@server.example.org."));
        if (!text.contains('@') && !text.startsWith("ssh ") && !text.startsWith("ssh://")) text="ssh "+text;
        const auto host=SshHosts::typed(text,&why);
        if (!host) return status->setText(why.isEmpty()?tr("Check this address."):why);
        status->clear();
        if (SshWindow::open(*host,this)) command->clear();
    };
    connect(command,&QLineEdit::returnPressed,this,run);
    action(quick,tr("Connect"),run,"primary");
    auto *t=table(v,{tr("Name"),tr("Address"),tr("Group"),tr("From")});
    t->emptyText=tr("No connections yet. Enter an address above, or choose New connection to save one.");
    auto *search=filter(v,t,tr("Filter by name, address or group"));
    const auto hosts=sshHosts();
    for (int i=0;i<hosts.size();++i) {
        add(t,sshColumns(hosts[i]),i);
        const auto source=hosts[i].source;
        t->item(i,0)->setIcon(ui::glyph(source==SshHost::Source::Device?ui::Icon::MonitorPair:source==SshHost::Source::Config?ui::Icon::File:ui::Icon::Terminal));
    }
    t->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Interactive);t->setColumnWidth(2,110);
    t->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Interactive);t->setColumnWidth(3,170);
    action(search,tr("New connection"),[this]{
        SshHost h;h.user=SshHosts::userName();
        if (SshHosts::edit(this,h)) render();
    })->setIcon(ui::glyph(ui::Icon::Plus));
    const auto open=[this,t,hosts](bool files){
        if (selected(t).isValid()) SshWindow::open(hosts.at(selected(t).toInt()),this,files?SshWindow::First::Files:SshWindow::First::Terminal);
    };
    const auto change=[this,t,hosts]{
        if (!selected(t).isValid()) return;
        auto h=hosts.at(selected(t).toInt());
        const bool copy=h.source==SshHost::Source::Config;
        if (SshHosts::edit(this,h)) {render();if (copy) status->setText(tr("Saved here as a copy. Your OpenSSH configuration stays as it is."));}
    };
    const auto remove=[this,t,hosts]{
        if (!selected(t).isValid()) return;
        const auto h=hosts.at(selected(t).toInt());
        if (h.source!=SshHost::Source::Saved) return;
        if (QMessageBox::question(this,tr("Remove connection"),tr("Remove %1? A password saved for it goes too.").arg(h.title()))!=QMessageBox::Yes) return;
        Secrets::remove(h.account());
        if (SshHosts::remove(h.id)) render();else status->setText(tr("Could not remove this connection."));
    };
    const auto share=[this,t,hosts]{
        if (!selected(t).isValid()) return;
        QApplication::clipboard()->setText(SshHosts::configBlock(hosts.at(selected(t).toInt())));
        status->setText(tr("Copied. Paste it into %1 to use this computer with ssh, scp, git and editors.").arg(QDir::toNativeSeparators(SshHosts::configPath())));
    };
    const auto key=[this]{
        QString line;
        if (const auto path=SshHosts::createKey(this,&line);!path.isEmpty()) {
            QApplication::clipboard()->setText(line);
            status->setText(tr("Created %1. The public half is on the clipboard.").arg(QDir::toNativeSeparators(path)));
        }
    };
    const auto saved=[t,hosts]{return selected(t).isValid() && hosts.at(selected(t).toInt()).source==SshHost::Source::Saved;};
    connect(t,&QTableWidget::cellDoubleClicked,this,[open]{open(false);});
    connect(new QShortcut(QKeySequence(Qt::Key_Return),t,nullptr,nullptr,Qt::WidgetShortcut),&QShortcut::activated,this,[open]{open(false);});
    connect(new QShortcut(QKeySequence(Qt::Key_Enter),t,nullptr,nullptr,Qt::WidgetShortcut),&QShortcut::activated,this,[open]{open(false);});
    connect(new QShortcut(QKeySequence(Qt::Key_Delete),t,nullptr,nullptr,Qt::WidgetShortcut),&QShortcut::activated,this,remove);
    auto *r=new parts::Wrap;v->addLayout(r);
    needsSelection(t,action(r,tr("Open terminal"),[open]{open(false);},"primary"));
    needsSelection(t,action(r,tr("Open files"),[open]{open(true);}));
    needsSelection(t,action(r,tr("Edit"),change));
    auto *more=new QPushButton(tr("More"));more->setAutoDefault(false);r->addWidget(more);
    auto *menu=new QMenu(more);more->setMenu(menu);
    const auto fill=[=,this](QMenu *m,bool all) {
        const bool some=selected(t).isValid();
        if (all) {
            m->addAction(tr("Open terminal"),this,[open]{open(false);})->setEnabled(some);
            m->addAction(tr("Open files"),this,[open]{open(true);})->setEnabled(some);
            m->addSeparator();
            m->addAction(tr("Edit…"),this,change)->setEnabled(some);
        }
        m->addAction(tr("Remove…"),this,remove)->setEnabled(saved());
        m->addAction(tr("Copy for other SSH programs"),this,share)->setEnabled(some);
        m->addSeparator();
        m->addAction(tr("Create a key…"),this,key);
    };
    connect(menu,&QMenu::aboutToShow,this,[menu,fill]{menu->clear();fill(menu,false);});
    t->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(t,&QWidget::customContextMenuRequested,this,[this,t,fill](QPoint at){
        QMenu m(this);fill(&m,true);m.exec(t->viewport()->mapToGlobal(at));
    });
    // The first one is ready to open.
    if (t->rowCount()) t->setCurrentCell(0,0);
}
void Library::personal(QVBoxLayout *v) {
    v->addWidget(caption(tr("Computers without FluxDesk"),"heading"));
    v->addWidget(caption(tr("Open them with VNC or Windows Remote Desktop, or wake them up over the network.")));
    auto *t=table(v,{tr("Computer"),tr("Group"),tr("MAC address"),tr("Host or IP"),tr("Host ID")});
    t->setMinimumHeight(ui::dp(190));
    t->emptyText=tr("Nothing here yet. Computers with FluxDesk do not need this list: connect to them with a code.");
    auto *search=filter(v,t,tr("Search by name, group or address"));auto rows=load("computers");
    for (int i=0;i<rows.size();++i) add(t,columns(Computers,rows.at(i).toObject()),i);
    auto edit=[this,rows](int id) mutable {
        QDialog d(this);d.setWindowTitle(id<0?tr("Add computer"):tr("Edit computer"));d.setMinimumWidth(455);
        auto *v=new QVBoxLayout(&d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
        v->addWidget(caption(d.windowTitle(),"heading"));
        v->addWidget(caption(tr("Give it a name and its address on the network. The MAC address is only for waking it up.")));
        auto *form=new QFormLayout;v->addLayout(form);
        auto item=id<0?QJsonObject{}:rows.at(id).toObject();
        auto *label=new QLineEdit(item["name"].toString()),*group=new QLineEdit(item["group"].toString()),*mac=new QLineEdit(item["mac"].toString());
        label->setMaxLength(48);group->setMaxLength(48);mac->setPlaceholderText("00:11:22:33:44:55");
        auto *host=new QLineEdit(item["host"].toString());host->setMaxLength(259);host->setPlaceholderText(tr("studio.example.org or 192.168.1.20"));
        form->addRow(tr("Name"),label);form->addRow(tr("Address"),host);form->addRow(tr("Group"),group);
        form->addRow(tr("MAC address"),mac);
        auto *pin=new QLineEdit(item["deviceId"].toString());
        pin->setPlaceholderText(tr("Optional · 32 hexadecimal digits"));
        form->addRow(tr("Trusted host ID"),pin);
        auto *error=caption("","error");v->addWidget(error);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
        v->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
        QJsonObject next;
        connect(buttons,&QDialogButtonBox::accepted,&d,[&]{
            const auto invalid=[&](QLineEdit *field,QString message){
                error->setText(message);field->setFocus();field->selectAll();
            };
            auto address=mac->text().trimmed().remove(':').remove('-').toUpper();
            auto target=host->text().trimmed(),fingerprint=pin->text().trimmed().toUpper();
            if (label->text().trimmed().isEmpty()) return invalid(label,tr("Enter a computer name."));
            if (!address.isEmpty() && !QRegularExpression("^[A-F0-9]{12}$").match(address).hasMatch())
                return invalid(mac,tr("Enter a valid MAC address or leave it blank."));
            if (!target.isEmpty() && !Workspace::validTarget(target))
                return invalid(host,tr("Use a hostname or IPv4 and optional port, without a URL or credentials."));
            if (!fingerprint.isEmpty() && !DeviceId::valid(fingerprint))
                return invalid(pin,tr("Check the 32 digits of the trusted host ID."));
            next={{"name",label->text().trimmed()},{"group",group->text().trimmed()},{"mac",address},
                  {"host",target},{"deviceId",fingerprint}};
            d.accept();
        });
        if (d.exec()!=QDialog::Accepted) return;
        if (load("computers")!=rows) {render();return status->setText(tr("Computers changed. Review the list and try again."));}
        if (id<0) rows.append(next);else rows[id]=next;
        if (store("computers",rows)) render(id>=0);else status->setText(tr("Cannot save computer."));
    };
    auto *r=new parts::Wrap;v->addLayout(r);
    auto *open=action(r,tr("Open with"),[]{},"soft");auto *ways=new QMenu(open);open->setMenu(ways);
    ways->setToolTipsVisible(true);needsSelection(t,open);
    auto way=[&](const QString &name,const QString &hint,std::function<void()> run) {
        auto *entry=ways->addAction(name);entry->setToolTip(hint);
        connect(entry,&QAction::triggered,open,std::move(run));
    };
    action(search,tr("Add computer"),[edit]() mutable {edit(-1);},"primary")->setIcon(ui::glyph(ui::Icon::Plus,ui::Tone::OnAccent));
    const auto joinSigned=[this,t,rows]{
        if (!selected(t).isValid()) return status->setText(tr("Select a computer first."));
        auto entry=rows.at(selected(t).toInt()).toObject();
        auto pin=entry["deviceId"].toString();
        if (!DeviceId::valid(pin)) return status->setText(tr("Edit the computer to save a verified host ID first."));
        bool accepted=false;
        auto link=QInputDialog::getText(this,tr("Connect with a signed link"),
            tr("Paste a fresh signed invitation for host ID %1").arg(pin),QLineEdit::Password,{},&accepted).trimmed();
        if (!accepted) return;
        auto parsed=DeviceId::verify(link);
        if (!parsed.matches(pin)) return status->setText(tr("Signature missing or ID mismatch. No connection made."));
        if (load("computers")!=rows) return status->setText(tr("Computers changed. Select the entry again."));
        emit verifiedHost(parsed.link);
    };
    needsSelection(t,action(r,tr("Edit"),[t,edit]() mutable {if (selected(t).isValid()) edit(selected(t).toInt());}));
    needsSelection(t,action(r,tr("Remove"),[this,t,rows]() mutable {
        if (!selected(t).isValid() || QMessageBox::question(this,tr("Remove computer"),tr("Delete this saved computer?"))!=QMessageBox::Yes) return;
        if (load("computers")!=rows) {render();return status->setText(tr("Computers changed. Select the entry again."));}
        rows.removeAt(selected(t).toInt());
        if (store("computers",rows)) render();else status->setText(tr("Cannot remove computer."));
    }));
    way("VNC",tr("For Macs with Screen Sharing on, and other VNC servers"),[this,t,rows]{
        if (!selected(t).isValid()) return;
        const auto target=rows.at(selected(t).toInt()).toObject()["host"].toString();
        if (!Workspace::validTarget(target)) return status->setText(tr("Edit the computer and save its address first."));
        // Below 100 a port is a VNC display number, as in other viewers.
        int port=target.contains(':')?target.section(':',1).toInt():5900;
        if (port<100) port+=5900;
        if (VncWindow::open(target.section(':',0,0),quint16(port),this)) status->setText(tr("Opened the VNC viewer."));
    });
#ifdef FLUX_FREERDP
    // The built-in client. Windows sign-in keeps the system's Remote Desktop app.
    way(tr("Windows Remote Desktop"),tr("Inside FluxDesk"),[this,t,rows]{
        if (!selected(t).isValid()) return;
        const auto target=rows.at(selected(t).toInt()).toObject()["host"].toString();
        if (!Workspace::validTarget(target)) return status->setText(tr("Edit the computer and save its address first."));
        const int port=target.contains(':')?target.section(':',1).toInt():3389;
        if (RdpWindow::open(target.section(':',0,0),quint16(port),this)) status->setText(tr("Opened the RDP client."));
    });
#endif
#ifdef _WIN32
    const QString protocol="RDP";
#else
    const QString protocol="VNC";
#endif
    way(protocol=="RDP"?tr("Windows Remote Desktop app"):tr("VNC in another app"),tr("Uses the app your system has for it"),[this,t,rows,protocol]{
        if (!selected(t).isValid()) return;
        auto target=rows.at(selected(t).toInt()).toObject()["host"].toString();
        if (!Workspace::validTarget(target)) return status->setText(tr("Edit the computer and save its address first."));
        if (QMessageBox::question(this,tr("Open system client"),
            tr("Open %1 for %2 in a separate application? Its authentication, permissions and connection security apply.").arg(protocol,target)+
                (protocol=="RDP"?"\n\n"+tr("In Remote Desktop, Ctrl+Alt+End opens Windows security (Ctrl+Alt+Del)."):QString()),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
#ifdef _WIN32
        wchar_t path[MAX_PATH];
        auto n=GetSystemDirectoryW(path,MAX_PATH);
        bool ok=n && n<MAX_PATH && QProcess::startDetached(QString::fromWCharArray(path,n)+"\\mstsc.exe",{"/v:"+target,"/prompt"});
#else
        bool ok=QDesktopServices::openUrl(QUrl("vnc://"+target,QUrl::StrictMode));
#endif
        if (!ok) qCWarning(lcRemote).noquote()<<"Could not open the system"<<protocol<<"client for"<<target+".";
        status->setText(ok?tr("Opened in another app. Continue in its window."):tr("There is no app for this on your computer."));
    });
#ifdef Q_OS_MACOS
    way(tr("Windows Remote Desktop app"),tr("Signs in to Windows"),[this,t,rows]{
        if (!selected(t).isValid()) return;
        const auto target=rows.at(selected(t).toInt()).toObject()["host"].toString();
        if (!Workspace::validTarget(target)) return status->setText(tr("Save the Windows computer’s name or address first."));
        if (QMessageBox::question(this,tr("Windows sign-in"),tr("Open %1 in your Windows Remote Desktop app?").arg(target),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        if (!Startup::openWindows(target)) status->setText(tr("Install a compatible Remote Desktop client to sign in to Windows."));
    });
#endif
    ways->addSeparator();
    way(tr("Signed FluxDesk link…"),tr("Checks the link against the host ID you saved"),joinSigned);
    auto *wake=action(r,tr("Wake up"),[this,t,rows]{
        if (!selected(t).isValid()) return;
        auto mac=QByteArray::fromHex(rows.at(selected(t).toInt()).toObject()["mac"].toString().toLatin1());
        if (mac.size()!=6) return status->setText(tr("To wake it up, edit the computer and save its MAC address first."));
        QUdpSocket socket;auto packet=QByteArray(6,char(255))+mac.repeated(16);
        const bool sent=socket.writeDatagram(packet,QHostAddress::Broadcast,9)==packet.size();
        if (!sent) qCWarning(lcNet).noquote()<<"Could not send a wake packet for"<<rows.at(selected(t).toInt()).toObject()["name"].toString()+":"<<socket.errorString();
        status->setText(sent?tr("Asked it to wake up. Give it a minute."):tr("Could not reach the network."));
    });
    needsSelection(t,wake);r->removeWidget(wake);r->insertWidget(1,wake);
#ifdef _WIN32
    auto *sign=new QCheckBox(tr("Sign Personal invitations"));
    sign->setChecked(DeviceId::enabled());
    sign->setToolTip(tr("Include the same public ID with every Personal invitation from this Windows profile and edition."));
    v->addWidget(sign); // Above it, as large text leaves no room beside it.
    auto *identity=bar(v);
    auto *local=new QLineEdit(DeviceId::local());local->setReadOnly(true);
    local->setPlaceholderText(tr("Signing creates a local ID"));identity->addWidget(local,1);
    connect(sign,&QCheckBox::clicked,this,[this,sign,local](bool on){
        if (!DeviceId::enable(on)) {
            sign->setChecked(DeviceId::enabled());status->setText(tr("Could not update the protected device ID."));
        }
        local->setText(DeviceId::local());
    });
    action(identity,tr("Forget ID"),[this,sign,local]{
        if (QMessageBox::question(this,tr("Forget this ID"),
            tr("Delete this signing key? Saved shortcuts on other computers will need a new ID."),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        if (!DeviceId::forget()) return status->setText(tr("Could not remove the device ID."));
        sign->setChecked(false);local->clear();
    });
#endif
}
}
