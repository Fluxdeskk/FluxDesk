#pragma once
#include <QByteArray>
#include <QList>

// Two computers that control each other would send one pointer around in
// circles, as each shows the other in a window. So a session asks the other
// side which computer it runs on. The question is random and the answer mixes
// it with the computer's own identity, which tells nobody anything they could
// compare elsewhere. The connection that was made later ends.
//
//   question  16 bytes, of this process
//   answer    16 bytes: the start of SHA-256(question + identity)
namespace flux::LoopGuard {
const QByteArray &question();
// `identity` is for tests. Otherwise it is this computer.
QByteArray answer(const QByteArray &question,const QByteArray &identity={});
// Who controls this computer now through this process: the question and one
// answer for each. Another process here can compare them with where it connects.
QByteArray visitors();
constexpr int size=16;
}
