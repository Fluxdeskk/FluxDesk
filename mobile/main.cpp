#include "connect.h"
#include "brandinfo.h"
#include "design.h"
#include "language.h"
#include "phone.h"
#include "relays.h"
#include "saveddevices.h"
#include <QSettings>
#include <QApplication>
#include <QBuffer>
#include <QImage>
#include <QSslSocket>
#include <QSurfaceFormat>
#include <QSysInfo>

// The viewer for phones and tablets. One window to connect, then the session.
int main(int argc,char **argv) {
#ifdef Q_OS_ANDROID
    // Every window draws with OpenGL from the start. Otherwise Qt makes the
    // window of a session anew when the first video picture arrives.
    qputenv("QT_WIDGETS_RHI","1");qputenv("QT_WIDGETS_RHI_BACKEND","opengl");
#endif
    // Video is drawn with OpenGL ES 3. Phones without it draw with the processor.
    QSurfaceFormat format;
#ifdef Q_OS_MACOS
    format.setVersion(3,2);format.setProfile(QSurfaceFormat::CoreProfile);
#else
    format.setVersion(3,0);
#endif
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc,argv);
    const QString product=QString::fromUtf8(flux::brand::name);
    QCoreApplication::setOrganizationName(QString::fromUtf8(flux::brand::organization));
    QCoreApplication::setApplicationName(product);
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    if (app.arguments().contains("--check-runtime")) {
        // No invitation, network or saved settings.
        QImage sample(64,64,QImage::Format_RGB32);sample.fill(Qt::darkCyan);
        for (const auto *format:{"PNG","JPEG"}) {
            QByteArray data;QBuffer buffer(&data);
            if (buffer.open(QIODevice::WriteOnly) && sample.save(&buffer,format) && QImage::fromData(data,format).size()==sample.size()) continue;
            qCritical().noquote()<<product<<"needs Qt PNG and JPEG support.";
            return 3;
        }
        qInfo().noquote()<<product<<"mobile viewer"<<app.applicationVersion()<<QSysInfo::buildCpuArchitecture()
                         <<"Qt"<<qVersion()<<app.platformName()<<"TLS"<<QSslSocket::activeBackend();
        return 0;
    }
    // The home screen hides during a session, and comes back after it.
    app.setQuitOnLastWindowClosed(false);
    flux::Phone::start();
    {
        // Something of an earlier start is left.
        const QSettings prefs;
        bool before=!flux::Saved::devices(false).isEmpty();
        for (const char *key:{"touchMode","touchKeys","vibrate","shareClipboard","keepScreenOn","statistics/share"}) before=before || prefs.contains(key);
        flux::Relays::settle(before);
        flux::Relays::apply();
    }
    flux::Language::start();
    flux::styleApp();
    int result;
    do {
        flux::Connect window;
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
        window.showMaximized();
#else
        window.resize(412,860);window.show();
#endif
        result=app.exec();
        if (result!=flux::Language::changed) break;
        flux::Language::start();
        // The style depends on the script.
        if (flux::ui::followsSystem()) flux::ui::followSystem();
        else flux::ui::setDarkMode(flux::ui::darkMode());
    } while (true);
    return result;
}
