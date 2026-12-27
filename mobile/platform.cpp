// The shared session code names the parts of the platform layer that a host on
// a desktop uses. A phone has none of them, so these say that there is nothing
// to capture, control or report, and fail closed if something asks anyway. An
// Android phone that is shared has its own way for that, see hostingphone.h.
#include "colorprofile.h"
#include "language.h"
#include "gamepad.h"
#include "hostcontrol.h"
#include "keymapper.h"
#include "model.h"
#include "virtualmic.h"
#include "virtualscreen.h"
#include <QCoreApplication>
#include <QPermissions>
#include <stdexcept>

namespace flux {
QVector<Display> displays() {return {};}
std::unique_ptr<Capture> capture(const Display &,int,Sound) {
    throw std::runtime_error("This app cannot share the screen of this device.");
}
bool requestPermissions(bool,QString &why) {
    why=tr("This app views and controls other computers. It cannot share the screen of this device.");
    return false;
}
VirtualScreen createVirtualScreen(const CancelScreen &) {return VirtualScreen::failed(tr("This app cannot add screens."));}
void inject(const Display &,Input) {}
#ifdef FLUX_PHONE_HOST // The keys are in hostinginput.cpp. Which character they make is up to the viewer.
std::optional<char32_t> keyMakes(int,bool) {return 0;}
bool terminalInFront() {return false;}
std::optional<bool> textSelected() {return {};}
std::optional<bool> editingText() {return {};}
#else
int nativeKey(int) {return -1;}
#endif
void releaseInput() {}
bool penSupported() {return false;}
void keepPen() {}
QPoint cursorPosition() {return {-1,-1};}
QRect activeWindow() {return {};}
PointerState pointerState() {return PointerState::Shown;}
bool pointerHidden() {return false;}
PointerShape pointerShape(quint64) {return {};}
#if !defined(_WIN32) && !defined(__APPLE__)
bool textSupported() {return true;} // For a host. Whether it may be controlled is another question.
#endif
#if defined(__APPLE__) || defined(Q_OS_ANDROID)
// The system asks once and remembers. Info.plist and the manifest say why.
void requestMicrophonePermission(QObject *context,std::function<void(bool)> done) {
    qApp->requestPermission(QMicrophonePermission{},context,[done=std::move(done)](const QPermission &permission){
        done(permission.status()==Qt::PermissionStatus::Granted);
    });
}
#endif
#ifdef __APPLE__
QByteArray displayProfile(const Display &) {return {};}
QColorSpace screenColors(const QWidget *) {return QColorSpace::SRgb;}
#endif
#ifdef Q_OS_MACOS
bool changingVirtualScreen() {return false;}
// Only for testing this app on a Mac. Its gamepads stay with the desktop app.
std::vector<std::unique_ptr<PadSource>> padSources() {return {};}
#endif
// Programs on a phone never receive a microphone from the other computer.
bool VirtualMicrophone::available() {return false;}
std::shared_ptr<VirtualMicrophone> VirtualMicrophone::acquire(QString *why) {
    if (why) *why=tr("This app cannot offer a microphone to other apps.");
    return {};
}
void VirtualMicrophone::cleanUp() {}
QString VirtualMicrophone::label() {return tr("%1 microphone").arg(QCoreApplication::applicationName());}
std::optional<QString> VirtualMicrophone::cableInput(const QString &) {return std::nullopt;}
bool VirtualMicrophone::isFeed(const QByteArray &) {return false;}
QString VirtualMicrophone::driverInput() {return {};}
bool VirtualMicrophone::defaultInputIsDriver() {return false;}
std::optional<Audio::Output> VirtualMicrophone::find() {return std::nullopt;}
void VirtualMicrophone::setRunner(Runner) {}
VirtualMicrophone::~VirtualMicrophone()=default;
QByteArray VirtualMicrophone::device() const {return {};}
// Nobody restarts a phone from elsewhere.
std::shared_ptr<Power> powerControl() {return {};}
#ifdef Q_OS_ANDROID
// Qt counts Android as Linux. These would otherwise come from the X11 host code.
std::shared_ptr<Resolutions> resolutions() {return {};}
std::unique_ptr<VirtualPads> createVirtualPads(VirtualPads::Rumble) {return {};}
bool padsSupported() {return false;}
bool padsReady() {return false;}
PadBus openPadBus(bool,const CancelScreen &) {return {false,{},tr("Gamepads are not available on this device.")};}
std::vector<std::unique_ptr<PadSource>> padSources() {return {};}
#endif
}
