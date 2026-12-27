#pragma once
#include <functional>
class QWidget;

namespace flux {
// Which relays this phone uses: those of its person, pasted from a computer or
// typed, or the public ones. `first` is the question before the first
// connection that needs one. `done` hears whether to go on over the internet,
// and nothing if the person changed their mind.
void openRelaySheet(QWidget *over,bool first,std::function<void(bool internet)> done);
}
