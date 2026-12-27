// The relays and the proxy that people choose: what they may type, what a file
// from elsewhere may contain, who gets asked, and what a proxy answers. The
// proxies here are small servers of this test.
#include "home.h"
#include "relays.h"
#include "saveddevices.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QNetworkProxyFactory>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtConcurrentRun>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {if (!value) throw std::runtime_error(reason);}
static bool wait(const std::function<bool()> &done,int ms=20000) {
    QElapsedTimer t;t.start();
    while (!done()) {if (t.elapsed()>ms) return false;QCoreApplication::processEvents(QEventLoop::AllEvents,20);}
    return true;
}
static QString typed(const QString &address,const QString &token={}) {
    QString why;
    const auto r=Relays::Relay::typed(address,token,&why);
    if (!r && why.isEmpty()) return "no reason";
    return r?QString::fromLatin1(r->line()):QString();
}
static void addresses() {
    check(typed(" relay.example.org ")=="https://relay.example.org","A plain name");
    check(typed("https://Relay.Example.org/")=="https://relay.example.org","Capitals and a slash");
    check(typed("https://relay.example.org:443")=="https://relay.example.org","The usual port");
    check(typed("relay.example.org:8443","abc.DEF-1=")=="https://relay.example.org:8443#abc.DEF-1=","A port and a token");
    check(typed(QString::fromUtf8("bücher.example"))=="https://xn--bcher-kva.example","A name with an umlaut");
    check(typed("[fd00::5]:8443")=="https://[fd00::5]:8443","An IPv6 address");
    for (const char *no:{"","http://relay.example.org","ftp://relay.example.org","https://","https://a:b@relay.example.org","https://relay.example.org/path",
                         "https://relay.example.org?x=1","https://relay.example.org#token","relay.example.org:0","relay.example.org:70000","two words"})
        check(typed(no).isEmpty(),"Something that is no address of a relay passed");
    for (const char *no:{"two words","a\r\nb","a,b","a#b"}) check(typed("relay.example.org",no).isEmpty(),"A token that breaks the list passed");
    check(typed("relay.example.org",QString(257,'x')).isEmpty() && typed(QString(400,'a')).isEmpty(),"Something too long passed");
}
static void files() {
    const QList<Relays::Relay> two{{"https://one.example","secret"},{"https://two.example:8443",""}};
    QString why;
    check(Relays::imported(Relays::exported(two,true),&why)==two,"A list did not come back");
    const auto open=Relays::exported(two,false);
    check(!open.contains("secret") && Relays::imported(open,&why)->at(0).token.isEmpty(),"A token left without being asked for");
    check(Relays::imported("one.example\n https://two.example:8443#key \n",&why)==QList<Relays::Relay>({{"https://one.example",""},{"https://two.example:8443","key"}}),"Pasted addresses");
    QByteArray many="{\"format\":\"fluxdesk-relays\",\"version\":1,\"relays\":[";
    for (int i=0;i<9;++i) many+=(i?",":"")+QByteArray("{\"url\":\"https://r")+QByteArray::number(i)+".example\"}";
    const QList<QByteArray> bad{"","{","[]","{}",many+"]}",QByteArray(20000,'x'),QByteArray(20000,' ')+"{}","one.example\nnot an address at all",
        R"({"format":"fluxdesk-relays","version":2,"relays":[]})",R"({"format":"other","version":1,"relays":[]})",
        R"({"format":"fluxdesk-relays","version":1,"relays":{}})",R"({"format":"fluxdesk-relays","version":1,"relays":[7]})",
        R"({"format":"fluxdesk-relays","version":1,"relays":[{"url":"http://plain.example"}]})",
        R"({"format":"fluxdesk-relays","version":1,"relays":[{"url":"https://ok.example","token":"a b"}]})",QByteArray("\xff\xfe\x00{",4)};
    for (const auto &data:bad) {
        why.clear();
        const bool taken=Relays::imported(data,&why).has_value();
        if (taken || why.isEmpty()) qCritical()<<"Taken"<<taken<<data.left(80);
        check(!taken && !why.isEmpty(),"A damaged list was taken, or nobody hears why not");
    }
    // The same relay twice is one.
    check(Relays::imported("one.example\none.example",&why)->size()==1,"One relay twice");
}
static void choices() {
    using S=Relays::Source;
    QSettings prefs;
    check(Relays::settings().source==S::Unset && Relays::undecided() && Relays::access(true)==RelayAccess::Disabled,"Public relays are used without a choice");
    // A first start stays undecided, also the next time.
    Relays::settle(false);Relays::settle(true);
    check(Relays::undecided(),"A first start took the public relays");
    // An earlier version was here and used them.
    prefs.remove("relays/source");Relays::settle(true);
    check(Relays::settings().source==S::Public && !Relays::undecided() && Relays::access(true)==RelayAccess::Automatic && Relays::access(false)==RelayAccess::Disabled,
          "An update took the relays away");
    prefs.remove("relays/source");prefs.setValue("publicRelays",false);Relays::settle(true);
    check(Relays::undecided(),"Someone who had turned them off got them back");
    prefs.remove("publicRelays");

    Relays::Settings own{S::Own,{{"https://one.example","secret"}},{Relays::Proxy::Socks,"proxy.example",1080,"ann","p@ss word:/"}};
    check(Relays::save(own) && Relays::settings()==own && Relays::access(true)==RelayAccess::Configured,"The settings did not come back");
    const QUrl line(QString::fromLatin1(own.proxy.line()),QUrl::StrictMode);
    check(line.isValid() && line.scheme()=="socks5" && line.host()=="proxy.example" && line.port()==1080 && line.userName(QUrl::FullyDecoded)=="ann" &&
          line.password(QUrl::FullyDecoded)=="p@ss word:/" && !own.proxy.line().contains(' ') && own.proxy.line().count('@')==1,"The proxy for the transport");
    const auto carried=Relays::carried();
    check(carried.relays=="https://one.example#secret" && carried.proxy==own.proxy.line(),"What the process before sign-in gets");
    const auto back=Relays::Carried::unpack(carried.pack());
    check(back.relays==carried.relays && back.proxy==carried.proxy && Relays::Carried::unpack("{").relays.isEmpty() && Relays::Carried::unpack(QByteArray(9000,'x')).proxy.isEmpty(),"What it reads");
    // Secrets stay out of the settings file, and nobody else reads them.
    prefs.sync();
    for (const auto &key:prefs.allKeys()) check(!prefs.value(key).toString().contains("secret") && !prefs.value(key).toString().contains("p@ss"),"A secret is in the settings");
#ifndef Q_OS_WIN
    const auto path=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/reconnect/ways";
    check(QFile::exists(path) && !(QFile::permissions(path)&(QFile::ReadGroup|QFile::ReadOther)),"Others can read the secrets");
#endif
#ifndef Q_OS_WIN
    // One that can't be read any more is not the same as none: nothing goes around it.
    {
        QFile kept(path);check(kept.open(QIODevice::ReadWrite),"The secrets");
        const auto all=kept.readAll();kept.resize(0);kept.write("{");kept.close();
        const auto lost=Relays::settings().proxy;
        Relays::apply();
        const auto now=QNetworkProxyFactory::proxyForQuery(QNetworkProxyQuery(QUrl("https://example.org"))).first();
        check(lost.named() && !lost.problem().isEmpty() && now.hostName()=="127.0.0.1" && now.port()==9 && Relays::carried().proxy=="http://127.0.0.1:9","A proxy that can't be read counts as none");
        check(kept.open(QIODevice::WriteOnly) && kept.write(all)==all.size(),"The secrets again");kept.close();
        Relays::apply();check(Relays::settings()==own,"The secrets did not come back");
    }
#endif
    // Web requests go through the proxy, but not to this network, and sockets never.
    const auto proxy=[](const char *url){return QNetworkProxyFactory::proxyForQuery(QNetworkProxyQuery(QUrl(url))).first().type();};
    check(proxy("https://example.org")==QNetworkProxy::Socks5Proxy && proxy("https://192.168.1.4")==QNetworkProxy::NoProxy &&
          proxy("https://team.local")==QNetworkProxy::NoProxy && proxy("https://server")==QNetworkProxy::NoProxy,"Which requests use the proxy");
    check(QNetworkProxyFactory::proxyForQuery(QNetworkProxyQuery("example.org",43132)).first().type()==QNetworkProxy::NoProxy,"A session went to the proxy");

    for (const Relays::Proxy &bad:{Relays::Proxy{Relays::Proxy::Http,"",80,"",""},Relays::Proxy{Relays::Proxy::Http,"proxy",0,"",""},Relays::Proxy{Relays::Proxy::Http,"proxy",80,"a:b","c"},
                                   Relays::Proxy{Relays::Proxy::Socks,"proxy",80,"","c"},Relays::Proxy{Relays::Proxy::Socks,"http://proxy",80,"",""},
                                   Relays::Proxy{Relays::Proxy::Socks,"a@b",80,"",""},Relays::Proxy{Relays::Proxy::Socks,"proxy",80,QString(300,'x'),"c"}}) {
        auto wrong=own;wrong.proxy=bad;
        check(!bad.problem().isEmpty() && !Relays::save(wrong) && Relays::settings()==own,"A proxy that cannot work was saved");
    }
    auto empty=own;empty.own.clear();
    check(!Relays::save(empty),"No relays of my own were saved as some");
    check(Relays::save({S::Unset,{},{}}) && !QFile::exists(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/reconnect/ways"),"Nothing is left of the secrets");
}
// Answers everyone with the same bytes, one piece for each time they say something.
class Stub final : public QTcpServer {
public:
    explicit Stub(QList<QByteArray> answers):answers(std::move(answers)) {
        listen(QHostAddress::LocalHost);
        connect(this,&QTcpServer::newConnection,this,[this]{
            auto *s=nextPendingConnection();
            auto at=std::make_shared<int>(0);
            connect(s,&QTcpSocket::readyRead,this,[this,s,at]{
                heard+=s->readAll();
                if (*at<this->answers.size()) s->write(this->answers[(*at)++]);else s->disconnectFromHost();
            });
        });
    }
    QByteArray heard;
private:
    QList<QByteArray> answers;
};
static Relays::Trial::Result attempt(const char *kind,quint16 port) {
    std::atomic<quint8> stop{0};
    auto work=QtConcurrent::run([&]{return Relays::attempt({"https://relay.invalid","token"},QByteArray(kind)+"ann:pw@127.0.0.1:"+QByteArray::number(port),stop);});
    check(wait([&]{return work.isFinished();},30000),"The trial never ended");
    return work.result().result;
}
static void trials() {
    using T=Relays::Trial;
    Stub login({"\x05\xff"}),wrong({"\x05\x02",QByteArray("\x01\x01",2)}),denied({QByteArray("\x05\x00",2),QByteArray("\x05\x02\x00\x01",4)}),
         beyond({QByteArray("\x05\x00",2),QByteArray("\x05\x04\x00\x01",4)}),strange({"hello"}),
         http({"HTTP/1.1 407 No\r\n\r\n"}),httpDenied({"HTTP/1.1 403 No\r\n\r\n"}),httpBeyond({"HTTP/1.1 502 No\r\n\r\n"});
    check(attempt("socks5://",login.serverPort())==T::ProxyLogin && attempt("socks5://",wrong.serverPort())==T::ProxyLogin,"A wrong login for SOCKS5");
    check(wrong.heard.contains("ann") && wrong.heard.contains("pw") && !login.heard.contains("pw"),"The login goes only to a proxy that asks");
    check(attempt("socks5://",denied.serverPort())==T::ProxyDenies && attempt("socks5://",beyond.serverPort())==T::Silent,"Refusals of SOCKS5");
    check(beyond.heard.contains("relay.invalid"),"The name was looked up here instead of by the proxy");
    check(attempt("socks5://",strange.serverPort())==T::ProxyAbsent,"Something else than a proxy");
    check(attempt("http://",http.serverPort())==T::ProxyLogin && attempt("http://",httpDenied.serverPort())==T::ProxyDenies && attempt("http://",httpBeyond.serverPort())==T::Silent,"Refusals of an HTTP proxy");
    check(http.heard.startsWith("CONNECT relay.invalid:443 ") && !http.heard.contains("token"),"The token of the relay went to the proxy");
    quint16 closed=0;
    {QTcpServer s;s.listen(QHostAddress::LocalHost);closed=s.serverPort();}
    check(attempt("http://",closed)==T::ProxyAbsent,"A proxy that is not there");
    std::atomic<quint8> stopped{1};
    check(Relays::attempt({"https://relay.invalid",""},{},stopped).result==T::Canceled,"A trial that was canceled");
    check(Relays::attempt({"nonsense",""},{},stopped).result==T::Canceled,"A trial of nonsense");
}
namespace flux { struct RelaysTest {
    static void question() {
        QSettings().setValue("relays/source","unset");
        Home home;home.show();
        check(home.relaysButton->text()==Relays::summary(Relays::settings()),"The settings don't say that nothing is chosen");
        const auto ask=[&]{
            home.field->setText("1234 5678 9018");
            home.joinCode("123456789018");
            return home.relayQuestion;
        };
        auto dialog=ask();
        if (!dialog) {
            // The number may not be a valid code. Find one that is.
            for (int i=0;i<10 && !dialog;++i) {home.joinCode(QString("12345678901%1").arg(i));dialog=home.relayQuestion;}
        }
        check(dialog && !home.busy(),"A code was looked up over the internet before anyone chose relays");
        auto *go=dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        check(!go->isEnabled(),"Nothing is chosen, but it goes on");
        dialog->reject();
        check(wait([&]{return !home.relayQuestion;}) && Relays::undecided() && !home.busy(),"Cancel is not a choice");
        dialog=ask();
        for (int i=0;i<10 && !dialog;++i) {home.joinCode(QString("12345678901%1").arg(i));dialog=home.relayQuestion;}
        QPushButton *publicOnes=nullptr;
        for (auto *b:dialog->findChildren<QPushButton *>("choice")) if (b->property("which")=="public") publicOnes=b;
        check(publicOnes,"The public relays are not offered");
        dialog->findChild<QPushButton *>("onlyNearby")->click();
        check(wait([&]{return !home.relayQuestion && home.busy();}) && !home.internetAccess->isChecked() && Relays::undecided(),
              "Only the same network was chosen, but it does not go on there");
        home.end();
        // My own relays, typed without pressing Add.
        home.internetAccess->setChecked(true);
        home.openRelays();
        auto *sheet=home.findChild<QDialog *>("relayDialog");
        check(sheet,"The relays can't be opened");
        auto *save=sheet->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        save->click();
        check(sheet->isVisible() && Relays::undecided(),"An empty list was saved");
        sheet->findChild<QLineEdit *>("relayAddress")->setText("relay.example.org");
        sheet->findChild<QLineEdit *>("relayToken")->setText("key");
        save->click();
        const auto now=Relays::settings();
        check(now.source==Relays::Source::Own && now.own==QList<Relays::Relay>({{"https://relay.example.org","key"}}) && home.relaysButton->text()=="relay.example.org","My own relay was not saved");
    }
};}
int main(int argc,char **argv) {
    QCoreApplication::setOrganizationName("FluxDeskTest");QCoreApplication::setApplicationName(QString("Relays-%1").arg(QCoreApplication::applicationPid()));
    QStandardPaths::setTestModeEnabled(true);
    qputenv("FLUXDESK_NO_AGENTS","1");
    for (const char *name:{"FLUXDESK_RELAY_URL","FLUXDESK_PUBLIC_RELAYS","FLUXDESK_PROXY"}) qunsetenv(name);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    int result=0;
    try {
        addresses();files();choices();trials();
        styleApp();
        RelaysTest::question();
        qInfo()<<"Relays and proxies: typing, files, choices, refusals and the first question";
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    QSettings().clear();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    return result;
}
