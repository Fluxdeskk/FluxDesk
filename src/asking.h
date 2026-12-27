#pragma once
#include <QByteArray>
#include <QString>
#include <optional>

// Asking the person at a computer to be let in, without a code or a password
// that both would know. See knock.h for the messages. Whoever sits between the
// two could answer each of them as the other, so both screens show six digits
// that only match if nobody does. The viewer promises its share before it sees
// the one of the host. Without that, someone in between could try shares until
// the digits happen to be the same.
namespace flux {
class Asking {
public:
    static constexpr int shareSize=32,promiseSize=32,openingSize=16;
    Asking();
    bool valid() const {return secret.size()==32;}
    QByteArray share() const {return own;}
    QByteArray opening() const {return random;}
    QByteArray promise() const {return promised(own,random);}
    static bool keeps(const QByteArray &promise,const QByteArray &share,const QByteArray &opening) {return promise.size()==promiseSize && promised(share,opening)==promise;}
    struct Result {QByteArray key;QString digits;}; // Digits such as "482 091".
    // `context` is everything both said before. Nothing if the other share is no real one.
    std::optional<Result> finish(const QByteArray &hostShare,const QByteArray &viewerShare,const QByteArray &promise,const QByteArray &context) const;
private:
    static QByteArray promised(const QByteArray &share,const QByteArray &opening);
    QByteArray secret,own,random;
};
}
