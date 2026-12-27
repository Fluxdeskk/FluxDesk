#pragma once
// The account of an administrator that someone typed on another computer. The
// application and the service read the answers of Windows and space the tries
// here. The decisions have no Windows types, so every platform tests them.
#include <algorithm>
#include <cstdint>

namespace signin {
// Why Windows started nothing as that account.
enum class No : uint8_t {
    Wrong,   // The name or the password. Windows does not say which.
    Here,    // It exists and may not sign in at this computer, or not now.
    Service, // The Secondary Logon service is off.
    File,    // It cannot read the program.
    Other
};
// The numbers are those of Windows. The Windows code checks that they match.
constexpr No why(uint32_t error) {
    switch (error) {
    case 1317: case 1326: case 1332: case 1355: // No such user, wrong name or password, no such name, no such domain.
        return No::Wrong;
    case 1311: // Nobody is there to ask about a domain's account.
    case 1327: case 1328: case 1329: case 1330: case 1331: // No password or a policy, hours, computer, expired password, turned off.
    case 1385: case 1793: case 1907: case 1909: // May not sign in this way, expired, has to change the password, locked.
        return No::Here;
    case 1058: case 1060: case 1062: case 1722: case 1753: // Turned off, missing, not running, not answering.
        return No::Service;
    case 5: return No::File;
    }
    return No::Other;
}
// Whoever typed something wrong waits before the next try, and longer each
// time: three seconds at first and three minutes at most. The clock is the
// caller's, in milliseconds.
class Tries {
public:
    static constexpr uint64_t first=3000,most=180000;
    uint64_t wait(uint64_t now) const {return now<open?open-now:0;}
    void failed(uint64_t now) {
        open=now+std::min(first<<std::min(count,6),most);
        if (count<6) ++count;
    }
    void worked() {open=0;count=0;}
private:
    uint64_t open=0;
    int count=0;
};
}
