#include "link.h"
#include "log.h"

// Documents that both sides write together, on the way between the two. Both
// know them (SharedDocuments). What they say is up to shareddocs.cpp.
namespace flux {
void Link::shareDocuments(bool on) {
    if (std::exchange(documents,on)==on) return;
    if (!on) documentBytes=0; // Whoever had them may be gone without a word.
    if (phase!=Phase::Live) return;
    if (hosting) stateAbilities();else sayAbilities();
    tellDocuments();
}
void Link::tellDocuments() {
    const bool now=phase==Phase::Live && can(SharedDocuments);
    if (std::exchange(documentsTold,now)==now) return;
    const auto mark=saved?hosting?authenticatedPeer:ownKey:invite.internet.size()>=49?invite.internet.mid(16,32):invite.pin;
    emit documentsReady(now,now?mark:QByteArray());
}
void Link::sendDocument(QByteArray message,bool large) {
    if (phase!=Phase::Live || !can(SharedDocuments) || message.isEmpty()) return;
    // What others write says nothing about whether this viewer still works here.
    if (!hosting) activeAt=micros();
    if (!large) {send(DocumentPart,0,message);return;}
    message.prepend(documentMark);
    if (net) haul(std::move(message));
    else send(Bulk,0,message);
}
// False only for what no honest side sends, because it ends the session.
bool Link::documentMessage(QByteArray b) {
    // Either side can stop while a message is on its way.
    if (!can(SharedDocuments)) return true;
    documentBytes+=b.size();
    // Far more than a DocLine lets out before it hears that something arrived.
    if (b.isEmpty() || documentBytes>16*1024*1024) {
        qCWarning(lcSession).noquote()<<tag()<<"got more of shared documents than it allows:"<<documentBytes<<"bytes are waiting.";
        return false;
    }
    // Only what someone does there. The rest goes back and forth by itself. See shareddocs.cpp.
    if (QByteArrayView("UCMFZ").contains(b[0])) activeAt=micros();
    emit documentReceived(b);
    return true;
}
}
