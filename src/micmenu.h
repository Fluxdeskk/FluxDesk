#pragma once
#include "model.h"
class QMenu;

namespace flux {
struct MicSelection {
    bool send=false,listen=false;
    Audio::Output output;
    QString summary() const;
};
void fillMicMenu(QMenu *menu,const MicSelection &current,bool hosting,bool canSend,bool canListen,
                 std::function<void(MicSelection)> choose);
}
