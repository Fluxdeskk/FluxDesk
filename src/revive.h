#pragma once
#include <QString>

// A crash must not leave a computer out of reach until somebody gets to it.
// The program then starts again by itself in the background, answers its saved
// devices, and opens the sessions again that were open. Only after it ran for a
// minute, and at most five times in a row, so that it cannot go on for ever.
namespace flux::Revive {
// First thing in main(). In a program that was started this way, waits until
// the one that crashed is gone, and returns how often that happened in a row.
int arrived(int argc,char **argv);
// From now on. `program` is what starts it, and `before` is what arrived()
// returned.
void enable(const QString &program,int before,int settleMs=60000);
// Not any more: the person quits, and it stays closed whatever happens then.
void stop();
// For crash handlers. Uses nothing that a crash may have left broken.
void now();
}
