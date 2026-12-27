#include "browser.h"
#include "language.h"
#include "clipboard.h"
#include "desktopasks.h"
#include "hostcontrol.h"
#include "design.h"
#include "folder.h"
#include "localclipboard.h"
#include "log.h"
#include "managed.h"
#include "soundcodec.h"
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtConcurrentRun>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtEndian>
#include <climits>
#include <cmath>
#include <mutex>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace flux {
namespace web {
using Cipher=std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)>;
QByteArray seal(QByteArrayView plain,const QByteArray &key,const QByteArray &aad,Sender from) {
    if (key.size()!=32 || plain.isEmpty() || plain.size()>maxFile) return {};
    QByteArray packet(12+plain.size()+16,Qt::Uninitialized);
    auto *p=reinterpret_cast<uchar *>(packet.data());
    p[0]=uchar(from);
    Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    int n=0,tail=0;
    if (!ctx || RAND_bytes(p+1,11)!=1 ||
        EVP_EncryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,reinterpret_cast<const uchar *>(key.constData()),p)!=1 ||
        EVP_EncryptUpdate(ctx.get(),nullptr,&n,reinterpret_cast<const uchar *>(aad.constData()),int(aad.size()))!=1 ||
        EVP_EncryptUpdate(ctx.get(),p+12,&n,reinterpret_cast<const uchar *>(plain.data()),int(plain.size()))!=1 ||
        EVP_EncryptFinal_ex(ctx.get(),p+12+n,&tail)!=1 || n+tail!=plain.size() ||
        EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_GET_TAG,16,p+12+plain.size())!=1) return {};
    return packet.toBase64();
}
QByteArray open(QByteArrayView text,const QByteArray &key,const QByteArray &aad,Sender from,int limit) {
    if (key.size()!=32 || limit<1 || limit>maxFile || text.size()>(qint64(limit)+30)/3*4+4) return {};
    const auto decoded=QByteArray::fromBase64Encoding(text.toByteArray(),QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) return {};
    const QByteArray &packet=*decoded;
    const auto size=packet.size()-28;
    if (size<1 || size>limit || packet[0]!=char(from)) return {};
    const auto *p=reinterpret_cast<const uchar *>(packet.constData());
    QByteArray plain(size,Qt::Uninitialized);
    auto *out=reinterpret_cast<uchar *>(plain.data());
    unsigned char tag[16];
    memcpy(tag,p+12+size,16);
    Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    int n=0,tail=0;
    if (!ctx || EVP_DecryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,reinterpret_cast<const uchar *>(key.constData()),p)!=1 ||
        EVP_DecryptUpdate(ctx.get(),nullptr,&n,reinterpret_cast<const uchar *>(aad.constData()),int(aad.size()))!=1 ||
        EVP_DecryptUpdate(ctx.get(),out,&n,p+12,int(size))!=1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_TAG,16,tag)!=1 ||
        EVP_DecryptFinal_ex(ctx.get(),out+n,&tail)!=1 || n+tail!=size) return {};
    return plain;
}
QByteArray label(const QString &id,const char *kind,qint64 number,qint64 part) {
    auto text=id.toLatin1()+'.'+kind+'.'+QByteArray::number(number);
    if (part>=0) text+='.'+QByteArray::number(part);
    return text;
}
}
int GuestInput::key(QStringView code) {
    const auto digit=[&](int i){return i<code.size() && code[i]>=u'0' && code[i]<=u'9' ? code[i].unicode()-u'0' : -1;};
    if (code.size()==4 && code.startsWith(u"Key") && code[3]>=u'A' && code[3]<=u'Z') return Qt::Key_A+code[3].unicode()-u'A';
    if (code.size()==6 && code.startsWith(u"Digit") && digit(5)>=0) return Qt::Key_0+digit(5);
    if (code.size()==7 && code.startsWith(u"Numpad") && digit(6)>=0) return (Qt::Key_0+digit(6))|keypadFlag;
    if (code.size()>=2 && code.size()<=3 && code[0]==u'F' && digit(1)>0) {
        const int n=code.size()==2 ? digit(1) : digit(2)<0 ? 0 : digit(1)*10+digit(2);
        return n>=1 && n<=20 ? Qt::Key_F1+n-1 : 0;
    }
    // Command on a Mac guest arrives as Control, as in the desktop viewer.
    static const std::pair<const char16_t *,int> named[]={
        {u"Escape",Qt::Key_Escape},{u"Tab",Qt::Key_Tab},{u"CapsLock",Qt::Key_CapsLock},{u"Space",Qt::Key_Space},
        {u"ShiftLeft",Qt::Key_Shift},{u"ShiftRight",Qt::Key_Shift},{u"ControlLeft",Qt::Key_Control},
        {u"ControlRight",Qt::Key_Control},{u"AltLeft",Qt::Key_Alt},{u"AltRight",Qt::Key_AltGr},
        {u"MetaLeft",Qt::Key_Meta},{u"MetaRight",Qt::Key_Meta},{u"ContextMenu",Qt::Key_Menu},
        {u"Enter",Qt::Key_Return},{u"Backspace",Qt::Key_Backspace},{u"Insert",Qt::Key_Insert},
        {u"Delete",Qt::Key_Delete},{u"Home",Qt::Key_Home},{u"End",Qt::Key_End},{u"PageUp",Qt::Key_PageUp},
        {u"PageDown",Qt::Key_PageDown},{u"ArrowUp",Qt::Key_Up},{u"ArrowDown",Qt::Key_Down},
        {u"ArrowLeft",Qt::Key_Left},{u"ArrowRight",Qt::Key_Right},{u"Minus",Qt::Key_Minus},
        {u"Equal",Qt::Key_Equal},{u"BracketLeft",Qt::Key_BracketLeft},{u"BracketRight",Qt::Key_BracketRight},
        {u"Backslash",Qt::Key_Backslash},{u"Semicolon",Qt::Key_Semicolon},{u"Quote",Qt::Key_Apostrophe},
        {u"Backquote",Qt::Key_QuoteLeft},{u"Comma",Qt::Key_Comma},{u"Period",Qt::Key_Period},
        {u"Slash",Qt::Key_Slash},{u"NumLock",Qt::Key_NumLock},{u"NumpadDecimal",Qt::Key_Period|keypadFlag},
        {u"NumpadMultiply",Qt::Key_Asterisk|keypadFlag},{u"NumpadAdd",Qt::Key_Plus|keypadFlag},
        {u"NumpadSubtract",Qt::Key_Minus|keypadFlag},{u"NumpadDivide",Qt::Key_Slash|keypadFlag},
        {u"NumpadEnter",Qt::Key_Enter|keypadFlag},{u"NumpadEqual",Qt::Key_Equal|keypadFlag},
        {u"PrintScreen",Qt::Key_Print},{u"ScrollLock",Qt::Key_ScrollLock},{u"Pause",Qt::Key_Pause}};
    for (const auto &[name,value]:named) if (code==QStringView(name)) return value;
    return 0;
}
GuestInput::Result GuestInput::receive(const QString &id,const QByteArray &key,qint64 number,const QString &sealed,qint64 ms) {
    if (number<=last) return Skipped;
    if (number!=last+1) release();
    last=number;
    const auto plain=web::open(sealed.toLatin1(),key,web::label(id,"input",number),web::Guest,web::maxCopied);
    const auto result=plain.isEmpty()?Malformed:apply(plain,ms);
    if (result!=Applied) release();
    return result;
}
GuestInput::Result GuestInput::apply(const QByteArray &plain,qint64 ms) {
    QJsonParseError error{};
    const auto doc=QJsonDocument::fromJson(plain,&error);
    if (plain.size()>web::maxCopied || error.error!=QJsonParseError::NoError || !doc.isArray()) return Malformed;
    const auto list=doc.array();
    if (list.isEmpty() || list.size()>maxEvents) return Malformed;
    // Check the whole batch first. A bad message moves and presses nothing.
    QVector<Input> events;
    QString text;
    qint64 seen=0;
    for (const auto &item:list) {
        const auto e=item.toArray();
        const auto type=e.at(0).toString();
        int x=0,y=0,code=0;
        const auto whole=[&](int i,int low,int high,int &value){
            const auto v=e.at(i);
            if (!v.isDouble()) return false;
            const double d=v.toDouble();
            if (!(d>=low && d<=high) || d!=std::floor(d)) return false;
            value=int(d);return true;
        };
        const bool place=e.size()>=3 && whole(1,0,65535,x) && whole(2,0,65535,y);
        if (type=="move" && e.size()==3 && place) events.append({Action::Move,quint16(x),quint16(y)});
        else if ((type=="down" || type=="up") && e.size()==4 && place && whole(3,1,mouseButtons,code))
            events.append({type=="down"?Action::Down:Action::Up,quint16(x),quint16(y),code});
        else if (type=="wheel" && e.size()==4 && place && whole(3,-1200,1200,code) && code)
            events.append({Action::Scroll,quint16(x),quint16(y),code});
        else if ((type=="keydown" || type=="keyup") && e.size()==2 && e.at(1).isString()) {
            const auto name=e.at(1).toString();
            if (name.isEmpty() || name.size()>32 || !std::all_of(name.begin(),name.end(),[](QChar c){
                return c.unicode()<128 && c.isLetterOrNumber();})) return Malformed;
            // Keys without a place in the table are skipped, not typed as something else.
            if (const int k=key(name)) events.append({type=="keydown"?Action::KeyDown:Action::KeyUp,0,0,k});
        } else if (type=="release" && e.size()==1) events.append({Action::Release});
        else if (type=="paste" && list.size()==1 && e.size()==4 && key(e.at(1).toString()) && whole(2,0,INT_MAX,code)) {
            // Text comes alone with its key, so that neither arrives without the other.
            text=e.at(3).toString();seen=code;
            if (text.isEmpty() || text.contains(QChar::Null)) return Malformed;
            events.append({Action::KeyDown,0,0,key(e.at(1).toString())});
        } else return Malformed;
    }
    if (text.isEmpty() && plain.size()>web::maxInput) return Malformed;
    // Only the person at this computer answers a question shown here. The
    // viewers' input waits through their own pause, a guest's here.
    if (hostQuestionOpen()) {release();return Skipped;}
    if (refilled<0) refilled=ms;
    tokens=qMin<double>(burst,tokens+qMax<qint64>(0,ms-refilled)*perSecond/1000.);
    refilled=ms;
    if (tokens<events.size()) {tokens=0;release();return Throttled;}
    tokens-=events.size();
    if (!text.isEmpty() && paste) paste(text,seen);
    for (const auto &event:std::as_const(events)) sink(shown,event);
    return Applied;
}
void GuestClipboard::start() {
    if (on) return;
    on=true;
    auto &local=LocalClipboard::shared();
    local.watch(this);
    connect(&local,&LocalClipboard::changed,this,&GuestClipboard::copied);
    revision=local.revision();
    greet();
}
void GuestClipboard::stop() {
    if (!on) return;
    on=false;waiting.clear();
    auto &local=LocalClipboard::shared();
    disconnect(&local,nullptr,this,nullptr);
    local.unwatch(this);
}
void GuestClipboard::greet() {
    if (on && waiting.isEmpty()) tell(Ready);
}
void GuestClipboard::tell(Kind kind,const QByteArray &text) {
    waiting=char(kind)+text;
    ++number;
    if (kind!=Ready) newest=number;
}
void GuestClipboard::copied() {
    revision=LocalClipboard::shared().revision();
    const auto *data=qApp->clipboard()->mimeData();
    // Emptied. The guest's own text is the only one left.
    if (!data || data->formats().isEmpty()) return tell(Ready);
    ClipboardContents::Kept why;
    const auto text=ClipboardContents::take(data,false,false,false,why).text.text.toUtf8();
    if (text.size()>web::maxCopied || (why==ClipboardContents::Kept::TooLarge && data->hasText())) tell(TooLong);
    // A picture, a file or a password stays here. The guest hears that there
    // is something newer, or its next paste would replace it.
    else if (text.isEmpty()) tell(Other);
    else tell(Text,text);
}
void GuestClipboard::look() {
    // What another session brought is newer too, but is not passed on.
    if (const auto now=LocalClipboard::shared().revision();now!=revision) {revision=now;tell(Other);}
}
GuestClipboard::News GuestClipboard::take() {
    if (!on) return {};
    look();
    return {number,std::exchange(waiting,{})};
}
void GuestClipboard::paste(const QString &text,qint64 seen) {
    if (!on) return;
    look();
    // Someone copied here a moment ago, which the guest's page did not know. That is what the key pastes.
    if (seen<newest) return;
    auto &local=LocalClipboard::shared();
    local.place(ClipboardText{text,{}}.mime(),this);
    revision=local.revision();
}
QString GuestFile::portable(const QString &name) {
    static const QRegularExpression refused(R"([\\/:*?"<>|\p{C}])");
    // Device names and trailing dots are not files on Windows.
    static const QRegularExpression reserved(R"(^(con|prn|aux|nul|com[0-9\x{b9}\x{b2}\x{b3}]|lpt[0-9\x{b9}\x{b2}\x{b3}]) *(?:\.|$)|[. ]$)",
                                             QRegularExpression::CaseInsensitiveOption);
    if (name.trimmed().isEmpty() || name=="." || name==".." || name.toUtf8().size()>240 || name.contains(refused)) return {};
    return name.contains(reserved)?QStringLiteral("download"):name;
}
GuestFile::Offer GuestFile::parse(const QByteArray &plain,qint64 size) {
    const auto meta=QJsonDocument::fromJson(plain).object();
    const auto sum=meta["sha256"].toString();
    static const QRegularExpression hex("^[0-9a-f]{64}$");
    Offer offer{portable(meta["name"].toString()),size,QByteArray::fromHex(sum.toLatin1())};
    if (size<1 || size>web::maxFile || meta["size"].toInteger(-1)!=size || !hex.match(sum).hasMatch()) offer.name.clear();
    return offer;
}
QString GuestFile::begin(const QString &into,const QString &label,qint64 size,const QByteArray &sha256) {
    cancel();
    name=portable(label);
    if (name.isEmpty() || size<1 || size>web::maxFile || sha256.size()!=32) return tr("The guest offered an invalid file.");
    if (into.isEmpty() || !QFileInfo(into).isDir()) return tr("Choose a folder for files from the guest.");
    auto next=std::make_unique<QTemporaryFile>(QDir(into).filePath(".fluxdesk-XXXXXX.part"));
    if (!next->open() || next->fileName().isEmpty()) {
        qCWarning(lcFiles).noquote()<<"Could not receive a file from the browser guest in"<<QDir::toNativeSeparators(into)+":"<<next->errorString();
        return tr("Cannot save to the chosen folder.");
    }
    setHidden(next->fileName(),true);
    staging=std::move(next);folder=QDir(into).absolutePath();expected=sha256;total=size;received=0;
    hash.reset();
    return {};
}
QString GuestFile::add(const QByteArray &bytes) {
    if (!staging) return tr("No file is being received.");
    // Every chunk but the last is full, so a shorter one means data is missing.
    if (bytes.size()!=qMin<qint64>(web::chunk,total-received) || bytes.isEmpty()) {
        cancel();return tr("The file from the guest did not arrive intact.");
    }
    if (staging->write(bytes)!=bytes.size()) {
        qCWarning(lcFiles).noquote()<<"Could not write the file"<<name<<"from the browser guest:"<<staging->errorString();
        cancel();return tr("Cannot write the file from the guest.");
    }
    hash.addData(bytes);received+=bytes.size();
    return {};
}
// Another program may create the same name meanwhile, so rely on a rename
// that fails if the destination exists.
QString GuestFile::keep(QString &error) {
    if (!complete() || !staging->flush() || staging->size()!=total || hash.result()!=expected) {
        qCWarning(lcFiles).noquote()<<"Discarded the file"<<name<<"from the browser guest: it is incomplete or does not match its checksum.";
        cancel();error=tr("The file from the guest does not match its checksum.");return {};
    }
    for (int i=0;i<10000;++i) {
        const auto path=unusedPath(folder,name,i);
        if (QFileInfo::exists(path) || QFileInfo(path).isSymLink()) continue;
        if (staging->rename(path)) {staging->setAutoRemove(false);staging.reset();setHidden(path,false);return path;}
        if (!QFileInfo::exists(path)) break;
    }
    qCWarning(lcFiles).noquote()<<"Could not save the file"<<name<<"from the browser guest in"<<QDir::toNativeSeparators(folder)+":"<<staging->errorString();
    cancel();error=tr("Cannot save the file from the guest.");return {};
}
struct BrowserShare::Tap {
    std::mutex lock;
    QByteArray pcm;
    void add(QByteArray more) {
        std::lock_guard guard(lock);
        // A second of waiting sound means the host fell behind. Stay current.
        if (pcm.size()+more.size()>192000) pcm.clear();
        pcm+=more;
    }
    QByteArray take() {std::lock_guard guard(lock);return std::exchange(pcm,{});}
};
BrowserShare::BrowserShare(Team *client,QWidget *parent,Link::InputSink sink)
    : QDialog(parent),team(client),output(std::move(sink)) {
    setWindowTitle(tr("FluxDesk · Browser guest"));
    setFixedWidth(520);
    auto *col=new QVBoxLayout(this);col->setContentsMargins(24,24,24,24);col->setSpacing(14);
    auto *title=new QLabel(tr("Share one display"));title->setObjectName("heading");col->addWidget(title);
    choice=new ui::Combo;
    for (auto *s:qApp->screens()) {
        displays.append(s);
        choice->addItem(QString("%1   ·   %2 × %3").arg(s->name()).arg(s->size().width()).arg(s->size().height()));
    }
    col->addWidget(choice);
    status=new QLabel(tr("An external guest can view this display after approval. No account required. The link expires in five minutes. The session lasts up to 30 minutes."));
    status->setTextFormat(Qt::PlainText);status->setWordWrap(true);col->addWidget(status);
    auto *rights=new QLabel(tr("The guest can also, once approved and only while checked:"));
    rights->setWordWrap(true);col->addWidget(rights);
    sound=new QCheckBox(tr("Sound · hear what this computer plays"));
    files=new QCheckBox(tr("Files · send and receive files up to 64 MiB"));
    const auto me=team?team->member(team->directory()["me"].toInt()):QJsonObject();
    const int policy=team?team->rules()["allow"].toInt()&me["allow"].toInt(511):0;
    // Copied text goes with control, as in a native session, unless a policy keeps it on each computer.
    copies=(policy&Clipboard) && !Managed::denied("clipboardSync");
    control=new QCheckBox(copies?tr("Control · use the pointer, keyboard and copied text"):tr("Control · use the pointer and keyboard"));
    for (auto [box,bit]:{std::pair{control,int(WebControl)},std::pair{sound,int(WebSound)},std::pair{files,int(WebFiles)}}) {
        col->addWidget(box);
        if (!(policy&bit)) {box->setEnabled(false);box->setToolTip(tr("The workspace policy does not allow this."));}
        connect(box,&QCheckBox::toggled,this,[this,bit](bool on){grant(bit,on);});
    }
    if (!soundSupported()) {sound->setEnabled(false);sound->setToolTip(tr("This system cannot share its sound."));}
    transfer=new QLabel;transfer->setTextFormat(Qt::PlainText);transfer->setWordWrap(true);transfer->hide();
    col->addWidget(transfer);
    auto *row=new QHBoxLayout;row->setSpacing(10);
    sendFile=new QPushButton(tr("Send a file…"));acceptFile=new QPushButton(tr("Accept file"));declineFile=new QPushButton(tr("Decline"));
    for (auto *b:{sendFile,acceptFile,declineFile}) {b->setAutoDefault(false);b->hide();row->addWidget(b);}
    row->addStretch();col->addLayout(row);
    connect(sendFile,&QPushButton::clicked,this,&BrowserShare::offerFile);
    connect(acceptFile,&QPushButton::clicked,this,[this]{decide(true);});
    connect(declineFile,&QPushButton::clicked,this,[this]{decide(false);});
    create=new QPushButton(tr("Create browser link"));copy=new QPushButton(tr("Copy private link"));
    approve=new QPushButton(tr("Allow viewing"));
    auto *cancel=new QPushButton(tr("Stop and close"));
    for (auto *b:{create,copy,approve,cancel}) {
        b->setAutoDefault(false);b->setObjectName(b==cancel?"danger":"primary");col->addWidget(b);
    }
    copy->hide();approve->hide();
    connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
    connect(this,&QDialog::finished,this,[this]{finish({});});
    connect(copy,&QPushButton::clicked,this,[this]{
        if (!link.isEmpty()) {qApp->clipboard()->setText(link);copy->setText(tr("Copied · copy again"));}
    });
    connect(create,&QPushButton::clicked,this,&BrowserShare::start);
    connect(approve,&QPushButton::clicked,this,[this]{
        if (ended || code.isEmpty() || live || !screen) return;
        approve->hide();status->setText(tr("Checking approval…"));
        team->call("web-approve",{{"id",id},{"code",code}},this,[this](QJsonObject r,QString error){
            if (ended) return;
            if (!error.isEmpty() || r["state"]!="approved") return finish(error.isEmpty()?tr("Approval failed."):error);
            live=true;
            qCInfo(lcTeam).noquote()<<"Approved the browser guest on display"<<(screen?screen->name():QString())+".";
            if (wanted) sendGrants();
            step();
        });
    });
    timer.setSingleShot(true);connect(&timer,&QTimer::timeout,this,&BrowserShare::step);
}
namespace {
// A guest's input goes the same way as a native viewer's, which administrator access would carry to programs that run
// as administrator. So that ends once a guest may control here, and stays refused until control ends.
struct GuestControl final : QObject {
    explicit GuestControl(QObject *share) : QObject(share) {setObjectName("guestControl");}
    const ElevationBar bar;
};
void guestControl(QObject *share,bool on) {
    auto *held=share->findChild<QObject *>("guestControl",Qt::FindDirectChildrenOnly);
    if (on && !held) new GuestControl(share);
    if (!on) delete held;
}
}
BrowserShare::~BrowserShare() {ui::silenceDialogs(this);finish({});}
std::optional<Display> BrowserShare::nativeDisplay(QScreen *screen) {
    if (!screen) return {};
    const auto all=flux::displays();
    // Windows and X11 name screens as Qt does. macOS shares coordinates in points.
    for (const auto &d:all) if (!d.portal && d.id==screen->name()) return d;
    for (const auto &d:all) if (!d.portal && d.bounds==screen->geometry()) return d;
    if (all.size()==1 && qApp->screens().size()==1 && !all.first().portal) return all.first();
    return {};
}
void BrowserShare::clearSecret() {
    if (!link.isEmpty() && qApp->clipboard()->text()==link) qApp->clipboard()->clear();
    link.clear();copy->hide();
}
void BrowserShare::note(const QString &text) {
    transfer->setText(text);transfer->setVisible(!text.isEmpty());
}
int BrowserShare::pace() const {
    // Guest input and files wait on the server until the next poll.
    return wanted&granted&(WebControl|WebFiles) ? 80 : 170;
}
void BrowserShare::finish(QString why) {
    if (ended) return;
    ended=true;timer.stop();guestControl(this,false);clipboard.stop();
    if (!why.isEmpty()) qCWarning(lcTeam).noquote()<<"The browser guest share ended:"<<why;
    else if (!id.isEmpty()) qCInfo(lcTeam).noquote()<<"The browser guest share ended.";
    if (input) input->release();
    soundSource.reset();loopback.reset();tap.reset();encoder.reset();
    upload.cancel();out={};
    clearSecret();key.fill(0);previous={};approve->hide();create->hide();
    for (auto *b:{sendFile,acceptFile,declineFile}) b->hide();
    for (auto *box:{control,sound,files}) box->setEnabled(false);
    if (team && !id.isEmpty()) team->call("end",{{"id",id}},team,[](auto,auto){});
    if (!why.isEmpty()) status->setText(why);
}
void BrowserShare::start() {
    if (ended || !create->isEnabled()) return;
    screen=displays.value(choice->currentIndex());
    if (!screen) return finish(tr("Display unavailable. Reopen to refresh."));
#ifdef Q_OS_LINUX
    // Through Xwayland there is a picture of nothing.
    if (qApp->platformName()!="xcb" || DesktopAsks::here()) return finish(tr("Browser guests require X11. Use Share for a Wayland session."));
#endif
    QString error;
    if (!requestPermissions(false,error)) return finish(error);
    if (!place() && (wanted&WebControl)) {
        const QSignalBlocker block(control);
        control->setChecked(false);wanted&=~WebControl;guestControl(this,false);
        note(tr("Control is unavailable for this display."));
    }
    key.resize(32);
    if (RAND_bytes(reinterpret_cast<uchar *>(key.data()),32)!=1) return finish(tr("Unable to create a private link."));
    choice->setEnabled(false);create->setEnabled(false);
    team->call("web-create",{},this,[this](QJsonObject result,QString failure){
        if (ended) return;
        id=result["id"].toString();
        auto token=result["token"].toString();
        if (!failure.isEmpty()) return finish(failure);
        if (!QRegularExpression("^[a-f0-9]{24}$").match(id).hasMatch() ||
            !QRegularExpression("^[a-zA-Z0-9_-]{43}$").match(token).hasMatch()) return finish(tr("Invalid browser invitation."));
        auto url=team->origin();url.setPath("/watch");
        auto secret=key.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals);
        url.setFragment(id+"."+token+"."+QString::fromLatin1(secret));
        link=url.toString();create->hide();copy->show();
        qCInfo(lcTeam).noquote()<<"Created a browser guest invitation for display"<<(screen?screen->name():QString())+". Waiting for the guest.";
        status->setText(tr("Send the link privately. No screen is captured until you approve."));
        step();
    });
}
void BrowserShare::grant(int bit,bool on) {
    if (ended) return;
    if (on && bit==WebControl) {
        QString error;
        if (!place()) error=tr("Control is unavailable for this display.");
        else requestPermissions(true,error);
        if (!error.isEmpty()) {
            const QSignalBlocker block(control);
            control->setChecked(false);
            return note(error);
        }
    }
    if (on) {wanted|=bit;if (bit==WebControl) guestControl(this,true);}
    else {wanted&=~bit;stop(bit);}
    if (live) sendGrants();
}
// Input goes to the native display behind the shared screen. After a new
// resolution or arrangement it is found again, or there is no control.
bool BrowserShare::place() {
    auto *target=screen ? screen.data() : displays.value(choice->currentIndex()).data();
    const auto next=nativeDisplay(target);
    placed=target ? target->geometry() : QRect();
    if (input) input->release();
    if (!next) {shown.reset();input.reset();return false;}
    if (!input || shown->id!=next->id || shown->bounds!=next->bounds) aim(*next);
    return true;
}
void BrowserShare::aim(const Display &target) {
    if (!shared) shared=std::make_shared<SharedInput>(output);
    shown=target;
    input=std::make_unique<GuestInput>(shared->participant(),target);
    input->paste=[this](const QString &text,qint64 seen){clipboard.paste(text,seen);};
}
void BrowserShare::sendGrants() {
    const int asked=wanted;
    granting=true;
    team->call("web-allow",{{"id",id},{"control",bool(asked&WebControl)},{"sound",bool(asked&WebSound)},
                            {"files",bool(asked&WebFiles)}},this,[this,asked](QJsonObject r,QString error){
        granting=false;
        if (ended) return;
        if (error.isEmpty()) {
            granted=r["allow"].toInt()&asked;
            clipboard.greet(); // The server dropped the last one if control was off for a moment.
            return;
        }
        // Keep only what the server confirmed earlier.
        const int keep=wanted&granted;
        stop(wanted&~keep);wanted=keep;
        for (auto [box,bit]:{std::pair{control,int(WebControl)},std::pair{sound,int(WebSound)},std::pair{files,int(WebFiles)}}) {
            const QSignalBlocker block(box);
            box->setChecked(wanted&bit);
        }
        note(error);
    });
}
// The guest loses a grant here first, before the server hears about it.
void BrowserShare::stop(int bits) {
    if ((bits&WebControl) && input) {input->release();strikes=0;}
    if (bits&WebControl) {guestControl(this,false);clipboard.stop();}
    if (bits&WebSound) {soundSource.reset();loopback.reset();tap.reset();encoder.reset();soundPcm.clear();codec.clear();}
    if (bits&WebFiles) {
        if (!out.name.isEmpty() || upload.active()) note(tr("File transfers stopped."));
        out.name.clear();out.bytes.clear();out.next=0;
        upload.cancel();uploadNumber=0;offered=0;
        sendFile->setText(tr("Send a file…"));
        for (auto *b:{sendFile,acceptFile,declineFile}) b->hide();
    }
}
void BrowserShare::step() {
    if (ended) return;
    if (!screen || !team || !team->signedIn()) return finish(tr("Display or sign-in unavailable."));
    // Polls for guest input come often. Pictures keep their usual pace.
    if (!live || (pictured.isValid() && pictured.elapsed()<170)) return publish();
    pictured.start();
    if (input && screen->geometry()!=placed && !place() && (wanted&WebControl)) {
        {const QSignalBlocker block(control);control->setChecked(false);}
        wanted&=~WebControl;stop(WebControl);sendGrants();
        note(tr("The display changed. Control is off."));
    }
    auto image=screen->grabWindow(0).toImage();
    if (image.isNull()) return finish(tr("Cannot capture the selected screen."));
    // Only capture on the GUI thread. The next timer is armed after the
    // reply, so there is never a queue of stale or unapproved screenshots.
    auto *job=new QFutureWatcher<Frame>(this);
    connect(job,&QFutureWatcherBase::finished,this,[this,job]{
        job->deleteLater();
        if (ended) return;
        if (!screen || !team || !team->signedIn()) return finish(tr("Display or sign-in unavailable."));
        auto result=job->result();
        if (!result.error.isEmpty()) return finish(result.error);
        previous=std::move(result.marked);
        publish(result.packet);
    });
    job->setFuture(QtConcurrent::run(&BrowserShare::prepare,std::move(image),previous,
        tr("%1 · Browser guest · %2").arg(team->title(),code),key,id,seq+1));
}
void BrowserShare::publish(const QByteArray &frame) {
    QJsonObject body{{"id",id}};
    if (!frame.isEmpty()) {
        body["frame"]=QString::fromLatin1(frame);body["seq"]=++seq;
    }
    team->call(frame.isEmpty()?"web-poll":"web-frame",body,this,[this](QJsonObject r,QString error){
        if (ended) return;
        if (!error.isEmpty()) return finish(error);
        if (live && r["state"]=="approved") {
            status->setText(tr("Sharing with a browser guest · %1 seconds left").arg(r["seconds"].toInt()));
            relay(r);
            if (!ended) timer.start(pace());
        } else if (!live && r["state"]=="claimed") {
            clearSecret();code=r["code"].toString();
            if (!QRegularExpression("^[0-9]{6}$").match(code).hasMatch()) return finish(tr("Invalid guest code."));
            status->setText(tr("Confirm the guest reads this code to you within one minute. Only allow a match.")+"\n\n"+code);
            approve->show();
            QTimer::singleShot(60000,this,[this]{if (!live && !ended) finish(tr("Browser approval expired."));});
        } else if (!live && r["state"]=="waiting") timer.start(900);
        else finish(tr("The guest has disconnected."));
    });
}
void BrowserShare::relay(const QJsonObject &r) {
    granted=r["allow"].toInt();
    // A revocation that did not reach the server goes again.
    if ((granted&~wanted) && !granting) sendGrants();
    const int active=wanted&granted;
    if ((active&WebControl) && copies && !Managed::denied("clipboardSync")) clipboard.start();
    else clipboard.stop();
    if (active&WebControl) guestInput(r["input"].toArray());
    if (ended) return;
    pumpClipboard();
    listen(active&WebSound ? r["listen"].toString() : QString());
    pumpSound();
    sendFile->setVisible(active&WebFiles);
    if (!(active&WebFiles)) return;
    incoming(r["incoming"].toObject());
    if (!ended) outgoing(r["outgoing"].toObject());
}
void BrowserShare::guestInput(const QJsonArray &messages) {
    if (!input) return;
    for (const auto &item:messages) {
        const auto message=item.toObject();
        const auto result=input->receive(id,key,message["seq"].toInteger(-1),message["data"].toString(),micros()/1000);
        if (result==GuestInput::Malformed && ++strikes>=3) {
            // Fail closed. The host can allow control again.
            qCWarning(lcTeam).noquote()<<"The browser guest sent invalid input three times. Control is off until the host allows it again.";
            {const QSignalBlocker block(control);control->setChecked(false);}
            wanted&=~WebControl;stop(WebControl);sendGrants();
            return note(tr("The guest sent invalid input. Control is off."));
        }
    }
}
void BrowserShare::pumpClipboard() {
    if (clipBusy) return;
    const auto news=clipboard.take();
    if (news.plain.isEmpty()) return;
    clipBusy=true;
    const auto data=web::seal(news.plain,key,web::label(id,"clip",news.number));
    team->call("web-clip",{{"id",id},{"seq",news.number},{"data",QString::fromLatin1(data)}},this,
               [this](QJsonObject,QString){clipBusy=false;});
}
void BrowserShare::listen(const QString &asked) {
    if (asked!="opus" && asked!="pcm") {
        if (tap) stop(WebSound);
        return;
    }
    // Opus needs the codec of the full edition and a guest that decodes it.
    const QString use=asked=="opus" && SoundEncoder::available() ? "opus" : "pcm";
    if (use!=codec) {
        codec=use;soundPcm.clear();encoder.reset();
        if (use=="opus") {
            encoder=std::make_unique<SoundEncoder>(64);
            if (!encoder->ready()) {encoder.reset();codec="pcm";}
        }
    }
    if (tap) return;
    auto next=std::make_shared<Tap>();
    tap=next;
    Sound sink=[next](QByteArray pcm){next->add(std::move(pcm));};
    const auto refuse=[this]{
        {const QSignalBlocker block(sound);sound->setChecked(false);}
        wanted&=~WebSound;stop(WebSound);sendGrants();
        note(tr("This computer cannot share its sound."));
    };
#if defined(_WIN32) || defined(Q_OS_LINUX)
    loopback=std::make_unique<Audio>();
    if (!loopback->start(sink)) refuse();
#elif defined(__APPLE__)
    // ScreenCaptureKit hears the system together with a picture. The smallest
    // one at one frame per second is enough, and the browser frames stay as they are.
    auto display=shown ? *shown : flux::displays().value(0);
    display.pixels=QSize(64,64);
    auto *job=new QFutureWatcher<std::shared_ptr<Capture>>(this);
    connect(job,&QFutureWatcherBase::finished,this,[this,job,next,refuse]{
        job->deleteLater();
        auto source=job->result();
        if (ended || tap!=next) return;
        if (!source) return refuse();
        soundSource=std::move(source);
    });
    job->setFuture(QtConcurrent::run([display,sink]()->std::shared_ptr<Capture>{
        try {return capture(display,1,sink);}
        catch (const std::exception &error) {
            qCWarning(lcTeam).noquote()<<"Could not capture system sound for the browser guest:"<<error.what();
            return {};
        }
    }));
#else
    Q_UNUSED(sink);refuse();
#endif
}
QByteArray BrowserShare::soundChunk(const QByteArray &pcm,SoundEncoder *opus) {
    if (opus) {
        QByteArray out(1,'\2');
        for (const auto &packet:opus->add(pcm)) {
            if (packet.isEmpty() || packet.size()>1500) continue;
            char size[2];
            qToBigEndian(quint16(packet.size()),size);
            out.append(size,2).append(packet);
        }
        return out.size()>1?out:QByteArray();
    }
    // Each sample at 16 kHz is the average of three stereo frames.
    const auto frames=pcm.size()/12;
    if (!frames) return {};
    QByteArray out(1+frames*2,Qt::Uninitialized);
    out[0]='\1';
    for (qsizetype i=0;i<frames;++i) {
        int sum=0;
        for (int k=0;k<6;++k) sum+=qFromLittleEndian<qint16>(pcm.constData()+(i*6+k)*2);
        qToLittleEndian(qint16(sum/6),out.data()+1+i*2);
    }
    return out;
}
void BrowserShare::pumpSound() {
    if (!tap || soundBusy || codec.isEmpty() || !(wanted&granted&WebSound)) return;
    constexpr int least=48000*4/5; // 200 ms, a multiple of three frames.
    soundPcm+=tap->take();
    if (soundPcm.size()>5*least) soundPcm=soundPcm.right(least);
    if (soundPcm.size()<least) return;
    const auto pcm=soundPcm.left(least);
    soundPcm.remove(0,least);
    // Programs often play silence. Nobody has to hear it for long.
    silent=std::all_of(pcm.begin(),pcm.end(),[](char c){return !c;}) ? silent+pcm.size() : 0;
    if (silent>192000) return;
    const auto plain=soundChunk(pcm,encoder.get());
    const auto next=soundSeq+1;
    const auto data=plain.isEmpty()?QByteArray():web::seal(plain,key,web::label(id,"sound",next));
    if (data.isEmpty()) return;
    // Numbers only grow, also after a failure, so a lost reply never stalls sound.
    soundSeq=next;soundBusy=true;
    team->call("web-sound",{{"id",id},{"seq",next},{"data",QString::fromLatin1(data)}},this,
               [this](QJsonObject,QString){soundBusy=false;if (!ended) pumpSound();});
}
void BrowserShare::offerFile() {
    if (ended || !live || !(wanted&granted&WebFiles)) return;
    if (!out.name.isEmpty()) {
        team->call("web-offer",{{"id",id},{"file",out.number},{"cancel",true}},this,[](auto,auto){});
        out.name.clear();out.bytes.clear();out.next=0;sendFile->setText(tr("Send a file…"));
        return note(tr("Stopped sending the file."));
    }
    auto *pick=new QFileDialog(this,tr("Send a file to the browser guest"));
    pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::ExistingFile);
    connect(pick,&QFileDialog::fileSelected,this,&BrowserShare::offer);
    pick->open();
}
void BrowserShare::offer(const QString &path) {
    if (ended || path.isEmpty() || !(wanted&granted&WebFiles) || !out.name.isEmpty()) return;
    const QFileInfo info(path);
    const auto name=GuestFile::portable(info.fileName());
    QFile file(path);
    if (!info.isFile() || info.isSymLink() || info.size()<1 || info.size()>web::maxFile || name.isEmpty() ||
        !file.open(QIODevice::ReadOnly)) return note(tr("Choose a readable file of up to 64 MiB with a portable name."));
    auto bytes=file.readAll();
    if (bytes.size()!=info.size()) return note(tr("The file changed while it was read. Try again."));
    const int number=out.number+1;
    const auto meta=QJsonDocument(QJsonObject{{"name",name},{"size",bytes.size()},
        {"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())}}).toJson(QJsonDocument::Compact);
    const auto sealed=web::seal(meta,key,web::label(id,"offer",number));
    sendFile->setEnabled(false);
    team->call("web-offer",{{"id",id},{"file",number},{"size",bytes.size()},{"meta",QString::fromLatin1(sealed)}},this,
               [this,number,name,bytes](QJsonObject,QString error){
        if (ended) return;
        sendFile->setEnabled(true);
        if (!error.isEmpty()) return note(error);
        out={number,name,bytes,0,false};
        sendFile->setText(tr("Stop sending"));
        note(tr("Waiting for the guest to accept %1.").arg(name));
    });
}
void BrowserShare::outgoing(const QJsonObject &state) {
    if (out.name.isEmpty() || state["file"].toInt()!=out.number) return;
    const auto what=state["state"].toString();
    if (what=="declined" || what=="cancelled" || what=="done") {
        note(what=="done" ? tr("The guest received %1.").arg(out.name) :
             what=="declined" ? tr("The guest declined %1.").arg(out.name) : tr("Sending %1 stopped.").arg(out.name));
        out.name.clear();out.bytes.clear();out.next=0;sendFile->setText(tr("Send a file…"));
        return;
    }
    if (what!="accepted") return;
    // A reply may have been lost. The server knows how far it got.
    out.next=qMax(out.next,state["next"].toInt());
    if (state["room"].toInt()>0) pumpFile();
}
void BrowserShare::pumpFile() {
    const qint64 at=qint64(out.next)*web::chunk;
    if (out.busy || out.name.isEmpty() || at>=out.bytes.size()) return;
    const auto data=web::seal(QByteArrayView(out.bytes).mid(at,web::chunk),key,web::label(id,"down",out.number,out.next));
    if (data.isEmpty()) return;
    out.busy=true;
    team->call("web-chunk",{{"id",id},{"file",out.number},{"index",out.next},{"data",QString::fromLatin1(data)}},this,
               [this,number=out.number,index=out.next](QJsonObject r,QString error){
        if (ended || number!=out.number) return;
        out.busy=false;
        // A full queue or a lost reply. The next poll tells where to go on.
        if (!error.isEmpty() || out.name.isEmpty()) return;
        out.next=qMax(out.next,index+1);
        note(tr("Sending %1 · %2%").arg(out.name).arg(qMin<qint64>(100,qint64(out.next)*web::chunk*100/out.bytes.size())));
        outgoing(r["outgoing"].toObject());
    });
}
void BrowserShare::incoming(const QJsonObject &state) {
    const int number=state["file"].toInt();
    const auto what=state["state"].toString();
    if (number<=0) return;
    const auto fail=[this,number](const QString &why){
        upload.cancel();uploadNumber=0;
        team->call("web-accept",{{"id",id},{"file",number},{"accept",false}},this,[](auto,auto){});
        note(why);
    };
    if (what=="offered") {
        if (number==offered || number<=lastUpload || upload.active()) return;
        offered=lastUpload=number;
        proposal=GuestFile::parse(web::open(state["meta"].toString().toLatin1(),key,web::label(id,"upload",number),
                                            web::Guest,1024),state["size"].toInteger());
        if (proposal.name.isEmpty()) {
            offered=0;
            return fail(tr("The guest offered a file with an invalid name or size. It was declined."));
        }
        note(tr("The guest wants to send %1 (%2). Accept only files you expect.")
             .arg(proposal.name,QLocale().formattedDataSize(proposal.size)));
        acceptFile->show();declineFile->show();
        return;
    }
    if (number==offered && what=="cancelled") {
        offered=0;acceptFile->hide();declineFile->hide();
        return note(tr("The guest withdrew %1.").arg(proposal.name));
    }
    if (number!=uploadNumber) return;
    if (what=="cancelled" || what=="declined") {
        upload.cancel();uploadNumber=0;
        return note(tr("The guest stopped sending %1.").arg(proposal.name));
    }
    const auto chunks=state["chunks"].toArray();
    for (const auto &item:chunks) {
        const auto chunk=item.toObject();
        if (chunk["index"].toInt(-1)!=uploadNext) return fail(tr("Parts of the file from the guest are missing."));
        const auto bytes=web::open(chunk["data"].toString().toLatin1(),key,web::label(id,"up",number,uploadNext),
                                   web::Guest,web::chunk);
        const auto error=bytes.isEmpty()?tr("The file from the guest did not arrive intact."):upload.add(bytes);
        if (!error.isEmpty()) return fail(error);
        ++uploadNext;
    }
    if (upload.complete()) {
        QString error;
        const auto path=upload.keep(error);
        uploadNumber=0;
        return note(path.isEmpty()?error:tr("Saved %1.").arg(QDir::toNativeSeparators(path)));
    }
    if (!chunks.isEmpty()) note(tr("Receiving %1 · %2%").arg(proposal.name).arg(upload.done()*100/upload.size()));
}
void BrowserShare::decide(bool accept) {
    acceptFile->hide();declineFile->hide();
    const int number=std::exchange(offered,0);
    if (ended || !number || !(wanted&granted&WebFiles)) return;
    if (accept && (folder.isEmpty() || !QFileInfo(folder).isDir())) {
        auto *pick=new QFileDialog(this,tr("Save files from the browser guest"),QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
        pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::Directory);pick->setOption(QFileDialog::ShowDirsOnly);
        connect(pick,&QDialog::finished,this,[this,pick,number](int result){
            if (ended || !(wanted&granted&WebFiles)) return;
            folder=result==QDialog::Accepted?pick->selectedFiles().value(0):QString();
            answerFile(number,!folder.isEmpty());
        });
        return pick->open();
    }
    answerFile(number,accept);
}
void BrowserShare::answerFile(int number,bool accept) {
    if (accept) {
        const auto error=upload.begin(folder,proposal.name,proposal.size,proposal.sha256);
        if (!error.isEmpty()) {note(error);accept=false;}
    }
    if (accept) {uploadNumber=number;uploadNext=0;note(tr("Receiving %1…").arg(proposal.name));}
    else note(tr("Declined %1.").arg(proposal.name));
    team->call("web-accept",{{"id",id},{"file",number},{"accept",accept}},this,[this,number](QJsonObject,QString error){
        if (ended || error.isEmpty() || uploadNumber!=number) return;
        upload.cancel();uploadNumber=0;note(error);
    });
}
QByteArray BrowserShare::seal(QByteArray image,const QByteArray &key,const QString &id,int sequence) {
    if (key.size()!=32 || image.isEmpty() || image.size()>294884 || sequence<=0) return {};
    // Frames keep their original associated data, the session and the number.
    return web::seal(image,key,id.toLatin1()+"."+QByteArray::number(sequence));
}
BrowserShare::Frame BrowserShare::prepare(QImage image,const QImage &previous,const QString &watermark,
                                         const QByteArray &key,const QString &id,int sequence) {
    image.setDevicePixelRatio(1.);
    if (image.width()>1600 || image.height()>900)
        image=image.scaled(1600,900,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    QPainter paint(&image);
    if (!paint.isActive()) return {{},{},tr("Cannot watermark this display.")};
    auto area=image.rect().adjusted(0,image.height()-32,0,0);
    paint.fillRect(area,QColor(0,0,0,170));paint.setPen(Qt::white);
    paint.drawText(area,Qt::AlignCenter,watermark);
    paint.end();
    if (image==previous) return {previous,{},{}};
    QByteArray bytes;
    for (int quality:{72,48,25}) {
        bytes.clear();QBuffer out(&bytes);
        if (!out.open(QIODevice::WriteOnly) || !image.save(&out,"JPEG",quality))
            return {{},{},tr("Cannot encode this display.")};
        if (bytes.size()<=294884) break;
    }
    auto frame=seal(bytes,key,id,sequence);
    if (frame.isEmpty()) return {{},{},tr("Cannot prepare the browser frame.")};
    return {std::move(image),std::move(frame),{}};
}
}
