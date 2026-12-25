#pragma once
#include <QByteArray>
#include <openssl/evp.h>

namespace flux {
// SHA-256 with the instructions that processors have for it. The one in Qt
// does without them, which makes it the slowest step of a file transfer.
class Sha256 {
public:
    Sha256():state(EVP_MD_CTX_new()) {reset();}
    ~Sha256() {EVP_MD_CTX_free(state);}
    Sha256(const Sha256 &)=delete;
    Sha256 &operator=(const Sha256 &)=delete;
    void reset() {EVP_DigestInit_ex(state,EVP_sha256(),nullptr);}
    void addData(QByteArrayView data) {EVP_DigestUpdate(state,data.data(),size_t(data.size()));}
    // Of everything so far. More can follow.
    QByteArray result() const {
        QByteArray digest(32,0);
        auto *copy=EVP_MD_CTX_new();
        EVP_MD_CTX_copy_ex(copy,state);
        EVP_DigestFinal_ex(copy,reinterpret_cast<unsigned char *>(digest.data()),nullptr);
        EVP_MD_CTX_free(copy);
        return digest;
    }
private:
    EVP_MD_CTX *state;
};
}
