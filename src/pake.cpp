#include "pake.h"
#include <QMessageAuthenticationCode>
#include <QtEndian>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>
#include <array>
#include <utility>

namespace flux::Pake {
namespace {
using Number=std::unique_ptr<BIGNUM,decltype(&BN_clear_free)>;
using Point=std::unique_ptr<EC_POINT,decltype(&EC_POINT_clear_free)>;
const uchar *bytes(const QByteArray &data) {return reinterpret_cast<const uchar *>(data.constData());}
uchar *bytes(QByteArray &data) {return reinterpret_cast<uchar *>(data.data());}
void wipe(QByteArray &data) {if (!data.isEmpty()) OPENSSL_cleanse(data.data(),size_t(data.size()));data.clear();}
// RFC 9383, section 4. Nobody knows how these two relate to the generator.
const QByteArray blindViewer=QByteArray::fromHex("02886e2f97ace46e55ba9dd7242579f2993b64e16ef3dcab95afd497333d8fa12f");
const QByteArray blindHost=QByteArray::fromHex("03d8bbd6c639c62937b04d997f38c3770719c629d7014d49a24b4f98baa1292b49");
// The arithmetic. Every call returns nothing once one of them failed.
class Curve {
    std::unique_ptr<EC_GROUP,decltype(&EC_GROUP_free)> group;
    std::unique_ptr<BN_CTX,decltype(&BN_CTX_free)> work;
public:
    Curve():group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1),EC_GROUP_free),work(BN_CTX_secure_new(),BN_CTX_free) {}
    explicit operator bool() const {return group && work;}
    static Number none() {return {nullptr,BN_clear_free};}
    static Point nowhere() {return {nullptr,EC_POINT_clear_free};}
    // Any number of bytes, reduced to a scalar.
    Number scalar(const QByteArray &data) const {
        Number big(BN_bin2bn(bytes(data),int(data.size()),nullptr),BN_clear_free),result(BN_secure_new(),BN_clear_free);
        if (!big || !result) return none();
        BN_set_flags(big.get(),BN_FLG_CONSTTIME);
        if (BN_nnmod(result.get(),big.get(),EC_GROUP_get0_order(group.get()),work.get())!=1) return none();
        BN_set_flags(result.get(),BN_FLG_CONSTTIME);
        return result;
    }
    Number random() const {
        Number result(BN_secure_new(),BN_clear_free);
        do if (!result || BN_priv_rand_range(result.get(),EC_GROUP_get0_order(group.get()))!=1) return none();
        while (BN_is_zero(result.get()));
        BN_set_flags(result.get(),BN_FLG_CONSTTIME);
        return result;
    }
    // Only a point of this curve. Its order is prime, so there are no others.
    Point point(const QByteArray &data) const {
        Point result(EC_POINT_new(group.get()),EC_POINT_clear_free);
        if (!result || EC_POINT_oct2point(group.get(),result.get(),bytes(data),size_t(data.size()),work.get())!=1 ||
            EC_POINT_is_at_infinity(group.get(),result.get()) || EC_POINT_is_on_curve(group.get(),result.get(),work.get())!=1) return nowhere();
        return result;
    }
    // From the other side, always in the long form.
    Point received(const QByteArray &data) const {return data.size()==shareSize && data[0]==4 ? point(data) : nowhere();}
    Point times(const Number &n) const {
        Point result(EC_POINT_new(group.get()),EC_POINT_clear_free);
        return n && result && EC_POINT_mul(group.get(),result.get(),n.get(),nullptr,nullptr,work.get())==1 ? std::move(result) : nowhere();
    }
    Point times(const Point &p,const Number &n) const {
        Point result(EC_POINT_new(group.get()),EC_POINT_clear_free);
        return p && n && result && EC_POINT_mul(group.get(),result.get(),nullptr,p.get(),n.get(),work.get())==1 ? std::move(result) : nowhere();
    }
    Point plus(Point a,const Point &b) const {
        return a && b && EC_POINT_add(group.get(),a.get(),a.get(),b.get(),work.get())==1 ? std::move(a) : nowhere();
    }
    Point minus(Point a,Point b) const {
        return b && EC_POINT_invert(group.get(),b.get(),work.get())==1 ? plus(std::move(a),b) : nowhere();
    }
    QByteArray text(const Point &p) const {
        QByteArray data(shareSize,0);
        if (!p || EC_POINT_is_at_infinity(group.get(),p.get()) ||
            EC_POINT_point2oct(group.get(),p.get(),POINT_CONVERSION_UNCOMPRESSED,bytes(data),size_t(data.size()),work.get())!=size_t(shareSize)) return {};
        return data;
    }
    static QByteArray text(const Number &n) {
        QByteArray data(32,0);
        return n && BN_bn2binpad(n.get(),bytes(data),int(data.size()))==data.size() ? data : QByteArray();
    }
};
QByteArray expand(const QByteArray &key,const char *purpose,int size) {
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> kdf(EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF,nullptr),EVP_PKEY_CTX_free);
    QByteArray result(size,0);
    auto length=size_t(size);
    if (!kdf || EVP_PKEY_derive_init(kdf.get())<=0 || EVP_PKEY_CTX_set_hkdf_md(kdf.get(),EVP_sha256())<=0 ||
        EVP_PKEY_CTX_set1_hkdf_key(kdf.get(),bytes(key),int(key.size()))<=0 ||
        EVP_PKEY_CTX_add1_hkdf_info(kdf.get(),reinterpret_cast<const uchar *>(purpose),int(qstrlen(purpose)))<=0 ||
        EVP_PKEY_derive(kdf.get(),bytes(result),&length)<=0 || length!=size_t(size)) return {};
    return result;
}
struct Keys {QByteArray viewer,host,shared;};
Keys schedule(const Curve &curve,const QByteArray &context,const QByteArray &x,const QByteArray &y,
              const QByteArray &z,const QByteArray &v,const QByteArray &w0) {
    if (x.isEmpty() || y.isEmpty() || z.isEmpty() || v.isEmpty() || w0.size()!=32) return {};
    QByteArray transcript;
    const auto m=curve.text(curve.point(blindViewer)),n=curve.text(curve.point(blindHost));
    for (const auto &part:{context,QByteArray("client"),QByteArray("server"),m,n,x,y,z,v,w0}) {
        char size[8];
        qToLittleEndian(quint64(part.size()),size);
        transcript.append(size,8).append(part);
    }
    auto key=QCryptographicHash::hash(transcript,QCryptographicHash::Sha256);
    auto confirm=expand(key,"ConfirmationKeys",64);
    Keys result{confirm.left(32),confirm.mid(32),expand(key,"SharedKey",32)};
    wipe(transcript);wipe(key);wipe(confirm);
    return result.viewer.size()==32 && result.host.size()==32 && result.shared.size()==32 ? result : Keys();
}
QByteArray mac(const QByteArray &key,const QByteArray &share) {return QMessageAuthenticationCode::hash(share,key,QCryptographicHash::Sha256);}
bool same(const QByteArray &a,const QByteArray &b) {return a.size()==b.size() && !a.isEmpty() && CRYPTO_memcmp(a.constData(),b.constData(),size_t(a.size()))==0;}
}

