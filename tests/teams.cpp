// Exercise the desktop and a private, loopback-only workspace with generated
// frames, temporary settings and no access to real clipboard, screen or input.
#include "workspace.h"
#include "language.h"
#include "managed.h"
#include "secretstore.h"
#include "archivequeue.h"
#include "helpassistant.h"
#include "helpindex.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include "collaboration.h"
#include "recording.h"
#include "home.h"
#include "participants.h"
#include "printing.h"
#include "camera.h"
#include "browser.h"
#include "folder.h"
#include "filelist.h"
#include <QListWidget>
#include <QPrinter>
#include <QtConcurrentRun>
#include "viewingsession.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDebug>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGlyphRun>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QKeyEvent>
#include <QProcess>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QTextStream>
#include <QTimer>
#include <QtEndian>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class Pred> bool until(Pred pred,int timeout=4000) {
    if (timeout==4000 && qApp->arguments().contains("--network")) timeout=43000;
    QElapsedTimer timer;timer.start();
    while (!pred() && timer.elapsed()<timeout) {
        QApplication::processEvents(QEventLoop::AllEvents,10);
        QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return pred();
}
struct Pattern final : Capture {
    QImage img{320,180,QImage::Format_RGB32};
    Pattern(){img.fill(Qt::white);}
    bool acquire(int) override {return true;}
    void release() override {}
    QImage pixels() override {return img;}
};
std::unique_ptr<Capture> source(const flux::Display &,int,Sound) {return std::make_unique<Pattern>();}
Config settings() {
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;
    cfg.screens.append({"synthetic","Display",{},{320,180}});return cfg;
}
QByteArray read(const QString &path) {
    QFile input(path);if (!input.open(QIODevice::ReadOnly)) return {};
    return input.readAll();
}
void resumeFiles(const QString &root) {
    const QString target=root+"/resumed.bin";
    QByteArray content(2*1024*1024+31,'A');
    content.replace(0,4,"test");
    auto partials=[&]{return QDir(root).entryList({"*.fluxpart"},QDir::Files);};
    {
        Transfer sender,receiver;
        sender.enableWindow();receiver.enableWindow();
        int received=0;
        QObject::connect(&sender,&Transfer::send,&receiver,[&](QByteArray msg){
            receiver.receive(msg);
            if (msg[0]=='D' && ++received==19) receiver.interrupt();
        },Qt::QueuedConnection);
        QObject::connect(&receiver,&Transfer::send,&sender,&Transfer::receive,Qt::QueuedConnection);
        check(sender.offerBytes("source.bin",content) && until([&]{return receiver.pending();}),"resumable offer");
        receiver.acceptResumable(target);
        check(until([&]{return !receiver.busy();}) && !QFile::exists(target),"premature commit");
    }
    check(partials().size()==1,"partial not retained");
    const auto partial=root+"/"+partials().first();
    const auto prefix=read(partial);
    check(prefix==content.left(19*32768),"wrong partial data");
    for (bool changed:{true,false}) {
        Transfer sender,receiver;
        sender.enableWindow();receiver.enableWindow();
        qint64 transmitted=0;
        QObject::connect(&sender,&Transfer::send,&receiver,[&](QByteArray msg){
            if (msg[0]=='D') transmitted+=msg.size()-9;
            receiver.receive(msg);
        },Qt::QueuedConnection);
        QObject::connect(&receiver,&Transfer::send,&sender,&Transfer::receive,Qt::QueuedConnection);
        auto offered=content;
        if (changed) offered[0]^=1;
        check(sender.offerBytes("source.bin",offered) && until([&]{return receiver.pending();}),"new resume offer");
        check(!QFile::exists(target) && transmitted==0,"auto-accepted partial");
        receiver.acceptResumable(target,partial);
        check(until([&]{return !receiver.busy() && !sender.busy();}),"resume timeout");
        if (changed) check(transmitted==0 && !QFile::exists(target),"mismatched prefix accepted");
        else check(transmitted==content.size()-prefix.size() && read(target)==content,"wrong resumed file");
        check(read(partial)==prefix && partials().size()==1,"original partial changed or staging leaked");
    }
}
void files(QString root) {
    resumeFiles(root);
    QString input=root+"/data.bin",output=root+"/saved.bin";
    QByteArray data(160000,0);
    for (int i=0;i<data.size();++i) data[i]=char(i);
    QFile file(input);check(file.open(QIODevice::WriteOnly) && file.write(data)==data.size(),"create file");file.close();
    Transfer a,b;
    bool corrupt=true,confirmed=false;
    QObject::connect(&a,&Transfer::send,&b,[&](QByteArray msg){
        if (corrupt && msg[0]=='D') msg[9]^=1;
        b.receive(msg);
    },Qt::QueuedConnection);
    QObject::connect(&b,&Transfer::send,&a,&Transfer::receive,Qt::QueuedConnection);
    QObject::connect(&a,&Transfer::complete,&a,[&](bool received){confirmed=!received;});
    check(a.offer(input) && until([&]{return b.pending();}) && !QFile::exists(output),"file consent");
    b.accept(output);
    check(until([&]{return !a.busy() && !b.busy();}) && !QFile::exists(output) && !confirmed,"corruption was committed");
    corrupt=false;
    check(a.offer(input) && until([&]{return b.pending();}),"offer retry");
    b.accept(output);
    check(until([&]{return confirmed;}) && read(output)==data,"verified transfer");
    check(a.offer(input) && until([&]{return b.pending();}),"offer for decline");
    b.cancel();check(until([&]{return !a.busy();}),"declined");
    QByteArray memory;
    QObject::connect(&b,&Transfer::receivedBytes,&b,[&](QByteArray bytes){memory=bytes;});
    check(a.offerBytes("pixels",data) && until([&]{return b.pending();}),"memory offer");
    b.acceptBytes(10);
    check(until([&]{return !a.busy();}) && memory.isEmpty(),"memory cap");
    check(a.offerBytes("pixels",data) && until([&]{return b.pending();}),"memory retry");
    b.acceptBytes(200000);
    b.pause(true);
    check(until([&]{return b.paused() && b.busy() && a.busy();}),"pause");
    QElapsedTimer pause;pause.start();
    until([&]{return pause.elapsed()>80;});
    check(memory.isEmpty() && b.paused(),"pause had no effect");b.pause(false);
    check(until([&]{return !a.busy();}) && memory==data,"memory transfer");
    check(QDir(root).mkpath("Project/sub"),"subfolder");
    check(QFile::copy(input,root+"/Project/sub/α.txt"),"source copy");
    check(QFile::copy(input,root+"/Project/.hidden"),"hidden copy");
    auto zip=packFolder(root+"/Project");
    check(zip.count==2 && zip.zip.contains("sub/α.txt") && zip.zip.startsWith("PK") && !zip.zip.contains(".hidden"),"folder ZIP");
    if (qApp->arguments().contains("--preview")) {
        QFile z("folder.zip");check(z.open(QIODevice::WriteOnly) && z.write(zip.zip)==zip.zip.size(),"ZIP output");
    }
    QImage sample(1280,720,QImage::Format_RGB32);sample.fill(Qt::green);
    auto wire=CameraPane::encode(sample);
    check(!wire.isEmpty() && wire.size()<=32768 && CameraPane::decode(wire).size()==QSize(480,270) &&
          CameraPane::decode("bad").isNull() && CameraPane::decode(QByteArray(33000,0)).isNull(),"bounded camera frame");
    QPrinter printer;printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(root+"/proof.pdf");
    QImage red(128,170,QImage::Format_RGB32);red.fill(Qt::red);
    QImage blue(200,130,QImage::Format_RGB32);blue.fill(Qt::blue);
    check(paintPages(printer,{red,blue}),"print to PDF");
    // Calling result() immediately can run a queued job on the waiting GUI
    // thread. WinRT needs a separate MTA thread, just like the real preview.
    auto rendering=QtConcurrent::run(&renderPdf,read(root+"/proof.pdf"));
    check(until([&]{return rendering.isFinished();}),"PDF preview timed out");
    const auto printed=rendering.result();
    check(printed.size()==2,"PDF page count");
    const auto first=printed[0].pixelColor(printed[0].rect().center());
    const auto second=printed[1].pixelColor(printed[1].rect().center());
    check(first.red()>180 && first.blue()<80 && second.blue()>180 && second.red()<80,"PDF colors or page order");
    check(renderPdf("wrong").isEmpty(),"invalid preview");
    b.receive("O12345678"+QByteArray(8,0)+"../danger");
    check(!b.busy(),"traversal name");
    // Three tenths of a second: a picture, the same one, and silence before sound.
    auto movie=MovieFile::make(MovieFile::Kind::AVI);
    check(movie->start({root+"/video.avi",sample.size(),true}),"AVI creation");
    check(movie->picture(sample,0) && movie->picture({},200000) && movie->sound(QByteArray(38400,0)) && movie->sound(QByteArray(19200,'x')) && movie->finish(300000),"AVI write");
    auto avi=read(root+"/video.avi");
    check(avi.startsWith("RIFF") && avi.mid(8,4)=="AVI " && avi.contains("MJPG") && avi.contains("auds")
          && qFromLittleEndian<quint32>(avi.constData()+4)==avi.size()-8 && avi.count("01wb")==3*2+2 && avi.count("00dc")==18*2+2
          && avi.contains(QByteArray(19200,'x')) && avi.contains(QByteArray(19200,0)) && avi.contains("idx1") && avi.contains("ix00"),"AVI tracks and silence");
    if (qApp->arguments().contains("--preview")) QFile::copy(root+"/video.avi","sample.avi");
    auto audio=MovieFile::make(MovieFile::Kind::WAV);
    check(audio->start({root+"/test.wav",{},true}) && !audio->sound("bad") && audio->sound(QByteArray(1920,1)) && audio->finish(10000),"audio track");
    auto wav=read(root+"/test.wav");
    check(wav.startsWith("RIFF") && wav.mid(8,4)=="WAVE" && wav.size()==1964 &&
          qFromLittleEndian<quint32>(wav.constData()+40)==1920,"WAV header");
    auto writer=MovieFile::make(MovieFile::Kind::APNG);
    QImage image(200,100,QImage::Format_RGB32);
    check(writer->start({root+"/clip.apng",image.size(),false}),"create recording");
    for (int i=0;i<3;++i) {
        image.fill(i==0?Qt::red:i==1?Qt::green:Qt::blue);
        check(writer->picture(image,i*200000),"write frame");
    }
    check(writer->finish(600000),"commit recording");auto blob=read(root+"/clip.apng");
    check(blob.mid(37,4)=="acTL" && qFromBigEndian<quint32>(blob.constData()+41)==3
          && blob.count("fcTL")==3 && blob.contains(QByteArray::fromHex("00c803e8")) && QImage::fromData(blob).pixelColor(0,0)==QColor(Qt::red),"invalid APNG");
    if (qApp->arguments().contains("--preview")) QFile::copy(root+"/clip.apng","sample.apng");
}
struct Server {
    QProcess process;
    QByteArray key;
    QUrl url;
    Server(QString root,QProcessEnvironment environment=QProcessEnvironment::systemEnvironment()) {
        process.setProcessEnvironment(environment);
        auto args=qApp->arguments();
        QStringList service{"-B",args.at(2),"--db",root+"/test.sqlite"};
        process.start(args.at(1),service+QStringList{"--init","Studio","--owner","Sam"});
        check(process.waitForFinished(60000) && !process.exitCode(),"workspace init");
        key=process.readAllStandardOutput().trimmed();
        process.start(args.at(1),service+QStringList{"--port","0"});
        check(process.waitForReadyRead(60000),"workspace startup");
        url=QUrl("http://127.0.0.1:"+QString::fromUtf8(process.readLine()).trimmed().section(':',-1));
    }
    ~Server() {process.kill();process.waitForFinished(10000);}
};
QJsonObject request(Team &team,QString action,QJsonObject body={}) {
    bool ready=false;QJsonObject result;QString failure;
    team.call(action,body,&team,[&](QJsonObject data,QString error){result=data;failure=error;ready=true;});
    check(until([&]{return ready;}),"API timed out");
    if (!failure.isEmpty()) qWarning()<<action<<failure;
    check(failure.isEmpty(),"API error");return result;
}
void login(Team &team,QUrl url,QByteArray key) {
    bool ready=false;
    team.signIn(url,key,[&](QJsonObject,QString error){if (!error.isEmpty()) qWarning()<<error;ready=true;});
    check(until([&]{return ready;}) && team.signedIn(),"login");
}
void preview(Workspace &ws,QString path) {
    ws.show();QApplication::processEvents();
    auto *tabs=ws.findChild<QTabWidget *>();
    check(until([&]{return tabs->isEnabled();}),"workspace refresh");
    for (int i=0;i<tabs->count();++i) {
        tabs->setCurrentIndex(i);
        for (int n=0;n<4;++n) QApplication::processEvents(); // Until the page has its layout.
        // Nothing lies on top of something else.
        for (auto *c:tabs->currentWidget()->findChildren<QComboBox *>()) for (auto *b:c->parentWidget()->findChildren<QPushButton *>(Qt::FindDirectChildrenOnly))
            check(!c->isVisible() || !b->isVisible() || !c->geometry().intersects(b->geometry()),"A button covers a choice");
        if (qApp->arguments().contains("--preview")) ws.grab().save(path+QString::number(i)+".png");
    }
    ws.hide();
}
QPushButton *button(QWidget &window,QString label);
// Signs with a fresh Ed25519 key and checks the pinned-key verifier both ways.
void testSignature() {
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_PKEY_Q_keygen(nullptr,nullptr,"ED25519"),EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),BIO_free);
    const QByteArray manifest=R"({"entries":[]})";
    QByteArray signature(64,0);size_t length=64;
    check(key && context && bio && EVP_DigestSignInit(context.get(),nullptr,nullptr,nullptr,key.get())==1
          && EVP_DigestSign(context.get(),reinterpret_cast<unsigned char *>(signature.data()),&length,
                            reinterpret_cast<const unsigned char *>(manifest.constData()),size_t(manifest.size()))==1
          && PEM_write_bio_PUBKEY(bio.get(),key.get())==1,"sign library fixture");
    char *data=nullptr;const auto size=BIO_get_mem_data(bio.get(),&data);
    const QByteArray pem(data,size);
    auto tampered=manifest;tampered[2]='E';
    check(Managed::verify(pem,manifest,signature) && !Managed::verify(pem,tampered,signature)
          && !Managed::verify(pem,manifest,signature.left(63)) && !Managed::verify({},manifest,signature),"library signature");
}
// Signed packages and a workflow from a library on a separate workspace, run by the desktop
// with fake package tools that only record their arguments. Nothing is installed.
void testPackages(QString root) {
#ifndef Q_OS_WIN
    // As root the device skips sudo and Homebrew refuses to run, so the expected commands differ.
    if (Packages::administrator()) {qInfo()<<"Package checks skipped as root";return;}
    const auto folder=root+"/packages",library=folder+"/library",bin=folder+"/bin",log=folder+"/tools.log";
    check(QDir().mkpath(library) && QDir().mkpath(bin),"package fixture");
    // Jobs run at the same time, so each tool writes its whole line at once.
    const QByteArray fake="#!/bin/sh\nlog='"+log.toUtf8()+"'\nline=$(basename \"$0\")\n"
        "for a in \"$@\"; do line=\"$line $a\"; done\nprintf '%s\\n' \"$line\" >> \"$log\"\n"
        "for a in \"$@\"; do [ \"$a\" = fail-tool ] && exit 3; case \"$a\" in *.pkg) cat \"$a\";; esac; done\nexit 0\n";
    for (const auto *tool:{"brew","installer","sudo","apt-get"}) {
        QFile file(bin+"/"+tool);
        check(file.open(QIODevice::WriteOnly) && file.write(fake)==fake.size(),"fake package tool");
        file.close();
        file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
    }
    Packages::setLocator([bin](const QString &tool){return bin+"/"+tool;});
    const QByteArray installer="xar! signed agent installer";
#ifdef Q_OS_MACOS
    const QString manager="brew";
#else
    const QString manager="apt";
#endif
    QJsonArray packages{QJsonObject{{"id","tool"},{"title","Tool"},{"manager",manager},{"package","example-tool"},{"timeout",60}},
                        QJsonObject{{"id","broken"},{"title","Broken"},{"manager",manager},{"package","fail-tool"},{"timeout",60}}};
#ifdef Q_OS_MACOS
    packages.append(QJsonObject{{"id","agent"},{"title","Agent"},{"manager","pkg"},{"file","agent.pkg"},{"timeout",60},
                                {"sha256",QString::fromLatin1(QCryptographicHash::hash(installer,QCryptographicHash::Sha256).toHex())}});
    QFile staged(library+"/agent.pkg");
    check(staged.open(QIODevice::WriteOnly) && staged.write(installer)==installer.size(),"package file");
    staged.close();
#endif
    const auto manifest=QJsonDocument(QJsonObject{{"packages",packages},{"workflows",QJsonArray{QJsonObject{{"id","setup"},{"title","Set up"},
        {"steps",QJsonArray{QJsonObject{{"job","builtin:system"}},QJsonObject{{"job","tool"}},QJsonObject{{"job","broken"}},
                            QJsonObject{{"job","builtin:disks"}}}}}}}}).toJson();
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_PKEY_Q_keygen(nullptr,nullptr,"ED25519"),EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),BIO_free);
    QByteArray signature(64,0);size_t length=64;
    check(key && context && bio && EVP_DigestSignInit(context.get(),nullptr,nullptr,nullptr,key.get())==1
          && EVP_DigestSign(context.get(),reinterpret_cast<unsigned char *>(signature.data()),&length,
                            reinterpret_cast<const unsigned char *>(manifest.constData()),size_t(manifest.size()))==1
          && PEM_write_bio_PUBKEY(bio.get(),key.get())==1,"sign package library");
    char *data=nullptr;const auto size=BIO_get_mem_data(bio.get(),&data);
    for (const auto &[name,content]:{std::pair<QString,QByteArray>{"/manifest.json",manifest},{"/manifest.json.sig",signature},
                                     {"/../library.pem",QByteArray(data,size)}}) {
        QFile file(library+name);
        check(file.open(QIODevice::WriteOnly) && file.write(content)==content.size(),"library file");
    }
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("FLUX_JOBS","1");
    environment.insert("FLUX_JOB_LIBRARY",library);
    environment.insert("FLUX_JOB_PUBLIC_KEY",folder+"/library.pem");
    Server server(folder,environment);
    Team owner(nullptr);
    login(owner,server.url,server.key);
    QSettings().remove("managed/jobs");
    auto *device=owner.device();
    const auto installation=Managed::installation(server.url,true);
    const int id=request(owner,"enroll",{{"installation",installation},{"name","Packaging desk"},{"platform",QSysInfo::prettyProductName().left(100)},
                                         {"arch",QSysInfo::currentCpuArchitecture()},{"version","test"},{"cores",4},{"screens",1}})["id"].toInt();
    owner.checkIn(installation,id,false);
    QString failure;bool ready=false;
    device->allowJobs(Managed::Maintenance,[&](QString error){failure=error;ready=true;});
    check(until([&]{return ready;}) && failure.isEmpty() && device->consent()==Managed::Maintenance,"maintenance enrollment");
    // The device key lives in the credential store, never in plain settings.
    for (const auto &name:QSettings().allKeys()) check(!(name.startsWith("jobs/") && name.endsWith("/key")),"device key in settings");
    QJsonArray runs{request(owner,"jobs-run",{{"devices",QJsonArray{id}},{"job","setup"}})["runs"].toArray().at(0)};
