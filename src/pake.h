#pragma once
#include <QByteArray>
#include <QString>
#include <memory>

// Proves a password to a computer without telling it to anyone else. This is
// SPAKE2+ from RFC 9383 with P-256, SHA-256, HKDF and HMAC. Someone who listens
// learns nothing, someone who pretends to be either side gets one guess for
// each try, and what the computer keeps does not open it anywhere.
namespace flux::Pake {
constexpr int shareSize=65,proofSize=32,saltSize=16;
// What a computer keeps of its password.
struct Record {
    QByteArray salt,w0,l;
    bool valid() const;
    QByteArray pack() const;               // 16 + 32 + 65 bytes
    static Record unpack(const QByteArray &data);
};
// What someone who types the password works with. Never saved.
struct Secret {
    QByteArray w0,w1;
    bool valid() const {return w0.size()==32 && w1.size()==32;}
};
// The same text typed on another system can come in another form.
QByteArray normalized(const QString &password);
// Both take about a quarter of a second and 64 MB of memory, on purpose.
Record record(const QString &password);
Secret secret(const QString &password,const QByteArray &salt);
Record record(const Secret &secret,const QByteArray &salt);
// The viewer. `context` is everything both sides said before and have to agree on.
class Prover {
public:
    Prover(Secret secret,QByteArray context,const QByteArray &scalar={}); // Only tests choose the scalar.
    ~Prover();
    QByteArray share() const;
    // Checks the answer of the computer, which is its share and its proof, and
    // returns ours. Empty if it does not know this password.
    QByteArray finish(const QByteArray &answer);
    QByteArray key() const;                // 32 bytes once finish() worked.
private:
    struct State;
    std::unique_ptr<State> s;
};
// The computer.
class Verifier {
public:
    Verifier(Record record,QByteArray context,const QByteArray &scalar={});
    ~Verifier();
    // Our share and proof. The proof lets the other side check one guess, so a
    // try counts from here on and not only once it turned out to be wrong.
    QByteArray answer(const QByteArray &share);
    bool finish(const QByteArray &proof);
    QByteArray key() const;
private:
    struct State;
    std::unique_ptr<State> s;
};
// For what both sides say afterward. Each key is for one direction, and each
// message has its number.
QByteArray direction(const QByteArray &key,const char *purpose);
QByteArray seal(const QByteArray &key,quint32 number,const QByteArray &plain);
// Nothing unless exactly this message came from someone with the key.
bool open(const QByteArray &key,quint32 number,const QByteArray &sealed,QByteArray &plain);
}
