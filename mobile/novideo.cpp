#include "phonevideo.h"
#include <stdexcept>

// The test build on a Mac draws video like a phone, but has no phone's
// decoder or encoder. It tells hosts that it takes no video, and sends none.
namespace flux {
struct PhoneVideo::Impl {};
bool PhoneVideo::available() {return false;}
PhoneVideo::PhoneVideo(QSize) {throw std::runtime_error("This build cannot decode video.");}
PhoneVideo::~PhoneVideo()=default;
std::shared_ptr<PhoneFrame> PhoneVideo::decode(QByteArrayView) {return {};}
bool PhoneVideo::behind() const {return false;}
std::shared_ptr<PhoneFrame> PhoneVideo::late(int) {return {};}
QString PhoneVideo::name() const {return {};}
struct PhoneEncoder::Impl {};
bool PhoneEncoder::available() {return false;}
PhoneEncoder::PhoneEncoder(QSize,int) {throw std::runtime_error("This build cannot make video.");}
PhoneEncoder::~PhoneEncoder()=default;
QByteArray PhoneEncoder::encode(const QImage &,int) {return {};}
QString PhoneEncoder::name() const {return {};}
bool PhoneEncoder::unfinished() {return false;}
}
