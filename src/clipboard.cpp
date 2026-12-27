#include "clipboard.h"
#include "localclipboard.h"
#include "log.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QtConcurrent>
#include <QtEndian>
#include <atomic>
#include <functional>
#include <mutex>
#include <numeric>
#include <vector>

namespace flux {
namespace {
constexpr int limit=16384, maxRuns=512;
class LocalDocument final : public QTextDocument {
    QVariant loadResource(int,const QUrl &) override {return {};}
};
// One-use invitations and workspace keys never leave by themselves. A key is
// copied alone. Code and logs may hold 43 such characters in a row too.
bool invites(const QString &text) {
    static const QRegularExpression secret(QStringLiteral("flux://|/watch#|^\\s*[A-Za-z0-9_-]{43}\\s*$"),
                                           QRegularExpression::CaseInsensitiveOption);
    return secret.match(text).hasMatch();
}
bool allowed(const QString &text,bool automatic) {
    if (text.isEmpty() || text.size()>limit || text.contains(QChar::Null) || text.toUtf8().size()>limit) return false;
    return !automatic || !invites(text);
}
bool local(const QMimeData *source) {
    const auto urls=source->urls();
    return std::any_of(urls.begin(),urls.end(),[](const QUrl &url){return url.isLocalFile();});
}
// A link copied in a browser comes as a URL, often with text too.
QString words(const QMimeData *source) {
    if (source->hasText()) return source->text();
    QStringList links;
    for (const auto &url:source->urls()) links+=url.toString();
    return links.join('\n');
}
QByteArray styled(const QMimeData *source,const QString &plain) {
    const auto html=source->html();
    if (html.isEmpty() || html.size()>65536) return {};
    LocalDocument doc;
    doc.setHtml(html);
    QJsonArray runs;
    QString combined;
    for (auto block=doc.begin();block.isValid();block=block.next()) {
        if (block!=doc.begin()) {
            runs.append(QJsonArray{0,"\n"});
            combined+='\n';
        }
        for (auto it=block.begin();!it.atEnd();++it) {
            const auto fragment=it.fragment();
            if (!fragment.isValid() || fragment.charFormat().isImageFormat()) return {};
            auto f=fragment.charFormat();
            int flags=(f.fontWeight()>=QFont::Bold?1:0) | (f.fontItalic()?2:0) |
                      (f.fontUnderline()?4:0) | (f.fontStrikeOut()?8:0);
            auto part=fragment.text();
            combined+=part;
            runs.append(QJsonArray{flags,part});
            if (runs.size()>maxRuns || combined.size()>limit) return {};
        }
    }
    if (combined!=plain || runs.isEmpty() || runs.size()>maxRuns) return {};
    return QJsonDocument(runs).toJson(QJsonDocument::Compact);
}
// The runs of a peer become text and markup made here.
ClipboardText runsOf(const QByteArray &body) {
    const auto runs=QJsonDocument::fromJson(body).array();
    if (runs.size()>maxRuns) return {};
    ClipboardText result;
    result.html="<div style=\"white-space:pre-wrap\">";
    for (const auto &item:runs) {
        auto run=item.toArray();
        if (run.size()!=2 || !run[1].isString()) return {};
        const int flags=run[0].toInt(-1);
        auto part=run[1].toString();
        if (flags<0 || flags>15 || part.isEmpty() || !part.isValidUtf16()) return {};
        result.text+=part;
        auto safe=part.toHtmlEscaped().replace("\n","<br>");
        if (flags&1) safe="<b>"+safe+"</b>";
        if (flags&2) safe="<i>"+safe+"</i>";
        if (flags&4) safe="<u>"+safe+"</u>";
        if (flags&8) safe="<s>"+safe+"</s>";
        result.html+=safe;
    }
    result.html+="</div>";
    return result;
}
}
QByteArray ClipboardText::encode(const QMimeData *source,bool formatted,bool automatic) {
    if (!source || (automatic && (source->hasFormat(marker) || local(source) || LocalClipboard::concealed(source)))) return {};
    auto text=words(source);
    if (!allowed(text,automatic)) {
        // Only the size, never the text.
        if (text.size()>limit || text.toUtf8().size()>limit)
            qCWarning(lcFiles).noquote()<<QString("Clipboard text of %1 characters was not sent: the limit is 16 KiB.").arg(text.size());
        return {};
    }
    if (formatted && source->hasHtml()) {
        auto bytes=styled(source,text);
        if (!bytes.isEmpty() && bytes.size()<=limit) return char(0xff)+QByteArray(1,automatic?'S':'F')+bytes;
    }
    return (automatic?QByteArray("\xffT",2):QByteArray())+text.toUtf8();
}
ClipboardText ClipboardText::decode(const QByteArray &packet) {
    if (packet.isEmpty() || packet.size()>limit+2) return {};
    const bool tagged=packet.front()==char(0xff);
    if (tagged && packet.size()<3) return {};
    const auto body=tagged?packet.mid(2):packet;
    if (body.size()>limit) return {};
    if (!tagged || packet[1]=='T') {
        auto text=QString::fromUtf8(body);
        if (text.toUtf8()!=body || !allowed(text,tagged)) return {};
        return {text,{}};
    }
    if (packet[1]!='S' && packet[1]!='F') return {};
    const auto result=runsOf(body);
    return allowed(result.text,packet[1]=='S')?result:ClipboardText{};
}
std::unique_ptr<QMimeData> ClipboardText::mime() const {
    auto data=std::make_unique<QMimeData>();
    data->setText(text);
    if (!html.isEmpty()) data->setHtml(html);
    data->setData(marker,"1");
    return data;
}
namespace {
enum Section : quint8 { Text=1, Runs=2, Picture=3, Secret=4 };
constexpr int band=128<<10; // Raw bytes of an image packed at a time.
void add(QByteArray &to,Section kind,const QByteArray &body) {
    char head[5]{char(kind)};
    qToBigEndian(quint32(body.size()),head+1);
    to.append(head,5).append(body);
}
// Each byte as its difference from the pixel above, which repeats a lot.
void turn(QByteArray &rows,int stride,bool back) {
    auto *p=reinterpret_cast<uchar *>(rows.data());
    const auto count=rows.size();
    if (back) for (qsizetype i=stride;i<count;++i) p[i]=uchar(p[i]+p[i-stride]);
    else for (qsizetype i=count-1;i>=stride;--i) p[i]=uchar(p[i]-p[i-stride]);
}
// Bands do not depend on each other, so a few threads share them. This one helps.
void share(int count,const std::function<void(int)> &work) {
    static QThreadPool helpers;
    static std::once_flag once;
    std::call_once(once,[]{helpers.setMaxThreadCount(qBound(1,QThread::idealThreadCount()-1,3));helpers.setExpiryTimeout(3000);});
    if (count<3) {for (int i=0;i<count;++i) work(i);return;}
    std::vector<int> all(size_t(count),0);
    std::iota(all.begin(),all.end(),0);
    QtConcurrent::blockingMap(&helpers,all,[&](int i){work(i);});
}
// Width, height and whether it has transparency, then bands of whole rows.
QByteArray packed(const QImage &source) {
    const bool clear=source.hasAlphaChannel();
    const auto image=source.convertToFormat(clear?QImage::Format_RGBA8888:QImage::Format_RGB888);
    if (image.isNull()) return {};
    const int stride=image.width()*(clear?4:3),rows=qMax(1,band/stride);
    QByteArray out(5,0);
    qToBigEndian(quint16(image.width()),out.data());qToBigEndian(quint16(image.height()),out.data()+2);
    out[4]=clear;
    std::vector<QByteArray> bands(size_t((image.height()+rows-1)/rows));
    std::atomic<qint64> total{0};
    share(int(bands.size()),[&](int n) {
        if (total>ClipboardContents::maxPacked) return;
        const int y=n*rows,count=qMin(rows,image.height()-y);
        QByteArray part;part.reserve(qsizetype(count)*stride);
        for (int i=0;i<count;++i) part.append(reinterpret_cast<const char *>(image.constScanLine(y+i)),stride);
        turn(part,stride,false);
        bands[size_t(n)]=qCompress(part,3);
        total+=bands[size_t(n)].size()+4;
    });
    if (total+out.size()>ClipboardContents::maxPacked) return {};
    out.reserve(qsizetype(total)+out.size());
    for (const auto &small:bands) {
        char size[4];qToBigEndian(quint32(small.size()),size);
        out.append(size,4).append(small);
    }
    return out;
}
QImage unpacked(const QByteArray &in) {
    if (in.size()<9) return {};
    const int width=qFromBigEndian<quint16>(in.constData()),height=qFromBigEndian<quint16>(in.constData()+2),clear=in[4];
    if (!width || !height || (clear&~1) || qint64(width)*height>ClipboardContents::maxPixels) return {};
    const int stride=width*(clear?4:3),rows=qMax(1,band/stride);
    // A few bytes must not claim a huge picture.
    if (qint64(stride)*height>qint64(in.size())*1100) return {};
    struct Band {qsizetype at;quint32 size;};
    std::vector<Band> bands;
    qsizetype at=5;
    for (int y=0;y<height;y+=rows) {
        const qsizetype raw=qsizetype(qMin(rows,height-y))*stride;
        if (in.size()-at<8) return {};
        const auto size=qFromBigEndian<quint32>(in.constData()+at);at+=4;
        // qUncompress trusts the stated size, so check that and the input first.
        if (size<4 || size>quint32(raw+raw/100+64) || qsizetype(size)>in.size()-at ||
            qFromBigEndian<quint32>(in.constData()+at)!=quint32(raw)) return {};
        bands.push_back({at,size});at+=size;
    }
    if (at!=in.size()) return {};
    QImage image(width,height,clear?QImage::Format_RGBA8888:QImage::Format_RGB888);
    if (image.isNull()) return {};
    auto *to=image.bits();
    const auto line=image.bytesPerLine();
    std::atomic_bool damaged{false};
    share(int(bands.size()),[&](int n) {
        if (damaged) return;
        const int y=n*rows,count=qMin(rows,height-y);
        const auto &one=bands[size_t(n)];
        auto part=qUncompress(reinterpret_cast<const uchar *>(in.constData()+one.at),one.size);
        if (part.size()!=qsizetype(count)*stride) {damaged=true;return;}
        turn(part,stride,true);
        for (int i=0;i<count;++i) memcpy(to+(y+i)*line,part.constData()+qsizetype(i)*stride,size_t(stride));
    });
    return damaged?QImage():image;
}
}
ClipboardContents ClipboardContents::take(const QMimeData *source,bool formatted,bool passOn,bool secrets,Kept &why) {
    ClipboardContents result;
    why=Kept::Empty;
    if (!source || !LocalClipboard::answers() || (!passOn && source->hasFormat(ClipboardText::marker))) return {};
    result.secret=LocalClipboard::concealed(source);
    if (result.secret && !secrets) {why=Kept::Private;return {};}
    if (local(source)) {why=Kept::Files;return {};}
    auto text=words(source);
    if (!text.isEmpty()) {
        // A sheet or a document brings a picture of itself too. The text is what it says.
        if (text.contains(QChar::Null)) return {};
        if (invites(text)) {why=Kept::Private;return {};}
        if (text.size()>maxText || text.toUtf8().size()>maxText) {
            qCWarning(lcFiles).noquote()<<QString("Clipboard text of %1 characters was not sent: the limit is 4 MiB.").arg(text.size());
            why=Kept::TooLarge;return {};
        }
        if (formatted && text.size()<=limit && source->hasHtml()) {
            const auto runs=styled(source,text);
            if (!runs.isEmpty()) result.text.html=QString::fromUtf8(runs); // Until pack() sends it.
        }
        result.text.text=std::move(text);
        why=Kept::No;
        return result;
    }
    if (!source->hasImage()) return {};
    result.image=qvariant_cast<QImage>(source->imageData());
    if (result.image.isNull()) return {};
    if (qint64(result.image.width())*result.image.height()>maxPixels || result.image.width()>65535 || result.image.height()>65535) {
        qCWarning(lcFiles).noquote()<<QString("A clipboard image of %1x%2 was not sent: it is too large.").arg(result.image.width()).arg(result.image.height());
        why=Kept::TooLarge;return {};
    }
    why=Kept::No;
    return result;
}
QByteArray ClipboardContents::pack() const {
    QByteArray out;
    if (secret) add(out,Secret,"1");
    if (!text.text.isEmpty()) add(out,Text,text.text.toUtf8());
    if (!text.html.isEmpty()) add(out,Runs,text.html.toUtf8());
    if (!image.isNull()) {
        const auto pixels=packed(image);
        if (pixels.isEmpty()) return {};
        add(out,Picture,pixels);
    }
    return out.size()>maxPacked?QByteArray():out;
}
bool ClipboardContents::pictured(const QByteArray &bytes) {
    for (qsizetype at=0;bytes.size()-at>=5;at+=5+qsizetype(qFromBigEndian<quint32>(bytes.constData()+at+1)))
        if (bytes[at]==char(Picture)) return true;
    return false;
}
ClipboardContents ClipboardContents::unpack(const QByteArray &bytes) {
    ClipboardContents result;
    if (bytes.size()>maxPacked) return {};
    QByteArray runs;
    for (qsizetype at=0;at<bytes.size();) {
        if (bytes.size()-at<5) return {};
        const auto kind=quint8(bytes[at]);
        const auto size=qFromBigEndian<quint32>(bytes.constData()+at+1);at+=5;
        if (qsizetype(size)>bytes.size()-at) return {};
        const auto body=bytes.mid(at,size);at+=size;
        if (kind==Text) {
            result.text.text=QString::fromUtf8(body);
            if (body.size()>maxText || result.text.text.toUtf8()!=body || result.text.text.contains(QChar::Null) || invites(result.text.text)) return {};
        } else if (kind==Runs) runs=body;
        else if (kind==Picture) {
            if (!result.image.isNull()) return {}; // One is enough to fill memory with.
            result.image=unpacked(body);
            if (result.image.isNull()) return {};
        } else if (kind==Secret) result.secret=true;
        // Later versions may add more kinds.
    }
    // Emphasis counts only where it says the same.
    if (!runs.isEmpty() && runs.size()<=65536) {
        const auto styled=runsOf(runs);
        if (styled.text==result.text.text) result.text.html=styled.html;
    }
    return result;
}
std::unique_ptr<QMimeData> ClipboardContents::mime() const {
    if (!image.isNull()) {
        auto data=std::make_unique<QMimeData>();
        data->setImageData(image);
        return data;
    }
    return text.mime();
}
}