bool Record::valid() const {return salt.size()==saltSize && w0.size()==32 && l.size()==shareSize;}
QByteArray Record::pack() const {return valid()?salt+w0+l:QByteArray();}
Record Record::unpack(const QByteArray &data) {
    if (data.size()!=saltSize+32+shareSize) return {};
    return {data.left(saltSize),data.mid(saltSize,32),data.mid(saltSize+32)};
}
QByteArray normalized(const QString &password) {
    // As RFC 8265 has it: one form for letters with accents, and one space.
    auto text=password.normalized(QString::NormalizationForm_C);
    for (auto &c:text) if (c.category()==QChar::Separator_Space) c=QLatin1Char(' ');
    return text.toUtf8();
}
Secret secret(const QString &password,const QByteArray &salt) {
    auto text=normalized(password);
    if (text.isEmpty() || salt.size()!=saltSize) return {};
    // 40 bytes for each half, so that reducing them leaves no pattern.
    QByteArray wide(80,0);
    const Curve curve;
    const auto seasoning="FluxDesk password v1\n"+salt;
    const bool ok=curve && EVP_PBE_scrypt(text.constData(),size_t(text.size()),bytes(seasoning),size_t(seasoning.size()),1<<16,8,1,
                                          96*1024*1024,bytes(wide),size_t(wide.size()))==1;
    wipe(text);
    Secret result;
    if (ok) result={Curve::text(curve.scalar(wide.left(40))),Curve::text(curve.scalar(wide.mid(40)))};
    wipe(wide);
    return result.valid()?result:Secret();
}
Record record(const Secret &secret,const QByteArray &salt) {
    const Curve curve;
    if (!curve || !secret.valid()) return {};
    Record result{salt,secret.w0,curve.text(curve.times(curve.scalar(secret.w1)))};
    return result.valid()?result:Record();
}
Record record(const QString &password) {
    QByteArray salt(saltSize,0);
    if (RAND_bytes(bytes(salt),saltSize)!=1) return {};
    return record(secret(password,salt),salt);
}

