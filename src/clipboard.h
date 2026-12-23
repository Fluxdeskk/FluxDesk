#pragma once
#include <QImage>
#include <QMimeData>
#include <QString>
#include <memory>

namespace flux {
// Only text and a bounded list of emphasis runs cross the connection.
// Never pass HTML, URLs, image data or stylesheet rules from a peer to Qt.
struct ClipboardText {
    static constexpr auto marker="application/x-fluxdesk-clipboard";
    QString text,html;
    static QByteArray encode(const QMimeData *source,bool formatted,bool automatic);
    static ClipboardText decode(const QByteArray &packet);
    std::unique_ptr<QMimeData> mime() const;
};
// What two current versions exchange by themselves: longer text, and images
// as plain pixels, so that no image file of a peer is ever opened.
struct ClipboardContents {
    // Why there is nothing to send, also told to the other side.
    enum class Kept : quint8 { No, Empty, Private, Files, TooLarge };
    static constexpr int maxText=4<<20;           // Bytes of UTF-8.
    static constexpr int maxPixels=40'000'000;    // 8K fits.
    static constexpr int maxPacked=64<<20;
    ClipboardText text;
    QImage image;
    bool secret=false;
    bool empty() const {return text.text.isEmpty() && image.isNull();}
    // `passOn` takes what another session placed, and `secrets` what a
    // password manager did, which stays marked. Never a FluxDesk invitation.
    static ClipboardContents take(const QMimeData *source,bool formatted,bool passOn,bool secrets,Kept &why);
    // An image takes a while. Call these off the main thread for one.
    QByteArray pack() const;
    static ClipboardContents unpack(const QByteArray &bytes);
    static bool pictured(const QByteArray &bytes); // Without unpacking anything.
    std::unique_ptr<QMimeData> mime() const;
};
}
