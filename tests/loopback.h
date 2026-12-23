#pragma once
// Whether only the loopback address listens on `port`, read from the system's
// socket table. Connecting to this computer's network address instead can be
// answered by a proxy of a virtual machine, as on CI runners.
#include <QProcess>
#include <QRegularExpression>
#include <QStringList>
#include <optional>

inline std::optional<bool> onlyLoopbackListens(quint16 port) {
    QProcess p;
#if defined(Q_OS_WIN)
    p.start("netstat",{"-an","-p","TCP"});
#elif defined(Q_OS_MACOS)
    p.start("/usr/sbin/netstat",{"-an","-p","tcp"});
#else
    p.start("ss",{"-ltn"});
#endif
    if (!p.waitForFinished(10000) || p.exitCode()) return std::nullopt;
    // 127.0.0.1:port (Linux, Windows) or 127.0.0.1.port (macOS), and any other address.
    const QRegularExpression local(QString(R"((\S+)[.:]%1\s)").arg(port));
    bool found=false;
    for (const auto &line:QString::fromLocal8Bit(p.readAllStandardOutput()).split('\n')) {
        if (!line.contains("LISTEN")) continue;
        for (auto m=local.globalMatch(line+' ');m.hasNext();) {
            const auto address=m.next().captured(1);
            // The first address on the line is where it listens.
            found=true;
            if (address!="127.0.0.1" && address!="[::1]" && address!="::1") return false;
            break;
        }
    }
    return found?std::optional(true):std::nullopt;
}
