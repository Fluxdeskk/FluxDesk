#pragma once
// A session between two processes, for shared.cpp. The host is a child that
// takes orders on its standard input and answers on its standard output.
namespace {
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(0x336699);}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
QByteArray digest(const QByteArray &b) {return QCryptographicHash::hash(b,QCryptographicHash::Sha256).toHex().left(16);}
// What is on this process's clipboard, in a word.
QByteArray summary() {
    const auto *m=qApp->clipboard()->mimeData();
    if (!m) return "nothing";
    if (m->hasImage()) {
        const auto image=qvariant_cast<QImage>(m->imageData()).convertToFormat(QImage::Format_RGB32);
        return "image-"+digest(QByteArray::fromRawData(reinterpret_cast<const char *>(image.constBits()),image.sizeInBytes()));
    }
    return "text-"+digest(m->text().toUtf8());
}
void say(const QByteArray &line) {std::cout<<line.constData()<<std::endl;}
void put(const QByteArray &order) {
    const auto word=order.split(' ');
    if (word[0]=="text") qApp->clipboard()->setText(QString::fromUtf8(QByteArray::fromHex(word[1])));
    else if (word[0]=="long") qApp->clipboard()->setText(QString::fromUtf8(QByteArray::fromHex(word[1])).repeated(word[2].toInt()));
    else if (word[0]=="image") qApp->clipboard()->setImage(photo(word[1].toInt(),word[2].toInt(),false));
    else if (word[0]=="copy") {
        QStringList paths;for (const auto &path:word.mid(1)) paths.append(QString::fromUtf8(QByteArray::fromHex(path)));
        copyFiles(paths);
    }
}
int pairHost() {
    auto sink=[](const flux::Display &,Input e){
        // What a program there would paste at the moment the key arrives. The
        // main thread owns the clipboard, as in the app.
        if (e.action==Action::KeyDown || e.action==Action::KeyUp || e.action==Action::Text)
            QMetaObject::invokeMethod(qApp,[e]{say("INPUT "+QByteArray::number(int(e.action))+' '+QByteArray::number(e.code)+' '+summary());});
    };
    // Never into a real folder of this computer.
    static QTemporaryDir folder;
    QThread net;net.start();
    auto *link=new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},sink);
    Collaboration tools(link,true);
    tools.setSaveFolder(folder.path());tools.setFolderLookup([](QPoint){return folder.path();});
    link->moveToThread(&net);
    QObject::connect(link,&Link::pending,link,&Link::approve);
    QObject::connect(link,&Link::invitation,qApp,[](const QString &text){say("LINK "+text.toUtf8());});
    Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
    cfg.options.tools=Clipboard|Files;
    cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
    const bool quic=qApp->arguments().contains("--quic");
    QMetaObject::invokeMethod(link,[=]() mutable {
        if (quic) {cfg.relays=RelayAccess::Disabled;link->hostInternet(cfg);} else link->host(cfg,QHostAddress::LocalHost,0);
    });
    std::thread orders([]{
        for (std::string line;std::getline(std::cin,line);) {
            const auto order=QByteArray::fromStdString(line);
            QMetaObject::invokeMethod(qApp,[order]{
                if (order=="look") return say("HAS "+summary());
                if (order=="files") return say("FILES "+QDir(folder.path()).entryList(QDir::Files).join(',').toUtf8());
                put(order);
            });
        }
        QMetaObject::invokeMethod(qApp,&QCoreApplication::quit);
    });
    QApplication::exec();
    QMetaObject::invokeMethod(link,[link]{link->stop();delete link;},Qt::BlockingQueuedConnection);
    net.quit();net.wait();
    orders.join();
    return 0;
}
void pairs(bool quic) {
    QProcess host;
    host.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    QStringList args{"-platform","offscreen","--host"};
    if (quic) args<<"--quic";
    QList<QByteArray> lines;
    QObject::connect(&host,&QProcess::readyReadStandardOutput,qApp,[&]{while (host.canReadLine()) lines.append(host.readLine().trimmed());});
    host.start(QCoreApplication::applicationFilePath(),args);
    const auto end=qScopeGuard([&]{host.closeWriteChannel();if (!host.waitForFinished(5000)) {host.kill();host.waitForFinished(2000);}});
    auto take=[&](const QByteArray &start,int ms){
        QByteArray found;
        until(ms,[&]{for (qsizetype i=0;i<lines.size();++i) if (lines[i].startsWith(start)) {found=lines.takeAt(i);return true;}return false;});
        return found.mid(start.size());
    };
    auto order=[&](const QByteArray &line){host.write(line+'\n');};
    auto there=[&](const QByteArray &what,int ms){
        QElapsedTimer clock;clock.start();
        while (clock.elapsed()<ms) {order("look");if (take("HAS ",1000)==what) return clock.elapsed();rest(10);}
        return qint64(-1);
    };
    const auto invitation=take("LINK ",20000);
    check(!invitation.isEmpty(),"no host");
    Link link;
    ViewingSession session{&link,"Local",nullptr};
    int frames=0;
    QObject::connect(&session,&ViewingSession::input,&session,[&](int id,Input e){session.deliver(id,e);});
    QObject::connect(&link,&Link::started,&session,[&](Config c){session.start(c,1);});
    QObject::connect(&link,&Link::frame,&session,[&](int,Picture){++frames;});
    qApp->clipboard()->setText("copied before the session");
    link.join(QString::fromUtf8(invitation));
    check(until(20000,[&]{return frames>0;}),"no session");
    // Both sides have agreed to share, as the session tools say.
    check(until(10000,[]{
        for (auto *w:QApplication::topLevelWidgets()) if (qobject_cast<Collaboration *>(w))
            for (auto *label:w->findChildren<QLabel *>()) if (label->text().startsWith("Copied text and images")) return true;
        return false;
    }),"the clipboard is not shared by itself");
    auto *window=session.windows().value(0);
    auto key=[&](int code,Qt::KeyboardModifiers mods,bool down){
        QKeyEvent e(down?QEvent::KeyPress:QEvent::KeyRelease,code,mods);QApplication::sendEvent(window,&e);
    };
    auto paste=[&]{
        key(Qt::Key_Control,Qt::ControlModifier,true);key(Qt::Key_V,Qt::ControlModifier,true);
        key(Qt::Key_V,Qt::ControlModifier,false);key(Qt::Key_Control,Qt::NoModifier,false);
        const auto down=QByteArray::number(int(Action::KeyDown))+' '+QByteArray::number(int(Qt::Key_V))+' ';
        return take("INPUT "+down,4000);
    };
    // The first paste, of what was copied before the session began.
    check(paste()==summary(),"the first paste came before the text");
    // Both ways, without touching anything.
    order("text "+QByteArray("from the host – ₹🌍").toHex());
    QElapsedTimer clock;clock.start();
    check(until(3000,[]{return qApp->clipboard()->text()==QString::fromUtf8("from the host – ₹🌍");}),"a copy at the host does not arrive");
    const auto out=clock.elapsed();
    qApp->clipboard()->setText("from the viewer");
    const auto in=there(summary(),3000);
    check(in>=0,"a copy at the viewer does not arrive");
    // A paste that follows a copy at once, small and large.
    for (const QByteArray &what:{QByteArray("text ")+QByteArray("quick").toHex(),"long "+QByteArray("many words ").toHex()+" 200000",QByteArray("image 1920 1080")}) {
        put(what);
        clock.start();
        const auto got=paste();
        qInfo().noquote()<<"Copy and paste of"<<what.left(20)<<"took"<<clock.elapsed()<<"ms";
        // A paste waits 1.5 s at most. A busy computer can need longer for a large copy, which still has to arrive then.
        check(got==summary() || (clock.elapsed()>=1500 && there(summary(),10000)>=0),"pasted before the copy arrived");
    }
    // Long text and an image from the host.
    for (const QByteArray &what:{"long "+QByteArray("pages of text ").toHex()+" 150000",QByteArray("image 1600 900")}) {
        order(what);order("look");
        const auto theirs=take("HAS ",3000);
        clock.start();
        check(until(8000,[&]{return summary()==theirs;}),"larger contents of the host do not arrive");
        qInfo().noquote()<<"From the host:"<<what.left(20)<<"after"<<clock.elapsed()<<"ms";
    }
    // A trackpad that slides sideways while a game holds the pointer.
    emit window->input({Action::Pan,0,0,120,true});emit window->input({Action::Pan,100,100,-120});
    // Copied files arrive once, however long the key is held, and the key stays here.
    QTemporaryDir files;
    QFile file(files.filePath("notes.txt"));check(file.open(QIODevice::WriteOnly) && file.write("notes")==5,"a file");file.close();
    auto *urls=new QMimeData;urls->setUrls({QUrl::fromLocalFile(file.fileName())});qApp->clipboard()->setMimeData(urls);
    rest(150);
    lines.clear();
    key(Qt::Key_Control,Qt::ControlModifier,true);
    for (int i=0;i<5;++i) {key(Qt::Key_V,Qt::ControlModifier,true);rest(30);}
    key(Qt::Key_V,Qt::ControlModifier,false);key(Qt::Key_Control,Qt::NoModifier,false);
    QByteArray saved;
    check(until(6000,[&]{order("files");saved=take("FILES ",1000);return !saved.isEmpty();}),"copied files did not arrive");
    rest(500);order("files");saved=take("FILES ",1000);
    check(saved=="notes.txt","files arrived more than once: "+saved);
    check(take("INPUT "+QByteArray::number(int(Action::KeyDown))+' '+QByteArray::number(int(Qt::Key_V)),50).isEmpty(),"the paste key went along with the files");
    qApp->clipboard()->setText("text again");
    check(paste()==summary(),"a paste after the files");
    // And the other way: files that are copied there come when this window is left for another one.
    window->activateWindow();
    check(until(3000,[&]{return window->isActiveWindow();}),"the window does not come to the front");
    const auto report=files.filePath("there/report.bin"),box=files.filePath("there/Box");
    const auto data=noise(6000000,9);
    write(report,data);write(box+"/a/deep.txt","deep");
    QWidget elsewhere;
    for (int round=0;round<2;++round) {
        order("copy "+report.toUtf8().toHex()+' '+box.toUtf8().toHex());
        check(until(4000,nothing),"nothing makes room for copied files");
        rest(200);check(nothing(),"files came although the window is still in front");
        elsewhere.show();elsewhere.activateWindow();
        clock.start();
        check(until(20000,[]{return arrived(2);}),"files copied at the host did not arrive");
        const auto here=places();
        check(inside(here[0]+"/a/deep.txt")=="deep" && inside(here[1])==data,"files copied at the host changed on the way");
        qInfo().noquote()<<"Files of 6 MB copied at the host can be pasted after"<<clock.elapsed()<<"ms";
        // Text goes on as before, in both directions.
        order("text "+QByteArray("after the files %1").replace("%1",QByteArray::number(round)).toHex());
        check(until(4000,[&]{return qApp->clipboard()->text()==QString("after the files %1").arg(round);}),"text of the host after its files");
        window->activateWindow();
        check(until(3000,[&]{return window->isActiveWindow();}),"the window does not come back");
        qApp->clipboard()->setText(QString("mine after the files %1").arg(round));
        check(there(summary(),3000)>=0,"text from here after the files");
    }
    // A paste over there takes the files from its own clipboard.
    order("copy "+report.toUtf8().toHex());
    check(until(4000,nothing),"room for the last files");
    lines.clear();paste();rest(300);
    check(nothing(),"a paste over there fetched something");
    qInfo().noquote()<<QString("Text arrived after %1 ms from the host and %2 ms from the viewer").arg(out).arg(in);
    link.stop();
}
}
