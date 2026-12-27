#include "asking.h"
#include "pake.h"
#include <QCryptographicHash>
#include <QtEndian>
#include <memory>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace flux {
namespace {
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
const uchar *bytes(const QByteArray &b) {return reinterpret_cast<const uchar *>(b.constData());}
QByteArray hash(const QByteArray &data) {return QCryptographicHash::hash(data,QCryptographicHash::Sha256);}
}
Asking::Asking() {
    QByteArray fresh(32,0),opening(openingSize,0),point(shareSize,0);
    if (RAND_bytes(reinterpret_cast<uchar *>(fresh.data()),32)!=1 || RAND_bytes(reinterpret_cast<uchar *>(opening.data()),openingSize)!=1) return;
    const Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519,nullptr,bytes(fresh),32),EVP_PKEY_free);
    size_t size=shareSize;
    if (!key || EVP_PKEY_get_raw_public_key(key.get(),reinterpret_cast<uchar *>(point.data()),&size)!=1 || size!=shareSize) return;
    secret=fresh;own=point;random=opening;
}
QByteArray Asking::promised(const QByteArray &share,const QByteArray &opening) {return hash("FluxDesk asking promise v1\n"+share+opening);}
std::optional<Asking::Result> Asking::finish(const QByteArray &hostShare,const QByteArray &viewerShare,const QByteArray &promise,const QByteArray &context) const {
    const auto &theirs=hostShare==own?viewerShare:hostShare;
    if (!valid() || theirs.size()!=shareSize || theirs==own) return {};
    const Key mine(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519,nullptr,bytes(secret),32),EVP_PKEY_free);
    const Key other(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519,nullptr,bytes(theirs),shareSize),EVP_PKEY_free);
    if (!mine || !other) return {};
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> work(EVP_PKEY_CTX_new(mine.get(),nullptr),EVP_PKEY_CTX_free);
    QByteArray shared(32,0);
    size_t size=32;
    // It fails for the few points that lead to the same secret with every key.
    if (!work || EVP_PKEY_derive_init(work.get())<=0 || EVP_PKEY_derive_set_peer(work.get(),other.get())<=0 ||
        EVP_PKEY_derive(work.get(),reinterpret_cast<uchar *>(shared.data()),&size)<=0 || size!=32 || shared==QByteArray(32,0)) return {};
    Result result;
    // Each part has a fixed length but the last one.
    result.key=hash("FluxDesk asking v1\n"+shared+hostShare+viewerShare+promise+hash(context));
    const auto number=qFromBigEndian<quint64>(Pake::direction(result.key,"FluxDesk asking digits").constData())%1000000;
    const auto text=QString::number(number).rightJustified(6,'0');
    result.digits=text.left(3)+' '+text.mid(3);
    return result;
}
}
