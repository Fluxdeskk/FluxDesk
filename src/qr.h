#pragma once
#include <QByteArray>
#include <QImage>

// A QR code for a phone's camera: bytes with medium error correction, up to
// 213 of them. Written after ISO/IEC 18004.
namespace flux::Qr {
// One pixel for each module, black and white, without the quiet zone. Null if
// it is too long.
QImage modules(const QByteArray &text);
// For the screen, with the quiet zone, always dark on white.
QImage picture(const QByteArray &text,int size);
}
