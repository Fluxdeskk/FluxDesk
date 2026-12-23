#pragma once
// A printer for one remote session. The system print service of the host
// sends each finished PDF here over IPP. It listens on 127.0.0.1 only, under
// a random path, and keeps documents in memory. Requests must carry a random
// user and password with HTTP Basic authentication, since other accounts here
// can read the path but not the credentials that CUPS keeps.
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <memory>
#include <vector>

namespace flux {
namespace ipp {
// Every request is checked against these before anything else happens.
constexpr int maxHead=8192;           // HTTP request line and headers.
constexpr int maxAttributes=64*1024;  // IPP header and attributes before the document.
constexpr int maxItems=1024;          // Attributes and values in one request.
constexpr int maxValue=1023;          // Bytes in one value.
constexpr int maxDepth=4;             // Collections inside collections.
constexpr int maxGroups=16;
enum Tag : quint8 {
    OperationGroup=0x01,JobGroup=0x02,EndOfAttributes=0x03,PrinterGroup=0x04,UnsupportedGroup=0x05,
    Unsupported=0x10,Unknown=0x12,NoValue=0x13,
    Integer=0x21,Boolean=0x22,Enumeration=0x23,
    OctetString=0x30,DateTime=0x31,Resolution=0x32,Range=0x33,BeginCollection=0x34,
    TextWithLanguage=0x35,NameWithLanguage=0x36,EndCollection=0x37,
    Text=0x41,Name=0x42,Keyword=0x44,Uri=0x45,UriScheme=0x46,Charset=0x47,Language=0x48,MimeType=0x49,MemberName=0x4a,
};
enum Operation : quint16 {
    PrintJob=0x02,ValidateJob=0x04,CreateJob=0x05,SendDocument=0x06,CancelJob=0x08,
    GetJobAttributes=0x09,GetJobs=0x0a,GetPrinterAttributes=0x0b,
};
enum Status : quint16 {
    Ok=0x0000,OkSubstituted=0x0001,BadRequest=0x0400,NotPossible=0x0404,NotFound=0x0406,TooLarge=0x0408,
    FormatNotSupported=0x040a,ValuesNotSupported=0x040b,CharsetNotSupported=0x040d,CompressionNotSupported=0x040f,
    FormatError=0x0411,InternalError=0x0500,OperationNotSupported=0x0501,VersionNotSupported=0x0503,
    NotAccepting=0x0506,Busy=0x0507,MultipleDocuments=0x0509,
};
struct Attribute;
struct Value {
    quint8 tag=NoValue;
    QByteArray bytes;
    std::vector<Attribute> members; // Of a collection.
    qint32 number() const;          // An integer, enum or boolean. Zero otherwise.
};
struct Attribute {
    QByteArray name;
    std::vector<Value> values;
};
struct Group {
    quint8 tag=OperationGroup;
    std::vector<Attribute> attributes;
    const Attribute *find(QByteArrayView name) const;
};
struct Message {
    quint8 major=2,minor=0;
    quint16 code=0;   // The operation of a request or the status of a response.
    qint32 id=0;
    std::vector<Group> groups;
};
// Reads one message and tells where its document data starts. False when the
// bytes are malformed or go past one of the limits above.
bool decode(QByteArrayView bytes,Message &message,qsizetype *data=nullptr);
QByteArray encode(const Message &message);
Value integer(qint32 value);
Value enumeration(qint32 value);
Value boolean(bool value);
Value string(quint8 tag,QByteArrayView text);
Value range(qint32 low,qint32 high);
Value collection(std::vector<Attribute> members);
}

class IppPrinter final : public QObject {
    Q_OBJECT
public:
    struct Job {
        quint32 id=0;
        QString title;
        int copies=1;
        quint8 sides=0;           // One-sided, then two-sided on the long and the short edge.
        bool monochrome=false;
        QByteArray pdf;
    };
    explicit IppPrinter(QObject *parent=nullptr);
    ~IppPrinter() override;
    // What the system shows. Call before start().
    void describe(const QString &name,const QString &info,const QString &location);
    void setDocumentLimit(qint64 bytes);
    bool start();
    void stop();
    bool running() const;
    // The device URI for CUPS, with the user and password in it.
    QUrl uri() const;
    // The oldest finished document, now marked as printing. False if none waits.
    bool take(Job &job);
    // How a document that was taken ended.
    void finish(quint32 id,bool delivered);
signals:
    void ready();                // A document can be taken.
    void cancelled(quint32 id);  // The client cancelled a job that was taken.
private:
    struct State;
    std::unique_ptr<State> s;
};
}
