FluxDesk is a free, open-source remote desktop for Windows, macOS and Linux. See and control another computer with a 12-digit code, encrypted end to end and without an account.

**[Download for your computer](https://fluxdeskk.github.io/download/)** · [Documentation](https://fluxdeskk.github.io/docs/)

### New in $version

- **Teams: adding members works again.** In earlier versions the name could not be typed and the server answered with an ID error.
- **Teams is easier to use:** the form says what is wrong and keeps what you typed, a new key comes with the address of the server and a **Copy** button, and the name of a former member can be used again. **Request help** works in every language.
- **Windows with several monitors:** a window that you open on a screen you don't see comes to the one you see, instead of only showing in the taskbar.
- **Programs that run as administrator:** if Windows keeps your clicks away from one, FluxDesk tells you and offers to ask for access.
- **Android app:** every release now has an APK for phones and tablets, in preview. Use your computers from the phone, or share its screen. [How to install it](https://github.com/Fluxdeskk/FluxDesk/blob/main/guides/desktop.md#the-android-app).
- **Permissions on a Mac:** FluxDesk leads you through them without dead ends, also after an earlier version or when macOS reopens the app.

Access for new team members now lasts 30 days unless you choose otherwise. Before, it was one day.

Install $version on both computers for all of this, and on your team server if you have one. It still connects to 1.0.2 and 1.0.1.

**To update,** choose **Update** in FluxDesk. If it only shows the release page, as the first 1.0.2 does, download $version once and install it over the one you have. Your settings and computers stay.

### What it does

- **Screen and control:** sharp text, low delay, several monitors and virtual screens.
- **Slow connections:** text arrives first and exact, photographs and film sharpen as the connection allows.
- **Files, clipboard, sound and chat** in both directions, with permissions you choose.
- **Access anytime** to your own computers, also after a restart.
- **SSH** terminals, files and tunnels.
- **Teams:** your own workspace server with members, policies and an audit log.
- **22 languages**, and updates from inside the app.

### Packages

- **Windows** x64 and ARM64: installer (EXE) and portable ZIP, Full and Lite. The MSI is for administrators who set up many computers without a question.
- **macOS** Apple silicon and Intel: app ZIP, Full and Lite.
- **Linux** x86_64 and aarch64: deb for Ubuntu 26.04, rpm for Fedora 44 and newer, and tarball, each Full and Lite. An AppImage and a Flatpak bundle for other distributions.
- **Android** 9 and newer on 64-bit ARM: APK for phones and tablets, in preview.
- The source and the standalone Teams server.

### Good to know

- Windows is tested the most. Sharing a Mac or a Linux computer, and the Android app, are in preview.
- The Mac apps are signed and notarized. The Windows packages are not signed by a publisher, so Windows warns first: choose **More info**, then **Run anyway**. See how to install FluxDesk on [Windows](https://fluxdeskk.github.io/docs/install-windows/) and on a [Mac](https://fluxdeskk.github.io/docs/install-mac/).
- Check a download against SHA256SUMS.txt. SHA256SUMS.txt.asc signs that list with the [FluxDesk release key](https://github.com/Fluxdeskk/FluxDesk/blob/main/packaging/release-key.asc). See [how to check it](https://github.com/Fluxdeskk/FluxDesk/blob/main/guides/distribution.md#check-a-download).
