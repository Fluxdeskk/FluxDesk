#pragma once
// For the windows of the app: a desktop with Wayland asks by itself which
// screen to share, and may promise not to ask again. See portaldesk.h. On
// other systems nothing of this is there.
#include <functional>
class QObject;

namespace flux::DesktopAsks {
// Keeps the promises of this desktop where only this person can read them, and
// finds out in the background what it can do. `changed` follows on the main thread.
void begin(QObject *context,std::function<void()> changed);
bool here();                  // This desktop asks.
bool control();               // It can let others work here. True until it is known.
bool remembers(bool control); // It promised not to ask again, for working or only for watching.
void forget();                // It asks the next time.
}