#ifdef Q_OS_MACOS
    runs.append(request(owner,"jobs-run",{{"devices",QJsonArray{id}},{"job","agent"}})["runs"].toArray().at(0));
#endif
    QList<QJsonObject> results;QElapsedTimer pace;
    check(until([&]{
        if (!pace.isValid() || pace.elapsed()>500) {device->poll();pace.restart();}
        results.clear();
        for (const auto &run:runs) results<<request(owner,"jobs-output",{{"run",run.toInt()}});
        return std::all_of(results.begin(),results.end(),[](const QJsonObject &r){
            return r["state"].toString()=="done" || r["state"].toString()=="failed";});
    },15000),"package results");
    QStringList states;
    for (const auto &step:results[0]["steps"].toArray()) states<<step.toObject()["job"].toString()+" "+step.toObject()["status"].toString();
    if (results[0]["state"].toString()!="failed" || states!=QStringList{"builtin:system done","tool done","broken failed","builtin:disks skipped"})
        qWarning()<<results[0];
    check(results[0]["state"].toString()=="failed" && states==QStringList{"builtin:system done","tool done","broken failed","builtin:disks skipped"},
          "workflow steps stop at a failure");
    QFile record(log);
    check(record.open(QIODevice::ReadOnly),"tool log");
    const auto calls=QString::fromUtf8(record.readAll()).split('\n',Qt::SkipEmptyParts);
