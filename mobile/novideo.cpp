#include "phonevideo.h"
#include <stdexcept>

// The test build on a Mac draws video like a phone, but has no phone's
// decoder. It tells hosts that it takes no video.
namespace flux {
struct PhoneVideo::Impl {};
bool PhoneVideo::available() {return false;}
PhoneVideo::PhoneVideo(QSize) {throw std::runtime_error("This build cannot decode video.");}
PhoneVideo::~PhoneVideo()=default;
std::shared_ptr<PhoneFrame> PhoneVideo::decode(QByteArrayView) {return {};}
bool PhoneVideo::behind() const {return false;}
std::shared_ptr<PhoneFrame> PhoneVideo::late(int) {return {};}
QString PhoneVideo::name() const {return {};}
}