struct Prover::State {
    Curve curve;
    Secret secret;
    QByteArray context,share,shared;
    Number x=Curve::none();
};
Prover::Prover(Secret secret,QByteArray context,const QByteArray &scalar):s(std::make_unique<State>()) {
    s->secret=std::move(secret);s->context=std::move(context);
    if (!s->curve || !s->secret.valid()) return;
    s->x=scalar.isEmpty()?s->curve.random():s->curve.scalar(scalar);
    const auto &c=s->curve;
    s->share=c.text(c.plus(c.times(s->x),c.times(c.point(blindViewer),c.scalar(s->secret.w0))));
}
Prover::~Prover() {wipe(s->secret.w0);wipe(s->secret.w1);wipe(s->shared);}
QByteArray Prover::share() const {return s->share;}
QByteArray Prover::key() const {return s->shared;}
QByteArray Prover::finish(const QByteArray &answer) {
    // One answer for each share, whatever comes of it.
    const auto mine=std::exchange(s->share,{});
    const auto x=std::exchange(s->x,Curve::none());
    if (answer.size()!=shareSize+proofSize || mine.isEmpty()) return {};
    const auto &c=s->curve;
    const auto theirs=answer.left(shareSize);
    const auto bare=c.minus(c.received(theirs),c.times(c.point(blindHost),c.scalar(s->secret.w0)));
    auto z=c.text(c.times(bare,x)),v=c.text(c.times(bare,c.scalar(s->secret.w1)));
    auto keys=schedule(c,s->context,mine,theirs,z,v,s->secret.w0);
    wipe(z);wipe(v);
    QByteArray proof;
    if (!keys.host.isEmpty() && same(mac(keys.host,mine),answer.mid(shareSize))) {
        proof=mac(keys.viewer,theirs);
        s->shared=keys.shared;
    }
    wipe(keys.viewer);wipe(keys.host);wipe(keys.shared);
    return proof;
}

struct Verifier::State {
    Curve curve;
    Record record;
    QByteArray context,scalar,expected,waiting,shared;
};
Verifier::Verifier(Record record,QByteArray context,const QByteArray &scalar):s(std::make_unique<State>()) {
    s->record=std::move(record);s->context=std::move(context);s->scalar=scalar;
}
Verifier::~Verifier() {wipe(s->record.w0);wipe(s->expected);wipe(s->waiting);wipe(s->shared);}
QByteArray Verifier::key() const {return s->shared;}
QByteArray Verifier::answer(const QByteArray &share) {
    // The record works once, so nobody gets two guesses out of one try.
    auto record=std::exchange(s->record,{});
    const auto &c=s->curve;
    if (!c || !record.valid()) return {};
    const auto w0=c.scalar(record.w0),y=s->scalar.isEmpty()?c.random():c.scalar(s->scalar);
    const auto ours=c.text(c.plus(c.times(y),c.times(c.point(blindHost),w0)));
    const auto bare=c.minus(c.received(share),c.times(c.point(blindViewer),w0));
    auto z=c.text(c.times(bare,y)),v=c.text(c.times(c.received(record.l),y));
    auto keys=schedule(c,s->context,share,ours,z,v,record.w0);
    wipe(z);wipe(v);wipe(record.w0);
    if (keys.host.isEmpty()) return {};
    s->expected=mac(keys.viewer,ours);
    s->waiting=keys.shared;
    const auto result=ours+mac(keys.host,share);
    wipe(keys.viewer);wipe(keys.host);
    return result;
}
bool Verifier::finish(const QByteArray &proof) {
    auto expected=std::exchange(s->expected,{}),waiting=std::exchange(s->waiting,{});
    const bool ok=same(expected,proof);
    if (ok) s->shared=waiting;
    return ok;
}

QByteArray direction(const QByteArray &key,const char *purpose) {return key.size()==32?expand(key,purpose,32):QByteArray();}
namespace {
constexpr int tagSize=16;
using Cipher=std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)>;
std::array<uchar,12> nonce(quint32 number) {
    std::array<uchar,12> result{};
    qToBigEndian(number,result.data()+8);
    return result;
}
}
QByteArray seal(const QByteArray &key,quint32 number,const QByteArray &plain) {
    Cipher cipher(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    const auto iv=nonce(number);
    QByteArray result(plain.size()+tagSize,0);
    int size=0,rest=0;
    if (key.size()!=32 || !cipher || EVP_EncryptInit_ex(cipher.get(),EVP_aes_256_gcm(),nullptr,bytes(key),iv.data())!=1 ||
        EVP_EncryptUpdate(cipher.get(),bytes(result),&size,bytes(plain),int(plain.size()))!=1 ||
        EVP_EncryptFinal_ex(cipher.get(),bytes(result)+size,&rest)!=1 || size+rest!=plain.size() ||
        EVP_CIPHER_CTX_ctrl(cipher.get(),EVP_CTRL_GCM_GET_TAG,tagSize,bytes(result)+plain.size())!=1) return {};
    return result;
}
bool open(const QByteArray &key,quint32 number,const QByteArray &sealed,QByteArray &plain) {
    plain.clear();
    if (key.size()!=32 || sealed.size()<tagSize) return false;
    Cipher cipher(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    const auto iv=nonce(number);
    auto tag=sealed.right(tagSize);
    QByteArray result(sealed.size()-tagSize,0);
    int size=0,rest=0;
    if (!cipher || EVP_DecryptInit_ex(cipher.get(),EVP_aes_256_gcm(),nullptr,bytes(key),iv.data())!=1 ||
        EVP_DecryptUpdate(cipher.get(),bytes(result),&size,bytes(sealed),int(result.size()))!=1 ||
        EVP_CIPHER_CTX_ctrl(cipher.get(),EVP_CTRL_GCM_SET_TAG,tagSize,tag.data())!=1 ||
        EVP_DecryptFinal_ex(cipher.get(),bytes(result)+size,&rest)!=1 || size+rest!=result.size()) return false;
    plain=std::move(result);
    return true;
}
}