#ifdef Q_OS_MACOS
    check(calls.size()==3 && calls.contains("brew install example-tool") && calls.contains("brew install fail-tool")
          && std::any_of(calls.begin(),calls.end(),[&](const QString &c){return c.startsWith("sudo -n "+bin+"/installer -pkg ") && c.endsWith("/agent.pkg -target /");})
          && results[1]["state"].toString()=="done" && results[1]["output"].toString().startsWith(QString::fromLatin1(installer)),"package commands");
#else
    check(calls.size()==4 && calls[0]=="sudo -n "+bin+"/apt-get update -q" && calls[1]=="sudo -n "+bin+"/apt-get install -y -q example-tool"
          && calls[3]=="sudo -n "+bin+"/apt-get install -y -q fail-tool","package commands");
#endif
    ready=false;
    device->stopJobs([&](QString error){failure=error;ready=true;});
    check(until([&]{return ready;}) && failure.isEmpty() && device->consent()==Managed::Off,"leave package jobs");
    Packages::setLocator({});
    owner.signOut();
#else
    Q_UNUSED(root);
#endif
}
// Fleet reports, managed settings, background jobs, the vault and archive uploads
// against a server with those modules switched on.
void testDevice(QString root) {
    const QStringList touched{"saveActivity","publicRelays","indexRecordings","archiveRecordings"};
    QSettings prefs;QVariantMap previous;
    for (const auto &key:touched) previous[key]=prefs.value(key);
    check(QDir(root).mkpath("device/archive"),"device fixture");
    auto environment=QProcessEnvironment::systemEnvironment();
    QByteArray vaultKey(32,0);
    for (auto &byte:vaultKey) byte=char(QRandomGenerator::global()->bounded(256));
    environment.insert("FLUX_JOBS","1");
    environment.insert("FLUX_ARCHIVE_DIR",QDir(root).absoluteFilePath("device/archive"));
    environment.insert("FLUX_ARCHIVE_COLLECT","1");
    environment.insert("FLUX_VAULT_KEY",QString::fromLatin1(vaultKey.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals)));
    Server server(root+"/device",environment);
    Team owner(nullptr);
    login(owner,server.url,server.key);
    const auto features=owner.directory()["features"].toObject();
    check(features["jobs"].toObject()["enabled"].toBool() && features["archive"].toObject()["enabled"].toBool()
          && features["fleet"].toObject()["reports"].toBool(),"device features");
    QString failure;bool ready=false;
    {
        Team directory(nullptr);
        directory.directorySignIn(server.url,"sam","not used",[&](QJsonObject,QString error){failure=error;ready=true;});
        check(until([&]{return ready;}) && !directory.signedIn() && failure.contains("unavailable"),"directory sign-in");
    }
    const int dana=request(owner,"issue",{{"name","Dana"},{"role","admin"},{"team","Media"},{"days",1},{"scope","Media"}})["id"].toInt();
    request(owner,"directory");
    check(owner.member(dana)["scope"].toString()=="Media","department scope");

    auto *device=owner.device();
    const auto installation=Managed::installation(server.url,true);
    check(installation.size()==32 && Managed::installation(server.url)==installation,"installation id");
    const int id=request(owner,"enroll",{{"installation",installation},{"name","Studio desk"},{"platform",QSysInfo::prettyProductName().left(100)},
                                         {"arch",QSysInfo::currentCpuArchitecture()},{"version","test"},{"cores",4},{"screens",1}})["id"].toInt();
    check(id>0,"enroll");
    prefs.setValue("saveActivity",true);prefs.setValue("publicRelays",true);prefs.setValue("indexRecordings",false);
    // All 14 profile keys. The desktop reports a clean apply only when it enforces each of them.
    request(owner,"rollout-save",{{"name","Default"},{"settings",QJsonObject{{"history",false},{"allowInternet",false},{"recordingIndex",true},
        {"watermark","Studio"},{"savedAccess",false},{"fileSharing",false},{"clipboardSync",false},{"archiveRecordings",true},
        {"personal",false},{"fleetReports",false},{"invitationMinutes",5},{"jobs","diagnostics"},{"relays",QJsonArray{"https://relay1.example.org"}},
        {"locked",QJsonArray{"allowInternet","fileSharing","savedAccess","personal","invitationMinutes"}}}}});
    bool changed=false;
    QObject::connect(device,&Managed::profileChanged,&owner,[&]{changed=true;});
    owner.checkIn(installation,id,false);
    check(until([&]{return QSettings().value("managed/reported").toString().size()==64;}),"managed settings report");
    check(!QSettings().value("saveActivity").toBool() && !QSettings().value("publicRelays").toBool() && QSettings().value("indexRecordings").toBool()
          && QSettings().value("archiveRecordings").toBool() && Managed::locked("publicRelays") && Managed::locked("allowInternet")
          && !Managed::locked("saveActivity") && changed,"managed settings");
    check(Managed::denied("fileSharing") && Managed::denied("savedAccess") && !Managed::denied("clipboardSync")
          && Managed::deniedTools()==Files && Managed::shareDefaults().invitationSeconds==300 && Managed::shareDefaults().watermark=="Studio"
          && Managed::profile()["relays"].toArray().at(0).toString()=="https://relay1.example.org","managed values");
    check(Team(nullptr).managedOrigin()==server.url.toString() && owner.permitsOrigin(server.url)
          && !Team(nullptr).permitsOrigin(QUrl("https://other.example.org")),"profile without Personal");
    check(device->settingsSummary().contains("version "+QSettings().value("managed/version").toString().left(12)),"applied version shown");
    const auto rollout=request(owner,"rollout-status")["devices"].toArray().at(0).toObject();
    if (!rollout["ok"].toBool()) qWarning()<<rollout["errors"];
    check(rollout["applied"]==rollout["expected"] && rollout["ok"].toBool() && rollout["errors"].toArray().isEmpty(),"rollout status");

    // The quick sections only use local tools; software lists and update checks are slower and may use the network.
    // Windows can spend up to two minutes waiting for native inventory.
    // Allow the worker to finish its own timeout and clean up the process.
#ifdef Q_OS_WIN
    constexpr int inventoryTimeout=130000;
#else
    constexpr int inventoryTimeout=30000;
#endif
    QElapsedTimer inventoryTimer;inventoryTimer.start();
    auto collection=QtConcurrent::run(&Managed::inventory,int(Managed::Hardware|Managed::Updates|Managed::Posture),Managed::displays());
    const bool collected=until([&]{return collection.isFinished();},inventoryTimeout);
    qInfo()<<"Inventory elapsed (ms)"<<inventoryTimer.elapsed()<<"limit"<<inventoryTimeout;
    check(collected,"Timed out collecting hardware, updates and posture");
    ready=false;
    device->report(collection.result(),[&](QString error){failure=error;ready=true;});
    check(until([&]{return ready;},8000),"fleet report");
    if (!failure.isEmpty()) qWarning()<<failure;
    check(failure.isEmpty(),"fleet report accepted");
    const auto fleet=request(owner,"fleet-device",{{"id",id}});
    check(fleet["hardware"].toObject()["cores"].toInt()==QThread::idealThreadCount() && fleet["posture"].isObject()
          && !fleet["updates"].toObject()["os"].toString().isEmpty(),"fleet round trip");

    ready=false;
    device->allowJobs(Managed::Diagnostics,[&](QString error){failure=error;ready=true;});
    check(until([&]{return ready;}) && failure.isEmpty() && device->consent()==Managed::Diagnostics,"jobs enrollment");
    {
        // What a hostile workspace's poll reply and profile would leave behind never raises the person's choice.
        QSettings prefs;QString held;
        for (const auto &name:prefs.allKeys()) if (name.startsWith("jobs/") && name.endsWith("/consent")) held=name;
        check(prefs.value(held).toString()=="diagnostics","workspace level kept");
        prefs.setValue(held,"maintenance");prefs.setValue("managed/jobs","maintenance");
        check(device->consent()==Managed::Diagnostics,"workspace cannot raise consent");
        prefs.setValue(held,"diagnostics");prefs.remove("managed/jobs");
    }
    const auto runs=request(owner,"jobs-run",{{"devices",QJsonArray{id}},{"job","builtin:system"}})["runs"].toArray();
    check(runs.size()==1,"queue diagnostic");
    QJsonObject output;QElapsedTimer pace;
    check(until([&]{
        if (!pace.isValid() || pace.elapsed()>500) {device->poll();pace.restart();}
        output=request(owner,"jobs-output",{{"run",runs.at(0).toInt()}});
        return output["state"].toString()=="done";
    },10000),"diagnostic result");
    check(QJsonDocument::fromJson(output["output"].toString().toUtf8()).object()["cores"].toInt()==QThread::idealThreadCount()
          && device->history().value(0).contains("builtin:system · done"),"diagnostic output");
    ready=false;
    device->stopJobs([&](QString error){failure=error;ready=true;});
    check(until([&]{return ready;}) && failure.isEmpty() && device->consent()==Managed::Off,"stop jobs");

    QJsonObject saved;ready=false;
    owner.call("vault-save",{{"name","Router"},{"kind","password"},{"secret","correct horse"},{"target","10.0.0.1"}},&owner,
               [&](QJsonObject reply,QString error){saved=reply;failure=error;ready=true;});
    check(until([&]{return ready;}),"vault save");
    if (failure.contains("dependencies")) qInfo()<<"Vault checks skipped:"<<failure;
    else {
        check(failure.isEmpty() && saved["id"].toInt()>0,"vault entry");
        const auto entry=request(owner,"vault-list")["entries"].toArray().at(0).toObject();
        check(entry["target"].toString()=="10.0.0.1" && entry["mine"].isNull(),"vault list");
        const auto lease=request(owner,"vault-checkout",{{"id",saved["id"]},{"reason","Router maintenance"}});
        check(lease["state"].toString()=="released" && lease["secret"].toString()=="correct horse","vault checkout");
        request(owner,"vault-checkin",{{"id",saved["id"]}});
        check(request(owner,"vault-list")["entries"].toArray().at(0).toObject()["mine"].isNull(),"vault check-in");
    }
    {
        Workspace ws(&owner,true,nullptr);
        auto *tabs=ws.findChild<QTabWidget *>();
        bool vault=false;
        for (int i=0;i<tabs->count();++i) vault|=tabs->tabText(i)=="Vault";
        bool inventory=false;
        for (auto *box:ws.findChildren<QCheckBox *>()) inventory|=box->text().startsWith("Also report hardware");
        check(vault && inventory,"workspace device controls");
    }

    QFile clip(root+"/device/take.wav");
    const auto audio=QByteArray(1536*1024,'a')+"end";
    check(clip.open(QIODevice::WriteOnly) && clip.write(audio)==audio.size(),"archive fixture");
    clip.close();
    auto *upload=device->archive(clip.fileName(),"wav",QDateTime::currentSecsSinceEpoch()-60);
    QString uploaded="pending";QJsonObject item;qint64 progressed=0;
    QObject::connect(upload,&ArchiveUpload::progress,&owner,[&](qint64 sent,qint64){progressed=sent;});
    QObject::connect(upload,&ArchiveUpload::finished,&owner,[&](QString error,QJsonObject result){uploaded=error;item=result;});
    check(until([&]{return uploaded!="pending";},15000),"archive upload");
    if (!uploaded.isEmpty()) qWarning()<<uploaded;
    check(uploaded.isEmpty() && progressed==audio.size() && item["size"].toInteger()==audio.size()
          && item["sha256"].toString()==QCryptographicHash::hash(audio,QCryptographicHash::Sha256).toHex(),"archive item");

    // Automatic collection: the workspace's group policy, the person's choice, retry and resume.
    auto *queue=ArchiveQueue::of(&owner);
    QStringList notes;
    QObject::connect(queue,&ArchiveQueue::message,&owner,[&](QString text){notes<<text;});
    const auto group=owner.member(owner.directory()["me"].toInt())["team"].toString();
    const auto now=QDateTime::currentSecsSinceEpoch();
    prefs.setValue("archiveRecordings",false);
    check(!ArchiveQueue::offered(&owner) && !ArchiveQueue::controls(&owner),"collection off by default");
    request(owner,"archive-collect",{{"group",group},{"collect",true}});
    request(owner,"directory");
    std::unique_ptr<QWidget> choice(ArchiveQueue::controls(&owner));
    auto *agree=choice?choice->findChild<QCheckBox *>("archiveRecordings"):nullptr;
    check(ArchiveQueue::offered(&owner) && !ArchiveQueue::collecting(&owner) && agree && !agree->isChecked()
          && ArchiveQueue::notice().isEmpty(),"collection needs consent");
    auto write=[&](QString name,int size){
        QFile file(root+"/device/"+name);QByteArray data(size,0);
        for (int i=0;i<size;++i) data[i]=char(i*7+size);
        check(file.open(QIODevice::WriteOnly) && file.write(data)==size,"recording fixture");
        return std::pair{QFileInfo(file).absoluteFilePath(),data};
    };
    auto archived=[&](QString name){return request(owner,"archive-search",{{"query",name}})["items"].toArray();};
    auto sum=[](const QByteArray &data){return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());};
    auto stage=[&](QJsonObject entry){prefs.setValue("archive/queue",QJsonDocument(QJsonArray{entry}).toJson(QJsonDocument::Compact));};
    const auto [first,firstData]=write("auto.wav",2*1024*1024+333);
    ArchiveQueue::recorded(first);
    check(!queue->pending() && archived("auto.wav").isEmpty(),"uploaded without consent");
    agree->setChecked(true);
    check(ArchiveQueue::collecting(&owner) && ArchiveQueue::notice().contains(owner.title()),"collection notice");
    ArchiveQueue::recorded(first);
    check(queue->pending()==1 && until([&]{return !queue->pending();},20000),"automatic upload");
    auto found=archived("auto.wav");
    check(found.size()==1 && found[0].toObject()["automatic"].toBool() && found[0].toObject()["sha256"].toString()==sum(firstData)
          && notes.last().startsWith("Archived auto.wav"),"automatic item");
    // Four unfinished uploads make the workspace refuse another for now. The queue waits and tries again.
    QStringList held;
    for (int i=0;i<4;++i) held<<request(owner,"archive-begin",{{"name","held"},{"size",10},{"sha256",QString(64,'0')},{"kind","wav"},{"recorded",now}})["id"].toString();
    const auto [second,secondData]=write("retry.wav",300000);
    ArchiveQueue::recorded(second);
    check(until([&]{return queue->status().contains("next attempt");},10000),"retry scheduled");
    auto waiting=QJsonDocument::fromJson(prefs.value("archive/queue").toByteArray()).array().at(0).toObject();
    check(waiting["failures"].toInt()==1 && waiting["next"].toInteger()>now && !waiting.contains("id"),"retry state");
    for (const auto &id:std::as_const(held)) request(owner,"archive-abort",{{"id",id}});
    waiting["next"]=0;stage(waiting);
    queue->kick();
    check(until([&]{return !queue->pending();},20000) && archived("retry.wav").size()==1,"retried upload");
    // A run that ended after the first chunk continues where the workspace stopped receiving.
    const auto [third,thirdData]=write("resume.wav",2*1024*1024+5);
    const auto begun=request(owner,"archive-begin",{{"name","resume.wav"},{"size",thirdData.size()},{"sha256",sum(thirdData)},
        {"kind","wav"},{"recorded",now},{"automatic",true}})["id"].toString();
    request(owner,"archive-chunk",{{"id",begun},{"offset",0},{"data",QString::fromLatin1(thirdData.left(1024*1024).toBase64())}});
    const QJsonObject resumed{{"key","resume"},{"origin",owner.origin().adjusted(QUrl::StripTrailingSlash).toString()},
        {"member",owner.directory()["me"].toInt()},{"path",third},{"kind","wav"},{"recorded",now},{"size",thirdData.size()},
        {"modified",QFileInfo(third).lastModified().toMSecsSinceEpoch()},{"added",now},{"next",0},{"failures",0},
        {"sha256",sum(thirdData)},{"id",begun}};
    stage(resumed);
    QStringList steps;
    auto watch=QObject::connect(queue,&ArchiveQueue::changed,&owner,[&]{steps<<queue->status();});
    queue->kick();
    check(until([&]{return !queue->pending();},20000),"resumed upload");
    QObject::disconnect(watch);
    found=archived("resume.wav");
    check(found.size()==1 && found[0].toObject()["id"].toString()==begun && found[0].toObject()["sha256"].toString()==sum(thirdData)
          && steps.contains("Uploading resume.wav to the workspace archive · 49%")
          && !steps.contains("Uploading resume.wav to the workspace archive · 0%"),"resume offset");
    // Turning uploads off here, or collection off in the workspace, ends the queue. Nothing is sent later.
    const auto [late,lateData]=write("late.wav",4096);
    auto later=resumed;later["path"]=late;later["size"]=lateData.size();later["next"]=now+600;later.remove("id");later.remove("sha256");
    later["modified"]=QFileInfo(late).lastModified().toMSecsSinceEpoch();
    stage(later);
    check(queue->pending()==1,"waiting item");
    agree->setChecked(false);
    check(!queue->pending() && notes.last().startsWith("Automatic archive uploads stopped"),"person turned uploads off");
    agree->setChecked(true);stage(later);
    request(owner,"archive-collect",{{"group",group},{"collect",false}});
    request(owner,"directory");
    check(until([&]{return !queue->pending();},5000) && archived("late.wav").isEmpty() && !ArchiveQueue::offered(&owner)
          && ArchiveQueue::notice().isEmpty(),"collection turned off");
    check(ArchiveQueue::backoff(1)==60 && ArchiveQueue::backoff(2)==120 && ArchiveQueue::backoff(30)==3600,"backoff");
    prefs.remove("archive/queue");

    owner.signOut();
    for (const auto &key:touched) previous[key].isNull()?prefs.remove(key):prefs.setValue(key,previous[key]);
    for (auto key:{"managed/locked","managed/version","managed/reported","managed/profile","managed/jobs","managed/settings","managed/origin"})
        prefs.remove(key);
}
// The Help window's assistant against a workspace whose model is a fake on this computer.
// The question goes out only on the click, and the answer stays text with links to guide sections.
void testAssistant(QString root) {
    QTcpServer model;
    check(model.listen(QHostAddress::LocalHost,0),"model fixture");
    QStringList prompts;
    QObject::connect(&model,&QTcpServer::newConnection,&model,[&]{
        auto *socket=model.nextPendingConnection();
        auto received=std::make_shared<QByteArray>();
        QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
        QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket,received]{
            *received+=socket->readAll();
            const auto end=received->indexOf("\r\n\r\n");
            if (end<0) return;
            qsizetype length=0;
            for (const auto &line:received->left(end).split('\n'))
                if (line.toLower().startsWith("content-length:")) length=line.mid(15).trimmed().toLongLong();
            if (received->size()<end+4+length) return;
            const auto prompt=QJsonDocument::fromJson(received->mid(end+4,length)).object()["messages"].toArray().at(1).toObject()["content"].toString();
            prompts<<prompt;
            // Cite the first passage the workspace sent, and try markup that has to stay text.
            const auto cited=prompt.section("[1] (",1).section(")",0,0);
            const auto body=QJsonDocument(QJsonObject{{"choices",QJsonArray{QJsonObject{{"message",QJsonObject{{"role","assistant"},
                {"content","See ["+cited+"].\n<img src=\"https://example.invalid/x.png\"> <b>done</b>"}}}}}}}).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body);
            socket->disconnectFromHost();
        });
    });
    check(QDir(root).mkpath("assistant"),"assistant fixture");
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("FLUX_AI_URL",QString("http://127.0.0.1:%1/v1").arg(model.serverPort()));
    environment.insert("FLUX_AI_MODEL","local-test");
    Server server(root+"/assistant",environment);
    QWidget window;
    auto *layout=new QVBoxLayout(&window);auto *search=new QLineEdit;layout->addWidget(search);
    auto *stack=new QStackedWidget;layout->addWidget(stack);
    Team owner(nullptr);
    HelpAssistant::attach(layout,search,stack,&owner);
    check(!HelpAssistant::available(&owner) && !window.findChild<QPushButton *>("askAssistant") && !stack->count(),"assistant without a workspace");
    login(owner,server.url,server.key);
    check(HelpAssistant::available(&owner),"assistant available");
    HelpAssistant::attach(layout,search,stack,&owner);
    auto *ask=window.findChild<QPushButton *>("askAssistant");
    auto *view=window.findChild<QTextBrowser *>("assistantAnswer");
    check(ask && view && !ask->isEnabled(),"assistant controls");
    search->setText("How do I rotate a member key?");
    QApplication::processEvents();
    check(ask->isEnabled() && prompts.isEmpty(),"question sent before the click");
    ask->click();
    check(until([&]{return view->toPlainText().contains("Sources");},20000),"assistant answer");
    const auto html=view->toHtml(),text=view->toPlainText();
    check(prompts.size()==1 && prompts[0].startsWith("Question: How do I rotate a member key?"),"question");
    check(html.contains("href=\"guide:0\"") && text.contains("<img src=") && !html.contains("<img") && !html.contains("<b>done"),"answer stays text");
    const auto section=prompts[0].section("[1] (",1).section(")",0,0);
    emit view->anchorClicked(QUrl("guide:0"));
    check(view->toPlainText().contains("Back to the answer") && view->toPlainText().contains(section)
          && (guideSection(section).isEmpty() || view->toPlainText().contains(guideSection(section).left(40))),"cited section");
    emit view->anchorClicked(QUrl("back:"));
    emit view->anchorClicked(QUrl("guide:99"));
    emit view->anchorClicked(QUrl("https://example.invalid/"));
    check(view->toPlainText().contains("Sources"),"unexpected link handled");
    const auto junk=HelpAssistant::render(QJsonObject{{"answer",QString(5000,'x')},{"generated",true},{"model",QJsonArray{}},
        {"sources",QJsonArray{QJsonObject{{"section",QString(300,'s')}},QJsonObject{{"section","Teams · A"},{"text","t"}},
                              QJsonObject{{"section","Teams · A"},{"text","again"}},5,"x"}}});
    check(junk.sections==QStringList{"Teams · A"} && junk.html.contains("gave no answer") && !junk.html.contains("xxxx")
          && HelpAssistant::render({}).html.contains("Try the offline search"),"malformed reply");
    owner.signOut();
    check(ask->isHidden(),"assistant shown after sign-out");
}
void testManaged(Server &server) {
    Team hostTeam(nullptr),guest(nullptr);
    check(!Team::trustedOrigin(QUrl("http://example.org")) && !Team::trustedOrigin(QUrl("https://abc:xyz@host/")) &&
          !Team::trustedOrigin(QUrl("https://host/?secret")) && Team::trustedOrigin(QUrl("https://studio.example.org")),"origin policy");
    {Workspace ws(&hostTeam,true,nullptr);preview(ws,"personal");}
    Team locked(nullptr,"https://studio.test");
    check(locked.managed() && locked.permitsOrigin(QUrl("https://studio.test")) &&
          !locked.permitsOrigin(server.url) && !locked.permitsOrigin(QUrl("https://studio.test.evil.test")),"managed origin");
    {
        Workspace ws(&locked,true,nullptr);
        check(ws.findChild<QLineEdit *>("teamOrigin")->isReadOnly(),"managed login editable");
    }
    login(hostTeam,server.url,server.key);
    auto who=request(hostTeam,"issue",{{"name","Alex"},{"role","member"},{"team","Media"},{"days",1}});
    login(guest,server.url,who["key"].toString().toLatin1());
    Team second(nullptr),third(nullptr);
    for (auto *person:{&second,&third}) {
        auto item=request(hostTeam,"issue",{{"name",person==&second?"Blair":"Casey"},{"role",person==&second?"member":"viewer"},{"team","Media"},{"days",1}});
        login(*person,server.url,item["key"].toString().toLatin1());
    }
    auto rules=hostTeam.rules();rules["allow"]=Team::toolFlags(allTools);
    request(hostTeam,"policy",rules);request(hostTeam,"directory");
    const bool online=qApp->arguments().contains("--network");
    auto cfg=settings();cfg.options.tools=allTools;cfg.automaticNetwork=online;
    cfg.control=true;
    check(!hostTeam.apply(cfg,who["id"].toInt(),false).isEmpty(),"team bypass");
    rules["allow"]=Team::toolFlags(allTools)|32;
    request(hostTeam,"policy",rules);request(hostTeam,"directory");
    check(hostTeam.apply(cfg,who["id"].toInt(),false).isEmpty() && cfg.options.managed &&
          cfg.options.watermark.contains("Alex") && cfg.options.durationSeconds==3600,"team policy");
    std::atomic<int> moves=0;
    auto controls=std::make_shared<SharedInput>([&](const flux::Display &,Input event){
        if (event.action==Action::Move) ++moves;
    });
    Link host(source,{},controls->participant()),viewer;
    Collaboration local(&host,true),remote(&viewer,false);
    auto *share=new TeamShare(&hostTeam,&host,who["id"].toInt(),cfg,&hostTeam);
    bool sent=false,ended=false,frame=false;
    QObject::connect(&host,&Link::invitation,share,&TeamShare::publish);
    QObject::connect(share,&TeamShare::published,share,[&]{sent=true;});
    QObject::connect(&host,&Link::pending,share,&TeamShare::approve);
    QObject::connect(&host,&Link::finished,&host,[&](QString reason){ended=true;qInfo()<<"Host stopped"<<reason;});
    QObject::connect(&viewer,&Link::frame,&viewer,[&](int i,Picture p){
        auto img=p.image();frame=img.pixelColor(306,166)!=QColor(Qt::white);viewer.presented(i,p.sequence);
    });
    if (online) host.hostInternet(cfg);else host.host(cfg,QHostAddress::LocalHost,0);
    check(until([&]{return sent;}),"team invitation");
    auto inbox=request(guest,"directory")["inbox"].toArray();
    check(inbox.size()==1,"team inbox");
    QString id=inbox.first().toObject()["id"].toString();
    auto link=request(guest,"claim",{{"id",id}})["link"].toString();
    viewer.join(link);
    check(until([&]{return local.enabled() && remote.enabled() && frame;}),"team media, watermark or negotiation");
    auto *entry=remote.findChild<QLineEdit *>("message");
    check(entry,"chat missing");entry->setText("Can you see this?");entry->returnPressed();
    check(until([&]{return local.findChild<QPlainTextEdit *>()->toPlainText().contains("Can you see this?");}),"chat delivery");
    // Sync starts on its own. Both ends live in this process, which syncs
    // one session at a time, so the later one takes it over.
    QList<QCheckBox *> syncs;
    for (auto *tools:{&local,&remote}) {
        auto *sync=tools->findChild<QCheckBox *>("syncClipboard");
        check(sync && until([&]{return sync->isEnabled();}),"clipboard negotiation");
        syncs.append(sync);
    }
    check(until([&]{return syncs[0]->isChecked() || syncs[1]->isChecked();}),"clipboard sync did not start");
    host.sendTool(char(Clipboard)+QByteArray(16384,'a'));
    check(until([&]{return remote.findChild<QPlainTextEdit *>()->toPlainText().contains("Clipboard");}),"text delivery");
    auto *upload=remote.findChild<FileTransfer *>("files"),*download=local.findChild<FileTransfer *>("files");
    auto *pixels=local.findChild<Transfer *>("images"),*previewImage=remote.findChild<Transfer *>("images");
    check(upload && download && pixels && previewImage,"missing transfer handlers");
    QByteArray bytes(1024*1024+9,42),image=QByteArray::fromHex("014000b4")+QByteArray(320*180*3,9);
    QByteArray result;
    QObject::connect(previewImage,&Transfer::receivedBytes,previewImage,[&](QByteArray data){result=data;});
    QTemporaryDir receivedFiles;
    check(receivedFiles.isValid(),"temporary files");
    check(upload->offerBytes("test.bin",bytes) && pixels->offerBytes("Clipboard.rgb",image),"concurrent offers");
    check(until([&]{return download->pending() && previewImage->pending();}),"bidirectional transfer offer");
    auto output=receivedFiles.filePath("test.bin");
    download->accept(output);download->pause(true);previewImage->acceptBytes(int(image.size()));
    check(until([&]{return result==image;}) && download->paused() && !QFile::exists(output),"image and paused file");
    download->pause(false);
    check(until([&]{return !upload->busy() && !pixels->busy();}) && read(output)==bytes,"resumed file content");
    qInfo()<<"Bidirectional image and file delivery, pause and verification passed";
    auto *mine=local.findChild<FileList *>(),*peer=remote.findChild<FileList *>();
    check(mine && peer,"file list negotiation");
    mine->show();peer->show();QApplication::processEvents();
    auto *ask=button(*peer,"Request selected file"),*approve=button(*mine,"Offer requested file");
    QByteArray metadata;
    QObject::connect(mine,&FileList::send,mine,[&](QByteArray data){metadata=data;});
    mine->publish({output});
    check(until([&]{return ask->isEnabled();}) && metadata.contains("test.bin") &&
          !metadata.contains(receivedFiles.path().toUtf8()),"shared filenames");
    auto stale='Q'+metadata.mid(1,8)+char(0);
    mine->receive(stale.left(9)+char(1));
    check(!approve->isEnabled() && !download->busy(),"invalid file selection");
    ask->click();check(until([&]{return approve->isEnabled();}) && !upload->busy() && !download->busy(),"file consent");
    approve->click();check(until([&]{return upload->pending();}),"offer from list");
    auto secondFile=receivedFiles.filePath("copy.bin");upload->accept(secondFile);
    check(until([&]{return !upload->busy() && !download->busy();}) && read(secondFile)==bytes,"requested file content");
    mine->show();QApplication::processEvents();button(*mine,"Withdraw list")->click();
    check(until([&]{return !ask->isEnabled();}),"list withdrawal");
    mine->receive(stale);
    check(!approve->isEnabled(),"stale file request accepted");
    mine->hide();peer->hide();
    qInfo()<<"Shared file selection, manual approval, delivery and withdrawal passed";
    QImage video(160,90,QImage::Format_RGB32);video.fill(Qt::blue);
    auto jpg=char(Camera)+QByteArray("J")+CameraPane::encode(video);
    bool cameraReceived=false;
    auto cameraCheck=QObject::connect(&viewer,&Link::toolReceived,&viewer,[&](QByteArray data){cameraReceived|=data==jpg;});
    host.sendTool(jpg);
    check(remote.findChild<CameraPane *>() && until([&]{return cameraReceived;}),"camera negotiation or delivery");
    QObject::disconnect(cameraCheck);
    int received=0;
    QObject::connect(&host,&Link::toolReceived,&host,[&](QByteArray){++received;});
    viewer.sendTool(char(Board)+QByteArray(8,0));
    check(until([&]{return received==1;}),"board delivery");
    remote.mark(1,2,100,220);remote.mark(0,1,100,220);
    check(until([&]{return received==2;}),"laser delivery or display bounds");
    {
        Link v2,v3;
        Participants room(&hostTeam,cfg,online?QHostAddress():QHostAddress(QHostAddress::LocalHost),who["id"].toInt(),nullptr,source,controls);
        room.show();QApplication::processEvents();
        for (auto *peer:{&v2,&v3}) {
            Team &person=peer==&v2?second:third;
            auto *control=room.findChild<QCheckBox *>("additionalControl");
            check(control && !control->isChecked() && control->isEnabled()==(peer==&v2),"observer control policy");
            auto *files=room.findChild<QCheckBox *>("additionalFiles");
            check(files && !files->isChecked() && files->isEnabled()==(peer==&v2),"viewer file policy");
            if (peer==&v2) {control->click();files->click();}
            button(room,"Invite viewer")->click();
            QJsonArray entries;
            check(until([&]{entries=request(person,"directory")["inbox"].toArray();return !entries.isEmpty();}),"observer delivery");
            auto entry=entries.first().toObject();
            check(entry["flags"].toInt()==(Chat|Board|(peer==&v2?(32|Files):0)),"observer permissions");
            auto ticket=request(person,"claim",{{"id",entry["id"]}})["link"].toString();
            peer->join(ticket);
            QString approveText=peer==&v2?"Allow control":"Allow viewer";
            check(until([&]{for (auto *b:room.findChildren<QPushButton *>())
                if (b->isVisible() && b->text()==approveText && b->isEnabled()) return true;
                return false;}),"observer pending");
            int pictures=0;
            auto c=QObject::connect(peer,&Link::frame,peer,[&](int i,Picture p){peer->presented(i,p.sequence);++pictures;});
            check(!pictures,"frame before approval");
            button(room,approveText)->click();
            check(until([&]{return pictures>0;}),"missing observer frame");
            QObject::disconnect(c);
        }
        check(!button(room,"Invite viewer")->isEnabled() && room.count()==2,"viewer cap");
        viewer.input(0,{Action::Move,11,22});v2.input(0,{Action::Move,33,44});
        until([]{return false;},120);
        check(moves==0,"remote input during approval");
        room.hide();viewer.input(0,{Action::Move,11,22});v2.input(0,{Action::Move,33,44});
        check(until([&]{return moves==2;}),"simultaneous input");
        bool revoked=false;
        QObject::connect(&v2,&Link::controlRevoked,&v2,[&]{revoked=true;});
        room.show();QApplication::processEvents();button(room,"Revoke control")->click();
        check(until([&]{return revoked;}),"individual revocation");
        room.hide();v2.input(0,{Action::Move,55,66});viewer.input(0,{Action::Move,77,88});
        check(until([&]{return moves==3;}),"primary control affected by revocation");
        room.show();QApplication::processEvents();
        if (qApp->arguments().contains("--preview")) room.grab().save("viewers.png");
        button(room,"Remove")->click();
        check(until([&]{return room.count()==1;}) && !ended,"removal stopped primary");
        bool handed=false,leadEnded=false;
        QObject::connect(&room,&Participants::handoff,&room,[&](QString who){handed=who=="Casey";});
        QObject::connect(&room,&Participants::leadEnded,&room,[&]{leadEnded=true;});
        button(room,"Hand off")->click();
        check(handed && room.handedOff() && room.count()==1,"handoff to active viewer");
        v3.stop();
        check(until([&]{return leadEnded;}) && !room.handedOff(),"lead disconnect");
    }
    {Workspace ws(&hostTeam,true,nullptr);preview(ws,"teams");}
    if (qApp->arguments().contains("--preview")) {
        remote.present();QApplication::processEvents();remote.grab().save("collaboration.png");
    }
    host.revokeTools();
    check(until([&]{return !local.enabled() && !remote.enabled();}),"tools not revoked");
    viewer.sendTool(char(Chat)+QByteArray("blocked"));
    request(hostTeam,"revoke",{{"id",who["id"]}});
    check(until([&]{return ended;},8000) && received==2,"revocation did not terminate");
    share->finish();
    check(!QSettings().value("activity").toByteArray().contains(server.key),"secret in history");
}
QPushButton *button(QWidget &window,QString label) {
    for (auto *b:window.findChildren<QPushButton *>())
        if (b->isVisible() && (b->accessibleName()==label || b->text()==label)) return b;
    QStringList there;
    for (auto *b:window.findChildren<QPushButton *>()) there.append((b->isVisible()?"":"hidden ")+b->text());
    throw std::runtime_error(("Missing visible button "+label+" in a "+(window.isVisible()?"visible":"hidden")+" window with "+there.join(", ")).toStdString());
}
// Types on the keyboard, as text set by code also goes into a field that refuses it.
void type(QLineEdit *line,const QString &text) {
    line->selectAll();
    for (const auto c:text) {
        QKeyEvent press(QEvent::KeyPress,0,Qt::NoModifier,QString(c));
        QApplication::sendEvent(line,&press);
    }
}
// An owner adds and edits members in the window, and asks for help, in English and in another language.
void testMembers(Server &server,const QString &language) {
    check(Language::use(language),"language of the window");
    const auto words=[](const char *text){return tr(text);};
    Team owner(nullptr),added(nullptr);
    login(owner,server.url,server.key);request(owner,"directory");
    Workspace ws(&owner,true,nullptr);ws.show();
    auto *tabs=ws.findChild<QTabWidget *>();
    const auto idle=[&]{return tabs->isEnabled();};
    check(until(idle),"workspace before a member");
    const auto window=[&](const char *title){
        QDialog *found=nullptr;
        check(until([&]{
            for (auto *d:ws.findChildren<QDialog *>()) if (d->isVisible() && d->windowTitle()==words(title)) found=d;
            return found!=nullptr;
        }),title);
        return found;
    };
    struct Form {QDialog *window;QLineEdit *name,*group;QPushButton *save;QLabel *wrong;};
    const auto form=[&](const char *title){
        Form f{window(title),nullptr,nullptr,nullptr,nullptr};
        const auto *rows=f.window->findChild<QFormLayout *>();
        f.name=qobject_cast<QLineEdit *>(rows->itemAt(0,QFormLayout::FieldRole)->widget());
        f.group=qobject_cast<QLineEdit *>(rows->itemAt(1,QFormLayout::FieldRole)->widget());
        f.save=f.window->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        f.wrong=f.window->findChild<QLabel *>("warning");
        check(f.name && f.group && f.save && f.wrong,"fields for a member");
        return f;
    };
    const auto member=[&](const QString &name){
        for (const auto item:request(owner,"directory")["members"].toArray()) if (item.toObject()["name"].toString()==name) return item.toObject();
        return QJsonObject();
    };
    const auto choose=[&](const QString &name){
        auto *list=tabs->currentWidget()->findChild<QTableWidget *>();
        for (int row=0;list && row<list->rowCount();++row) if (list->item(row,0)->text().startsWith(name)) return list->selectRow(row);
        check(false,"member missing in the list");
    };
    const auto picture=[&](QWidget *w,const QString &file){
        if (qApp->arguments().contains("--preview")) w->grab().save("member-"+file+"-"+language+".png");
    };
    // The key is shown once, in a window that waits. Nothing may be thrown out of it.
    QString key,copied;
    QTimer shown;
    QObject::connect(&shown,&QTimer::timeout,&ws,[&]{
        auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        auto *line=dialog?dialog->findChild<QLineEdit *>("newKey"):nullptr;
        if (!line) return;
        for (auto *b:dialog->findChildren<QPushButton *>()) if (b->text()==words("Copy")) b->click();
        picture(dialog,"key");
        copied=QGuiApplication::clipboard()->text();key=line->text();dialog->accept();
    });
    shown.start(20);
    const auto add=[&](const QString &name){
        key.clear();button(ws,words("Add member"))->click();
        auto f=form("Add member");
        check(f.name->isEnabled() && !f.name->isReadOnly() && !f.save->isEnabled(),"empty form for a member");
        type(f.name,name);
        check(f.name->text()==name && f.save->isEnabled(),"the name of a new member cannot be typed");
        f.save->click();
        return f;
    };

    ws.selectPage(words("Members"));
    for (const auto *label:{"Edit","Rotate","Revoke","Share with selected"}) check(!button(ws,words(label))->isEnabled(),"button without a member");
    const auto name="Robin D'Angelo "+QString(language).remove('-');
    add(name);
    check(until([&]{return !key.isEmpty() && idle();}) && copied==key,"key of a new member");
    const auto first=member(name);
    check(first["id"].toInt()>0 && first["role"].toString()=="viewer" && first["team"].toString()=="General","member added in the window");
    login(added,server.url,key.toLatin1());added.signOut();

    // What the server refuses can be corrected in the same window.
    ws.selectPage(words("Members"));
    auto twice=add(name);
    check(until([&]{return twice.wrong->isVisible();}) && twice.window->isEnabled() && twice.name->text()==name
          && twice.wrong->text()==words("There is already a member with this name."),"name in use");
    type(twice.name,"a<b");twice.save->click();
    check(until([&]{return twice.wrong->isVisible() && twice.wrong->text().contains(". @ ( )");}),"signs in a name");
    picture(twice.window,"refused");
    twice.window->reject();
    check(until(idle),"list after a refused name");

    // The owner stays as they are, others can be edited.
    choose("Sam");
    check(!button(ws,words("Edit"))->isEnabled() && !button(ws,words("Revoke"))->isEnabled(),"buttons for the own account");
    picture(&ws,"list");
    choose(name);button(ws,words("Edit"))->click();
    auto edit=form("Edit access");
    check(edit.name->text()==name && !edit.name->isEnabled() && edit.window->findChild<QSpinBox *>()->value()==30,"fields of a member");
    picture(edit.window,"edit");
    type(edit.group,"Media");edit.save->click();
    check(until([&]{return member(name)["team"].toString()=="Media";}) && until(idle),"member edited in the window");
    check(member(name)["id"]==first["id"],"another member after an edit");

    // After the key is revoked the name can be given to someone new.
    request(owner,"revoke",{{"id",first["id"]}});
    add(name);
    check(until([&]{return !key.isEmpty() && idle();}),"name of a former member");
    check(member(name)["id"].toInt()>first["id"].toInt(),"new member in place of a former one");
    request(owner,"revoke",{{"id",member(name)["id"]}});

    ws.selectPage(words("Support"));
    auto *topic=tabs->currentWidget()->findChild<QLineEdit *>();
    auto *ask=button(ws,words("Request help"));
    check(topic && !ask->isEnabled() && !button(ws,words("Conversation"))->isEnabled(),"support without a topic");
    type(topic,"Sound");
    auto *priority=tabs->currentWidget()->findChild<QComboBox *>();
    priority->setCurrentIndex(priority->findText(words("High")));ask->click();
    check(until([&]{return !request(owner,"directory")["requests"].toArray().isEmpty();}) && until(idle),"request for help");
    const auto asked=request(owner,"directory")["requests"].toArray().at(0).toObject();
    check(asked["subject"].toString()=="Sound" && asked["priority"].toString()=="High","priority of a request");
    request(owner,"close",{{"id",asked["id"]}});
    ws.hide();Language::use("en");
}
// Without a font for its letters, a language becomes a row of wide boxes that says nothing about the real width.
bool drawable(const QString &code) {
    static const QHash<QString,QFontDatabase::WritingSystem> letters{{"ar",QFontDatabase::Arabic},{"ur",QFontDatabase::Arabic},{"bn",QFontDatabase::Bengali},
        {"hi",QFontDatabase::Devanagari},{"th",QFontDatabase::Thai},{"ja",QFontDatabase::Japanese},{"ko",QFontDatabase::Korean},
        {"zh-CN",QFontDatabase::SimplifiedChinese},{"zh-TW",QFontDatabase::TraditionalChinese}};
    if (const auto it=letters.constFind(code);it!=letters.cend() && QFontDatabase::families(*it).isEmpty()) return false;
    QTextLayout line(tr("Members")+tr("Use Personal")+tr("Close request"),QApplication::font());
    line.beginLayout();line.createLine();line.endLayout();
    const auto runs=line.glyphRuns();
    return std::none_of(runs.begin(),runs.end(),[](const QGlyphRun &run){return run.glyphIndexes().contains(0);});
}
// No page cuts off the words on its buttons, in any language and in the smallest window.
void testFit(Server &server) {
    Team owner(nullptr);
    login(owner,server.url,server.key);request(owner,"directory");
    QStringList cut,without;
    for (const auto &language:Language::all()) {
        check(Language::use(language.code),"language of the window");
        if (!drawable(language.code)) {without.append(language.code);continue;}
        Workspace ws(&owner,true,nullptr);ws.resize(ws.minimumSize());ws.show();
        auto *tabs=ws.findChild<QTabWidget *>();
        check(until([&]{return tabs->isEnabled();}),"workspace in another language");
        for (int i=0;i<tabs->count();++i) {
            tabs->setCurrentIndex(i);
            for (int n=0;n<4;++n) QApplication::processEvents();
            for (auto *b:ws.findChildren<QPushButton *>()) {
                const auto right=b->mapTo(&ws,QPoint(b->width(),0)).x();
                if (b->isVisible() && (b->width()<b->sizeHint().width() || right>ws.width()))
                    cut.append(QString("%1 %2: %3 (%4 of %5)").arg(language.code,tabs->tabText(i),b->text()).arg(b->width()).arg(b->sizeHint().width()));
            }
        }
        ws.hide();
    }
    Language::use("en");
    for (const auto &line:cut) qWarning().noquote()<<line;
    if (!without.isEmpty()) qInfo().noquote()<<"No fonts here to check the width of"<<without.join(", ");
    check(cut.isEmpty(),"buttons are cut off");
    check(Language::all().size()-without.size()>=13,"hardly any language could be checked");
}
// The address works as people type it.
void testServerAddress(Server &server) {
    QSettings().remove("teamOrigin");
    Team owner(nullptr);
    Workspace ws(&owner,true,nullptr);ws.show();
    auto *tabs=ws.findChild<QTabWidget *>();
    auto *address=ws.findChild<QLineEdit *>("teamOrigin"),*key=ws.findChild<QLineEdit *>("teamKey");
    const auto text=QString::fromLatin1(server.key);
    address->setText("team.example.com/path");key->setText(text);button(ws,"Join workspace")->click();
    check(until([&]{return tabs->isEnabled();}) && !owner.signedIn() && key->text()==text,"key kept for a wrong address");
    address->setText(" localhost:"+QString::number(server.url.port())+" ");button(ws,"Join workspace")->click();
    check(until([&]{return owner.signedIn() && tabs->isEnabled();}) && owner.origin()==server.url,"address without a scheme");
    ws.hide();owner.signOut();QSettings().remove("teamOrigin"); // Nobody stays signed in for the next test.
}
void testLauncher(Server &server) {
    Team studio(nullptr);
    login(studio,server.url,server.key);
    auto who=request(studio,"issue",{{"name","Guest"},{"role","guest"},{"team","Design"},{"days",1}});
    request(studio,"directory");
    auto cfg=settings();cfg.options.tools=Chat;
    check(studio.apply(cfg,who["id"].toInt(),false).isEmpty(),"guest permission");
    Link sourceLink(source);
    auto *share=new TeamShare(&studio,&sourceLink,who["id"].toInt(),cfg,&studio);
    bool published=false;
    QObject::connect(&sourceLink,&Link::invitation,share,&TeamShare::publish);
    QObject::connect(share,&TeamShare::published,share,[&]{published=true;});
    QObject::connect(&sourceLink,&Link::pending,share,&TeamShare::approve);
    sourceLink.host(cfg,QHostAddress::LocalHost,0);
    check(until([&]{return published;}),"publish to guest");
    Home home;home.show();QApplication::processEvents();
    check(home.findChild<QPushButton *>("workspace")->isHidden(),"a workspace button without a team");
    button(home,"Teams")->click();
    auto *workspace=home.findChild<Workspace *>();
    check(workspace,"missing workspace");
    auto *tabs=workspace->findChild<QTabWidget *>();
    workspace->findChild<QLineEdit *>("teamOrigin")->setText(server.url.toString());
    workspace->findChild<QLineEdit *>("teamKey")->setText(who["key"].toString());
    button(*workspace,"Join workspace")->click();
    check(until([&]{return tabs->isEnabled() && tabs->tabText(0)=="Sessions";}),"join workspace through launcher");
    check(!button(home,"Share")->isEnabled(),"guest hosted a session");
    home.showPage(1);
    check(home.findChild<QStackedWidget *>()->currentIndex()==0,"shortcut bypassed guest restrictions");
    auto *inbox=tabs->currentWidget()->findChild<QTableWidget *>();
    check(inbox && inbox->rowCount()==1 && until([&]{return inbox->isVisible();}),"invitation missing");inbox->selectRow(0);
    if (qApp->arguments().contains("--preview")) workspace->grab().save("inbox.png");
    button(*workspace,"Connect")->click();
    check(until([&]{
        auto *client=home.findChild<ViewingSession *>();
        return client && client->windows().size()==1 && client->windows().first()->isVisible();
    }),"viewer failed to join from inbox");
    sourceLink.stop();
    check(until([&]{return home.isVisible() && !home.findChild<ViewingSession *>();}),"guest session did not close");
    share->finish();
    button(home,"Workspaces")->click();workspace=home.findChild<Workspace *>();
    check(workspace,"workspace switch");
    check(until([&]{return workspace->findChild<QTabWidget *>()->isEnabled();}),"directory refresh");
    button(*workspace,"Use Personal")->click();button(*workspace,"Done")->click();
    check(until([&]{return !home.findChild<Workspace *>();}),"workspace still open");
    check(button(home,"Share")->isEnabled() && home.findChild<QPushButton *>("workspace")->isHidden(),"personal recovery");
    for (auto key:QSettings().allKeys()) {
        auto stored=QSettings().value(key).toByteArray();
        check(!stored.contains(who["key"].toString().toUtf8()) && !stored.contains("flux://"),"invitation or key saved");
    }
}
void limits() {
    check(Workspace::validTarget("room-1.example.org:3389") && Workspace::validTarget("192.168.2.1") &&
          !Workspace::validTarget("999.2.2.1") && !Workspace::validTarget("desk:65536") &&
          !Workspace::validTarget("desk /admin") && !Workspace::validTarget("user@host") &&
          !Workspace::validTarget("desk\n") && !Workspace::validTarget("desk.rdp/foo"),"external address validation");
    {
        auto cfg=settings();cfg.control=true;Viewer viewer(0,cfg);
        QMenu actions;viewer.inputMenu(&actions);
        auto *mapping=actions.findChild<QMenu *>("keyMapping");
        check(mapping,"missing key mapping menu");
        auto *ctrl=mapping->actions().at(2)->menu();
        ctrl->actions().first()->trigger();
        QList<Input> seen;
        QObject::connect(&viewer,&Viewer::input,&viewer,[&](Input input){seen.append(input);});
        QKeyEvent down(QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier);
        QKeyEvent up(QEvent::KeyRelease,Qt::Key_Control,Qt::NoModifier);
        QApplication::sendEvent(&viewer,&down);QApplication::sendEvent(&viewer,&up);
        check(seen.size()==2 && seen[0].code==Qt::Key_Meta && seen[1].code==Qt::Key_Meta,"key remap");
        viewer.setInk(1);seen.clear();
        QApplication::sendEvent(&viewer,&down);
        check(seen.isEmpty(),"keyboard control during annotation");
    }
    for (int i=0;i<3;++i) {
        Link host(source),viewer;
        bool started=false,ended=false;
        auto cfg=settings();cfg.options.managed=i==0;
        if (i==1) cfg.options.idleSeconds=1;
        if (i==2) cfg.options.durationSeconds=1;
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::started,&host,[&]{started=true;});
        QObject::connect(&host,&Link::finished,&host,[&]{ended=true;});
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until([&]{return ended;}) && started==(i!=0),"authorization or session timeout");
    }
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    if (app.arguments().value(1)=="--tls-session") {
        QSslSocket::setActiveBackend("openssl");
        auto args=app.arguments();
        auto config=QSslConfiguration::defaultConfiguration();
        config.addCaCertificates(QSslCertificate::fromPath(args.value(3)));
        QSslConfiguration::setDefaultConfiguration(config);
        Team client(nullptr,QString());
        auto token=QTextStream(stdin).readLine().toLatin1();
        bool done=false;
        client.signIn(QUrl(args.value(2)),token,[&](auto,QString error){
            if (!error.isEmpty()) qWarning()<<error;
            done=true;
        },{},args.value(4),"fixture");
        if (!until([&]{return done;},10000) || !client.signedIn()) return 1;
        client.signOut();
        return client.signedIn()?1:0;
    }
    if (app.arguments().contains("--relay")) qputenv("FLUXDESK_RELAY_ONLY","1");
    QTemporaryDir temp;
    if (!temp.isValid() || argc<3) return 2;
    app.setOrganizationName("FluxDesk");app.setApplicationName("TeamTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    // These sessions accept each file by hand. Never save to the real Downloads.
    QSettings().setValue("askWhereToSave",true);
    // Device keys go to a test-only service, kept in the temporary folder where the platform allows.
    Secrets::setService("FluxDesk team tests");
#ifndef Q_OS_WIN
    Secrets::setFolder(temp.path()+"/secrets");
#endif
    QSslSocket::setActiveBackend("openssl");styleApp();
    try {
        files(temp.path());testSignature();testDevice(temp.path());testPackages(temp.path());testAssistant(temp.path());
        Server server(temp.path());testManaged(server);testMembers(server,"en");testMembers(server,"it");testServerAddress(server);testFit(server);testLauncher(server);limits();
        qInfo()<<"Teams, collaboration, files, recording, watermark, leases and deadlines passed";
    } catch (const std::exception &e) {qCritical("FAILED: %s",e.what());return 1;}
}
