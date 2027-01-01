# FluxDesk 1.0.3 packages

Choose a package for the computer that will run it. The host and viewer can use different editions. Keep the version the same on both ends. The [desktop guide](desktop.md#start-a-session) covers pairing.

| Platform | Native targets | Format | Validation so far |
| --- | --- | --- | --- |
| Windows | x64, ARM64 | Installer (EXE) and portable ZIP, Full and Lite | x64 local builds and tests. ARM64 needs a native run. |
| macOS | Apple silicon and Intel | Separate app ZIPs, Full and Lite | Apple silicon Lite and Full local builds and tests on macOS 26. Intel Lite cross-built on Apple silicon and checked with `lipo` and `otool` only. Intel needs a native run. |
| Linux | x86_64, aarch64 | Native tarballs, Full and Lite | Ubuntu 26.04 aarch64 in a virtual machine, native build, all CTest checks, installation, X11 capture under Xvfb and Wayland with sway. Development versions also ran on Ubuntu 26.04 x86_64 under WSL. Physical ARM boards need a run. |
| Linux with Flatpak | x86_64, aarch64 | Direct-install Full bundle and local repository | x86_64 sandbox launch. ARM64 and real desktop portals need testing. |
| iOS and iPadOS | Devices arm64, simulator x86_64 | Unsigned viewer app | Release deferred. Device and simulator apps compile and link with Xcode 26.6. Never run on a simulator or device. |
| Android | arm64-v8a and others, Android 9 or later | APK: viewer, and [sharing the phone](desktop.md#share-an-android-phone) | The arm64 APK builds and its contents are checked. Its code passes tests on a Mac. Sharing the phone was tried on Android 11 and 15 in the emulator. The released APK was also tried on Android 15 in the emulator: connecting, the picture, taps and keys. Never run on a real phone. |

The Windows results come from development versions. The newest Windows code was only compiled in a cross-check, which neither links nor runs it. The project's Windows packages are unsigned. The Windows MSIX minimum is build 19041, subject to the selected Qt kit and runtime. Target Windows 11 on ARM64. ScreenCaptureKit audio requires macOS 13 or newer. Check the packaged app's minimum OS as some dependencies require newer versions. Native Linux tarballs depend on the distribution's Qt, OpenSSL, C++ runtime, libc and, for Full, FFmpeg ABI. Use Flatpak where native library versions differ.

Build separately for each CPU with matching Qt, compiler, Rust, OpenSSL and FFmpeg libraries. CMake checks CPU, OS, pointer width and byte order against the Rust target. Set `-DFLUX_RUST_TARGET=<triple>` when the compiler target differs from the Rust host. Other little-endian Linux targets require compatible dependencies and their own builds and tests. There are no qualified 32-bit, big-endian or legacy OS packages.

## Drivers and host permissions

FluxDesk uses the OS display, keyboard, mouse, sound and camera interfaces. Install supported drivers from the operating system or hardware vendor. The Windows packages include two signed drivers, one for virtual screens and one for gamepads. Each is installed the first time someone uses that feature. The macOS app carries a microphone driver that an administrator installs by hand, described [below](#macos-microphone-driver-and-login-window). Windows packages include no virtual audio driver. Use an active, unlocked desktop, or [access before sign-in](desktop.md#access-before-sign-in) on Windows. Grant only the permissions needed for your session.

- **Windows** uses Desktop Duplication where available and can fall back to GDI. Keep **FluxScreen.exe** and **FluxService.exe** beside **FluxDesk.exe**. The first adds virtual screens and gamepads and runs [administrator access](desktop.md#administrator-access-on-a-windows-host) for one session, and the second provides access before sign-in and privacy mode. Both start only with an administrator’s approval, and only as the exact files this build came with. Adding a signature changes a file, so sign the finished MSIX instead, or sign these two before **FluxDesk.exe** is linked. Check Windows microphone and camera privacy settings. Personal invitation signing uses Windows DPAPI. FluxDesk listens on TCP 43133 once someone can [connect by address](tailscale.md), and on UDP 43134 while it shows a code. The firewall rule of access before sign-in covers private and work networks.
- **macOS** needs Screen Recording permission to host, Accessibility for remote input and separate microphone and camera permission when used. A viewer's restart or shutdown request needs Automation permission for the system. Restart after changing privacy settings if macOS requests it. [Access at the login window](desktop.md#access-at-the-login-window-on-a-mac) runs a copy of the app as root while the login window shows. FluxDesk listens on TCP 43133 once someone can [connect by address](tailscale.md).
- **Linux X11** needs RandR 1.5, 8-bit RGB channels and XTEST for control. Gamepads and pens need access to `/dev/uinput`, which a Flatpak doesn’t have. Browser guest sharing on Linux requires X11. [Access before sign-in](desktop.md#access-before-sign-in-on-linux) runs the installed program as a systemd service with root rights. It needs `/dev/dri`, `/dev/uinput`, logind, xkbcommon and, for most graphics cards, EGL and GBM, all of which it loads only when used. Open TCP 43133 in the firewall to [connect by address](tailscale.md).
- **Linux Wayland** hosts through PipeWire and the portals of the desktop: [ScreenCast](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html) for the picture and [RemoteDesktop](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.RemoteDesktop.html) for the keyboard and mouse. After accepting the viewer, someone chooses one screen in the dialog of the desktop, once if the desktop may remember it. Input goes over libei (`libei.so.1`) where the desktop and the system have it, and through the calls of the portal otherwise. A desktop without RemoteDesktop, such as Sway, can only be watched, unless this account may open `/dev/uinput`. FluxDesk installs no rule that opens it. See [Share a Linux desktop with Wayland](desktop.md#share-a-linux-desktop-with-wayland).
- **Privacy mode on Linux** needs XInput 2 and RandR on X11. On Wayland, the service from [access before sign-in](desktop.md#access-before-sign-in-on-linux) holds back the keyboard and mouse, and Mutter (GNOME) or wlr-gamma-control (Sway and others) darkens the displays. KDE Plasma on Wayland offers the block only. See [Privacy mode](desktop.md#privacy-mode).
- **Linux audio** supports playback, microphones and the sound of the host through PulseAudio or PipeWire (`libpulse.so.0`). The Flatpak uses network, IPC, Wayland or fallback X11, PulseAudio and graphics access. It has no blanket home directory or camera device access. Of your files it only reaches **Videos/FluxDesk**, where recordings go. File and camera availability depends on the sandbox and desktop portals.

Weave and Lossless use the CPU. Full can try hardware H.264 when supported by the graphics driver and FFmpeg build. Without a suitable encoder the processor makes VP9 through libvpx if this FFmpeg has it and the viewer shows it, and otherwise the stream falls back to Weave. AMD and Intel cards on Linux need a VAAPI driver. On a Mac, Motion uses VideoToolbox. Studio 4:4:4 needs an NVIDIA or Intel Quick Sync encoder and HDR hosting needs Windows or a Mac with Apple silicon. A Mac host sends Weave for Studio. A Mac viewer accepts HDR video from a Windows host and shows it in ordinary color. Lite avoids the direct FFmpeg dependency and uses raster rendering. Qt Multimedia can still use its own FFmpeg plugin.

## Build and check

Start at the repository root with CMake 3.24+, a C++20 compiler, Qt 6.6+, OpenSSL 3 and stable Rust 1.91+ with Cargo. Install Python 3.11+, Node.js and the OpenSSL CLI for the full test suite. Each packaging script runs local checks and writes to `dist/1.0.3`. Run `FluxDesk --check-runtime` from the package on a clean machine to verify Qt startup, TLS 1.3 and image codecs. Exit code zero is success. This check opens no session and does not test capture or devices.

### Windows

Use Visual Studio 2022 C++ developer PowerShell targeting x64 or ARM64, a Windows SDK with C++/WinRT and MSIX tools, Ninja, Qt 6.8.3 MSVC with Multimedia, JPEG and the OpenSSL plugin, and matching OpenSSL 3 and zlib headers and DLLs, for example from `vcpkg install openssl:x64-windows zlib:x64-windows`. Set `QT_DIR` to the kit. The default prefix for both is `C:\src\vcpkg\installed\<arch>-windows`. Both builds check that every packaged program and DLL is for that processor, and that each DLL it needs is in the package or part of Windows (`packaging/windows-imports.py`, which also runs on other systems). Media Foundation may only be loaded with its first use, because Windows N and Windows Server can lack it. Full uses a dated, SHA-256 checked FFmpeg build. After a change of that build, run `python packaging/ffmpeg-notices.py <its bin folder>`, which writes the licenses of the libraries inside it to `packaging/licenses/FFmpeg-libraries.txt`. The [Windows build instructions](desktop.md#build-from-source) include overrides, signing and update verification.

```powershell
powershell.exe -NoProfile -File packaging/windows.ps1 -VersionedArchive
powershell.exe -NoProfile -File packaging/setup.ps1
powershell.exe -NoProfile -File packaging/msix.ps1
powershell.exe -NoProfile -File packaging/windows.ps1 -Lite -VersionedArchive
powershell.exe -NoProfile -File packaging/setup.ps1 -Lite
powershell.exe -NoProfile -File packaging/msix.ps1 -Lite
python -B packaging/source-archives.py
python -B packaging/verify-release.py
```

**Installer.** `packaging/setup.ps1` packs the files of the portable package into `FluxDesk-Setup-win64.exe` and its ARM64 and Lite variants, with [Inno Setup](https://jrsoftware.org/isinfo.php) 6.6 or newer. It installs for one person without an administrator, so the app can still update itself. Unsigned, it makes Windows warn first: **More info → Run anyway**. PCs with Smart App Control or a company policy can block it. `/VERYSILENT` installs without a window. Its options are [Inno Setup's](https://jrsoftware.org/ishelp/index.php?topic=setupcmdline). `packaging/setup-check.ps1` installs, repeats and removes it for real, so use it only on a PC you can throw away. The workflow **Try the Windows installer** does that with the packages of a published release.

**MSIX.** Windows never installs an MSIX without a signature that the PC trusts. It leaves **Install** greyed out and offers no way past it. So releases don't contain the unsigned MSIX. The workflow still builds it, ready for the Microsoft Store, which signs a package itself, or for a certificate.

**Signing and antivirus software.** Antivirus software for companies often blocks files that nobody has signed and few people have, whatever they do. Every FluxDesk file names its maker, product and version and is built with control flow guard, but only a signature removes that reason. Set the environment variable `FLUX_SIGN_COMMAND` before the build to a command that signs the file given as its last argument, with `;` between the parts, for example `signtool;sign;/fd;SHA256;/tr;http://timestamp.digicert.com;/td;SHA256;/n;Your Name`. Azure Artifact Signing works the same way with its library for `signtool`. The files are signed as they are linked, because FluxDesk.exe holds the SHA-256 of its two helpers and refuses changed ones, so never sign them afterwards. If software still reports a file, its administrator can allow it by its SHA-256 from `SHA256SUMS.txt`, and the vendor can correct a false detection. Do not switch the protection off for it.

The verifier covers the Windows packages, source and Teams server archives for the active architecture. ARM64 output goes in the `arm64` subfolder. The unsigned MSIX is for validation and does not install by itself. Use the extracted ZIP for development.

### macOS

Install Xcode command line tools, Homebrew and Rust. Use a Qt kit with the OpenSSL TLS plugin and Multimedia. Set `QT_DIR` and `OPENSSL_ROOT_DIR` for installations outside Homebrew. Run on each architecture.

```sh
brew install cmake qt openssl@3 ffmpeg
bash packaging/mac.sh
bash packaging/mac.sh --lite
```

The script checks Mach-O architecture and dependencies, bundles libraries, signs ad hoc and verifies the app. With an authorized Developer ID Application identity in `FLUX_MAC_IDENTITY` it signs with that instead. The **Desktop packages** workflow signs and notarizes the project's Mac packages this way, see [below](#sign-the-mac-packages-on-github). Setting `FLUX_NOTARY_PROFILE` to a configured keychain profile explicitly submits the app to Apple, staples the ticket and checks Gatekeeper. Only a successful notarization produces a `-notarized.zip`. macOS blocks an ad hoc signed app that came from a download until someone removes the quarantine attribute, for example with `xattr -dr com.apple.quarantine FluxDesk.app`.

#### macOS camera extension

The app bundle contains `Contents/Library/SystemExtensions/local.fluxdesk.desktop.camera.systemextension`, a camera extension that adds [FluxDesk Camera](desktop.md#use-your-camera-and-microphone-on-the-other-computer) for other programs. Its source is `packaging/camera/extension.mm`. macOS starts it only from an app in `/Applications` that is signed with a Developer ID and carries a provisioning profile with the System Extension capability for the app's bundle ID. Give `packaging/mac.sh` the identity in `FLUX_MAC_IDENTITY` and the profile's path in `FLUX_MAC_PROFILE`. The script signs the extension for the team's app group. If the team isn't in parentheses in the identity's name, set `FLUX_MAC_TEAM`. Without a profile everything else works, and **Settings → Camera** says that this copy is not signed for it.

For development, a Mac with System Integrity Protection turned off accepts it from any folder after `systemextensionsctl developer on`. `systemextensionsctl list` shows its state. `FluxWebcamCheck -platform offscreen --real` shows a moving test picture on the camera of any system for half a minute.

#### macOS microphone driver and login window

The app bundle contains `Contents/PlugIns/FluxDeskMicrophone.driver`, a Core Audio driver that adds the [FluxDesk Microphone](desktop.md#share-a-microphone) input. Its source is `packaging/microphone/driver.c`. Core Audio loads it only from a folder administrators control:

```sh
sudo ditto /Applications/FluxDesk.app/Contents/PlugIns/FluxDeskMicrophone.driver /Library/Audio/Plug-Ins/HAL/FluxDeskMicrophone.driver
sudo killall -9 coreaudiod   # macOS starts Core Audio again with the driver
```

Remove it with `sudo rm -rf /Library/Audio/Plug-Ins/HAL/FluxDeskMicrophone.driver` and the same restart of Core Audio. `FLUX_MIC_DRIVER=1 build-mac-arm64-lite/FluxMicDriverCheck --installed io.github.fluxdeskk.FluxDesk.microphone` plays a tone into the installed feed and checks that the microphone records it. Terminal may ask for microphone permission. A branded build names the driver and its devices after the brand.

[Access at the login window](desktop.md#access-at-the-login-window-on-a-mac) is set up from the app, which asks for an administrator. The same steps work from Terminal, with the app in `/Applications`:

```sh
/Applications/FluxDesk.app/Contents/MacOS/FluxDesk --login-window-request        # as yourself: writes the request
sudo /Applications/FluxDesk.app/Contents/MacOS/FluxDesk --login-window-setup "$HOME/Library/Application Support/io.github.fluxdeskk.FluxDesk/LoginWindow/request.json"
sudo /Applications/FluxDesk.app/Contents/MacOS/FluxDesk --login-window-remove     # turns it off
```

`--login-window-request` prints the path of the request it wrote and uses the default picture settings, where the app uses those of its Share page. The Lite edition keeps its files in folders named `io.github.fluxdeskk.FluxDeskLite`. The setup refuses an app that loads libraries from outside its bundle, such as one from a build folder, because root runs the copy.

Full links the FFmpeg in `FFMPEG_ROOT`, by default Homebrew's, and the script bundles it with every library it needs. Homebrew's FFmpeg is a GPL build with x264, x265 and other codecs. Its bottles target the macOS that installed them, and the app's minimum macOS rises to match. On the macOS 26 test Mac that was macOS 26. For older systems or an LGPL package, build FFmpeg for the target and set `FFMPEG_ROOT`. Qt Multimedia brings its own FFmpeg as well.

The script packages the architecture it runs on. To build for Intel on Apple silicon, use a universal Qt kit, add the Rust target and build OpenSSL 3 for x86_64. A Full build also needs an x86_64 FFmpeg. The tests need an Intel Mac or Rosetta.

```sh
rustup target add x86_64-apple-darwin
cmake -S . -B build-mac-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLUX_LITE=ON \
  -DCMAKE_OSX_ARCHITECTURES=x86_64 -DFLUX_RUST_TARGET=x86_64-apple-darwin \
  -DCMAKE_PREFIX_PATH="$QT_DIR" -DOPENSSL_ROOT_DIR=/path/to/openssl-x86_64
cmake --build build-mac-x64
```

### Native Linux

Example build dependencies for Ubuntu 26.04 with a current Rust toolchain installed separately if needed.

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config rustc cargo python3 nodejs openssl \
  libssl-dev qt6-base-dev libqt6opengl6-dev qt6-multimedia-dev qt6-pdf-dev qt6-qpa-plugins qt6-wayland \
  libxrandr-dev libxtst-dev libpipewire-0.3-dev libavcodec-dev libavformat-dev libavutil-dev libswscale-dev
bash packaging/linux.sh
bash packaging/linux.sh --lite
```

Unpack the matching tarball and run `./FluxDesk` from its directory. To install the desktop entry and icon into a system prefix, use `cmake --install build-linux-full --prefix /usr/local` with appropriate permissions. Pick one edition per prefix. On headless builders install `xvfb` and `xauth` and prefix each build command with `xvfb-run -a`. For systems without PipeWire 0.3.49+, configure CMake with `-DFLUX_WAYLAND=OFF` to restrict hosting to X11.

### Flatpak for direct distribution

Install Flatpak, Cargo, AppStream with its compose subcommand and desktop-file-utils on the builder. The SDK includes the build tools. The Qt BaseApp supplies Qt PDF. Cargo vendors the locked crates before the offline SDK build.

```sh
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.kde.Platform//6.11 org.kde.Sdk//6.11 \
  org.freedesktop.Sdk.Extension.rust-stable//25.08 io.qt.qtwebengine.BaseApp//6.11
bash packaging/flatpak.sh
cd dist/1.0.3
sha256sum -c "FluxDesk-1.0.3-linux-$(flatpak --default-arch).flatpak.sha256"
flatpak install --user "./FluxDesk-1.0.3-linux-$(flatpak --default-arch).flatpak"
flatpak run io.github.fluxdeskk.FluxDesk --check-runtime
flatpak run io.github.fluxdeskk.FluxDesk
```

Recipients need Flatpak and access to the runtime. A single-file bundle does not provide an update service. The build also creates `flatpak-repo`. Set `FLUX_FLATPAK_KEY` to an authorized GPG signing key ID for a signed repository. The **Desktop packages** workflow signs the project's bundles with the [release key](#sign-the-linux-packages-and-the-checksums). Verify signatures using independently distributed public keys before advertising a repository. Building locally does not upload anything.

### Installers

The installers contain what the portable packages contain. The **Desktop packages** workflow installs, upgrades and removes them on the test machines of GitHub. They have not been tried on the computers of people yet.

**Windows (MSI)**, x64 and ARM64, Full and Lite, for everyone on the computer:

```powershell
dotnet tool install --global wix --version 5.0.2
powershell.exe -NoProfile -File packaging/msi.ps1          # after windows.ps1, and -Lite for Lite
msiexec /i FluxDesk-win64.msi /qn DESKTOPICON=1 OPENATSIGNIN=1 SETUPFILE="C:\Program Files\Deploy\setup.json"
msiexec /x FluxDesk-win64.msi /qn
```

It goes to `Program Files`, adds a Start menu entry and opens `flux://` links. `DESKTOPICON=1` adds an icon to everyone's desktop, `OPENATSIGNIN=1` opens FluxDesk in the background for everyone who signs in, and `SETUPFILE` names a [setup file](#silent-setup). An upgrade keeps the first two, ends FluxDesk and opens it again for whoever had it open. An access before sign-in that belongs to the whole computer is brought up to date with it. If someone set it up for themselves, its service stays with the version before until they choose **Finish update**. Whoever turns **Open when I sign in** off is left alone. Removing it also removes the service before sign-in, the approval for virtual screens, the camera and what a setup left for the whole computer. Settings of the people stay. The folder can't be chosen, because the system runs programs from there. A setup file counts only while FluxDesk is being installed or upgraded, not in a repair, which anyone may ask for. If Full and Lite are both installed, links open in the one that was installed last. When one of them is removed, the other keeps the drivers and the camera, and its own service, and takes over the links the next time it opens.

**deb and rpm**, x86_64 and aarch64, Full and Lite. Full and Lite can't be installed together:

```sh
bash packaging/linux.sh && bash packaging/linux-packages.sh deb    # or rpm, and --lite for both
sudo apt install ./FluxDesk-1.0.3-full-linux-x86_64.deb
sudo dnf install ./FluxDesk-1.0.3-full-linux-x86_64.rpm
```

A package uses the Qt and FFmpeg of the system, so it fits the distribution it was built on and newer versions of it. The release packages are for **Ubuntu 26.04** and for **Fedora 44 and later**. For Debian, Mint, openSUSE and others, use the AppImage or the Flatpak, or build the package there. They ask nothing, start no service and add no package source. Removing one ends access before sign-in and removes its keys. An upgrade starts its service again.

**AppImage**, x86_64 and aarch64, with its own Qt. Built on Ubuntu 24.04, it starts on a desktop where glibc is 2.39 or newer and PipeWire is installed, such as Ubuntu 24.04, Debian 13 and Fedora 40:

```sh
export QT_DIR=~/Qt/6.8.3/gcc_64 CMAKE_PREFIX_PATH=~/Qt/6.8.3/gcc_64
bash packaging/linux.sh && bash packaging/appimage.sh              # needs patchelf
chmod +x FluxDesk-1.0.3-linux-x86_64.AppImage && ./FluxDesk-1.0.3-linux-x86_64.AppImage
```

It opens at sign-in from where the file is, and updates that file. `flux://` links open in it once a tool such as Gear Lever or AppImageLauncher added it to the menu. Access before sign-in takes an installed copy.

**Licenses.** The AppImage takes libraries from Ubuntu along and the Mac app from Homebrew, in the Full edition also an FFmpeg with x264 and x265, which is under the GPL. The builds collect the license and the source of each in `licenses/Libraries.txt` and `licenses/libraries/`, and stop at a library that has none. To look into a finished package, unpack it and run `python3 packaging/notices.py LICENSES LIBRARIES` with these two folders. An AppImage can therefore only be built on Ubuntu or Debian.

**Signing.** `FLUX_SIGN_COMMAND` signs the MSI like the programs, see [Windows](#windows). Never sign the programs again afterwards: `FluxDesk.exe` starts its helpers only while their hashes are those it was built with. `FLUX_GPG_KEY` names a GPG key that signs an rpm inside and writes a `.asc` file beside a deb and an AppImage.

### Silent setup

`FluxDesk --silent-setup FILE` sets up a computer from one JSON file, without a question. `format` is required, everything else is optional:

```json
{
  "format": 1,
  "person": "alice",
  "password": "three words together",
  "unattended": true,
  "settings": {
    "mode": "weave", "resolution": 0, "fps": 60, "mbps": 80,
    "internet": true, "resumeSeconds": 120, "tailscaleComputers": true, "networkComputers": true,
    "openAtSignIn": true, "keepAwake": true, "checkForUpdates": true,
    "statistics": false, "language": "", "teamOrigin": "https://desk.example.com",
    "viewersChoosePicture": true, "addresses": {"only": ["192.168.1.0/24", "100.64.0.0/10"]}
  },
  "relays": {
    "use": "own",
    "list": [{"url": "https://relay.example.com", "token": "secret"}],
    "proxy": {"kind": "socks5", "host": "proxy.example.com", "port": 1080}
  }
}
```

- `password` is the permanent password, or `null` to remove it. `unattended` sets up access before sign-in, or turns it off.
- `mode` is `motion`, `studio`, `lossless` or `weave`. `fps` is 30, 60, 90 or 120. `mbps` goes from 5 to 500. `resolution` is 0 for the size of the screen, or 540, 720, 1080, 1440 or 2160.
- `addresses` says from which addresses others may connect: `"everyone"`, or an object with a list of addresses and networks as `only` or as `except`. `viewersChoosePicture` is **Viewers may choose the picture**.
- `internet` is **Connect over the internet**. `relays` names the relays for it: `use` is `own` with a `list`, `public` for the public test relays, or `ask` to let the person choose. `proxy` has the `kind` `none`, `system`, `http` or `socks5`, and may have a `user` and a `password`. For everyone at a computer, they can be read by everyone there.
- Everything is checked first. If one value is wrong or unknown, nothing changes, and the text names it.
- What `relays` leaves out stays as it is, such as the list or the proxy.
- The file holds the password, so let only administrators read it, and delete it afterwards.
- As the system or as root, FluxDesk takes a setup file only from where others can't change it. On Windows, folders directly under `C:\` are open to everyone by default, so use one under `Program Files`. The same goes for the folder of FluxDesk itself.

**Windows**, as the system, which is how the installer and deployment tools run. It is then for the whole computer, so leave `person` out. The settings are for everyone who has not chosen their own. The password belongs to the computer and lets in whoever has it, at the sign-in screen and to the desktop of anyone who is signed in. They see who connects. Nobody has to sign in first:

```powershell
msiexec /i FluxDesk-win64.msi /qn SETUPFILE="C:\Program Files\Deploy\setup.json"
& "$env:ProgramFiles\FluxDesk\FluxDesk.exe" --silent-setup "$env:ProgramFiles\Deploy\setup.json" | Out-String   # later, in a task that runs as SYSTEM
```

In your own account, in a terminal opened with **Run as administrator**, the same command is for you alone.

**Linux**, as root, for the person named in the file. With `sudo` and without `person`, it is for whoever typed that. Others can't be seen while they are signed in, as in the app:

```sh
sudo apt install -y ./FluxDesk-1.0.3-full-linux-x86_64.deb
sudo FluxDesk --silent-setup setup.json
```

**macOS**, also as root and for a person. Only they can allow Screen Recording and Accessibility, in System Settings or through the profile of a device management:

```sh
sudo /Applications/FluxDesk.app/Contents/MacOS/FluxDesk --silent-setup setup.json
```

For more commands and the end codes, see [Set it up with commands](desktop.md#set-it-up-with-commands).

### iOS and Android viewer

Releases have an APK for Android since 1.0.3. An iOS release is deferred, and the steps below keep that app building.

The phone app joins invitations, opens saved computers with one tap and signs in to Teams to visit the computers and invitations there. A lost session comes back by itself. In a session it has the [touch controls](desktop.md#touch-screens), the clipboard both ways, files, messages and the microphone. On Android it can also [share the phone itself](desktop.md#share-an-android-phone), which iOS does not allow. Not in it: SSH, VNC and RDP, marks and the whiteboard, recording, camera, printing, USB devices, shared folders and running a team. CMake builds only this app for iOS and Android, from `mobile/` and the shared sources. On a Mac, `-DFLUX_MOBILE=ON` builds the same app for testing. CTest then runs `mobile-session`, `mobile-home`, `mobile-return` and `mobile-video` against a host in the same process, `mobile-computers-list`, `-devices`, `-typed`, `-nearby`, `-waking` and `-visit` for the list of computers with other devices and computers in the same process, and `mobile-hosting-input`, `-page` and `-visits` for a phone that is shared, with a made-up phone. `FluxMobileCheck -platform offscreen --shots <folder>` saves a picture of every screen, and `FluxPhoneListCheck` does the same for the list and its pages.

Phone SDKs have no OpenSSL, so build OpenSSL 3 for each target and pass its prefix as `FLUX_OPENSSL_ROOT`. It needs `include/` and `lib/libcrypto.a`. The transport becomes a static library. Qt's prebuilt iOS kit has arm64 for devices and x86_64 for the simulator, so the simulator app is x86_64. On Apple silicon it needs Rosetta. Qt for iOS has no TLS 1.3, so the app cannot open an invitation for one network address. Automatic and Same network only invitations use the transport's own encryption and work.

```sh
rustup target add aarch64-apple-ios x86_64-apple-ios
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
# OpenSSL 3 sources: Configure ios64-xcrun (device) or iossimulator-x86_64-xcrun (simulator),
# with no-shared no-tests no-apps -mios-version-min=16.0 --prefix=<prefix>, then make build_libs install_dev.
"$QT_IOS/bin/qt-cmake" -S . -B build-ios-device -G Xcode -DQT_HOST_PATH="$QT_DIR" \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 -DFLUX_OPENSSL_ROOT=/path/to/openssl-ios-device \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build build-ios-device --config Release --target FluxDeskMobile
"$QT_IOS/bin/qt-cmake" -S . -B build-ios-sim -G Xcode -DQT_HOST_PATH="$QT_DIR" \
  -DCMAKE_OSX_SYSROOT=iphonesimulator -DCMAKE_OSX_ARCHITECTURES=x86_64 -DFLUX_OPENSSL_ROOT=/path/to/openssl-ios-simulator \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build build-ios-sim --config Release --target FluxDeskMobile
```

`QT_IOS` is the Qt 6.8 kit for iOS and `QT_DIR` the matching macOS kit. The apps land in `Release-iphoneos` and `Release-iphonesimulator` in each build directory, unsigned. To install on a device, leave out the signing option and set your team with `-DCMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM=<id>`. `mobile/Info.plist` explains the use of the local network, microphone and camera, and registers `flux://` links. The app asks for the microphone the first time you send it. Finding computers, waking them, and finding a code without the internet call everyone on the network. Apple allows that only with the entitlement `com.apple.developer.networking.multicast`, which it gives on request, so on an iPhone these find nobody until the app has it. That is from Apple's documentation and was not tried.

For Android, install the Android SDK, an NDK (tested with r29), JDK 17, the Qt 6.8 kit for the Android ABI and the matching Qt for your computer. One script does the rest: OpenSSL from its checked source, the app, the APK, its signature and a check of what is inside.

```sh
export ANDROID_SDK_ROOT=/path/to/sdk ANDROID_NDK_ROOT=/path/to/sdk/ndk/29.0.14206865 JAVA_HOME=/path/to/jdk-17
export QT_ANDROID=/path/to/Qt/6.8.3/android_arm64_v8a QT_DIR=/path/to/Qt/6.8.3/macos
bash packaging/android.sh arm64-v8a
```

The APK lands in `dist/<version>`. Android installs only signed apps and updates only with the same key. Without a key of yours the script uses the debug key of the computer, and the name ends in `-debugkey`. For a key of yours set `FLUX_ANDROID_KEYSTORE`, `FLUX_ANDROID_KEY_ALIAS` and `FLUX_ANDROID_KEYSTORE_PASSWORD`. Keep that key: without it nobody can update an installed app.

On GitHub, run the workflow **Android app**. The APK is under Artifacts of the run. For a new release, run it with `-f collect=true` and give its number to **Collect a release** together with the other runs. It signs with the secrets `ANDROID_KEYSTORE_BASE64`, `ANDROID_KEY_ALIAS` and `ANDROID_KEYSTORE_PASSWORD`. Without them a release stops, and any other run signs with a new key each time. To install, see [the Android app](desktop.md#the-android-app).

Video uses the phone's H.264 decoder (MediaCodec) and OpenGL ES 3, and sound its Opus decoder. Phones cannot decode the full color of Studio, so a current host sends Motion instead. An earlier host in Studio mode needs Motion or Weave chosen there. Lite hosts send Weave, which the phone decodes on its processor. `mobile/android/AndroidManifest.xml` asks for network access, the microphone, and to keep Wi-Fi awake during a session, and opens `flux://` links. Use one build directory per ABI.

For sharing the phone the manifest adds a foreground service of the type `mediaProjection`, notifications, and an accessibility service that is off until its owner turns it on in Android's settings. `Sharing.java` holds the notification and the one projection that Android allows for each answer, `Question.java` asks for it, and `Control.java` carries out taps and keys. Android draws the picture into an `AImageReader`, so no picture passes through Java. The logic is in `mobile/hosting*.cpp` behind the interface `HostPhone`, which is why it runs on a Mac without a phone. The app stays active behind other apps (`android.app.background_running`), because a shared phone has to answer there. A store would ask why the app uses accessibility and the projection. The text for it is in `res/values/about.xml`.

#### Try a shared phone

`FluxPhoneTry` is the other side for a phone or an emulator, without a window. Build it on a Mac with `-DFLUX_MOBILE=ON` and `cmake --build <folder> --target FluxPhoneTry`. It connects with the code, does what the lines on its input say, such as `tap .5 .3`, `wheel .5 .5 -3`, `text hello` or `shot name`, and saves pictures, the sound and the H.264 stream to a folder. With `--who b` it is another device, so several can visit at the same time. The list is at the top of `tests/phonetry.cpp`.

On a real phone, go through this list, because the emulator cannot answer it:

1. The switch under Accessibility after **Allow restricted settings**, with an APK from a browser.
2. The hardware encoder: the performance panel of a Full viewer names it, and text is sharp a moment after scrolling. If it fails, Weave takes over and the log says why.
3. Turning the phone, and folding and unfolding one, during a session.
4. Locking a phone with a PIN on Android 15 and 16, and the sign in the status bar: the sharing ends, and the page says so.
5. An hour of use on battery: heat, and whether the maker's battery saver ends the sharing.
6. A change from Wi-Fi to mobile data during a visit. It should go on within two minutes.
7. One device drags (`drag .5 .8 .5 .5 20000`) or floods the phone (`flood .5 .5 20`) while another one comes with a code. FluxDesk asks Android to end everything a visitor does before it shows the question, so the question has to appear within a second and stay unanswered. If a maker's Android does not say that it did, the newcomer is turned away after ten seconds, and the page says why.
8. The performance panel while the screen rests, at the full size and at a smaller one: after a second hardly any data is sent. Encoders that hold a picture back behave differently from the one in the emulator.
9. An invitation link in a messenger, with FluxDesk closed, in the background and in a session. It has to connect, except that a session that runs goes on.
10. FluxDesk after a night in the background, from its icon and out of the recent apps. Android usually ended it by then, and it has to start as always.

In an emulator, `adb emu redir add udp:PORT:PORT` lets the computer reach the ports that the app has open (`/proc/net/udp`), and `--at 127.0.0.1` leads `FluxPhoneTry` there. Reading the screen with `uiautomator` turns accessibility services off for that time, and with them control: whoever is in loses it, and a code that is out no longer gives it. `adb emu screenrecord screenshot FOLDER` shows the screen as its owner sees it, also pages that are black for others. With `adb shell setprop log.tag.InputDispatcherInjection DEBUG` and the same for `InputDispatcherInboundEvent`, `adb logcat -s InputDispatcher` lists every touch and key that reaches the phone.

### Branded clients

A brand file builds a renamed client with its own name, application ID, settings, accent color and icon, and optionally a preset or required Teams server and its own relays. A modified version you give to others needs its own name, logo and application ID under [TRADEMARKS.md](../TRADEMARKS.md). The client still says that it is based on FluxDesk and keeps the AGPL notice.

```json
{
  "name": "Example Remote",
  "id": "com.example.Remote",
  "organization": "Example Ltd",
  "accent": "#0a7d5a",
  "icon": "remote.png",
  "workspace": "https://teams.example.com",
  "lockWorkspace": true,
  "relays": ["https://relay.example.com"],
  "publisher": "CN=Example Ltd, O=Example Ltd, C=CH",
  "publisherName": "Example Ltd",
  "msixName": "Example.Remote",
  "fileName": "ExampleRemote"
}
```

Check the file with `python3 -I packaging/brand.py brand.json`. Then pass `-DFLUX_BRAND_FILE=/absolute/path/brand.json` to CMake in a new build directory, or set the `FLUX_BRAND_FILE` environment variable before a packaging script configures one. Only `name`, `id` and `organization` are required.

| Platform | What the brand file sets |
| --- | --- |
| All | The window and settings names, the accent color, the icon inside the app, and the Teams server and relays if given. |
| macOS | `ExampleRemote.app` with `Contents/MacOS/ExampleRemote` from `fileName`, `CFBundleIdentifier` from `id`, `CFBundleName` and `CFBundleDisplayName` from `name`, the `flux://` handler name and `AppIcon.icns`. FluxDesk's own builds keep `local.fluxdesk.desktop`. |
| Windows | `ExampleRemote.exe` with the brand's product, description and company names and icon. The unattended access service starts that program. `packaging/msix.ps1` reads the package name, publisher and display names from the build directory and packs the brand's tiles. `-Publisher`, `-DisplayName` and `-PublisherName` still override them. The MSIX application ID is `fileName` without dashes. |
| Linux | `cmake --install` puts the program in `bin/ExampleRemote` and its files in `lib/exampleremote`, `share/doc/exampleremote` and `share/exampleremote`. It adds `<id>.desktop`, `<id>.metainfo.xml` and PNG icons in `share/icons/hicolor`. The metainfo is FluxDesk's under the brand's names, says the client is based on FluxDesk and leaves out FluxDesk's links, screenshots and logo. |

- `id` is reverse DNS with at least three parts of letters and digits, such as `com.example.Remote`. Flatpak allows dashes only in the last part. It must differ from FluxDesk's IDs.
- `fileName` names the program, the macOS bundle, the Linux folders and the release archives. It defaults to `name` without spaces and symbols and takes 1 to 40 letters, digits and dashes, starting with a letter. It may not start with `Flux`, the prefix of FluxDesk's helper programs.
- `msixName` defaults to `id`. It takes 3 to 46 letters, digits, dots and dashes, so the Lite package can add `Lite`. Set it when `id` is longer.
- `publisher` must equal the subject of the certificate that signs the MSIX, for example `CN=Example Ltd, O=Example Ltd, C=CH`. It defaults to `CN=` and the organization. Quotes, escapes and the characters `,+="<>#;\$@` inside a value are refused.
- `icon` is a square PNG of 64 to 1024 pixels and at most 1 MiB, without interlacing. Use 1024 pixels. A smaller icon is scaled up for the large sizes and looks soft. The build writes every size with the Python standard library, and `.icns` with `iconutil` where it exists.
- Without an icon, the app shows its initial on the accent color and the system shows a generic icon. No FluxDesk logo is used.

Use a new build directory for each brand. `packaging/mac.sh`, `linux.sh`, `windows.ps1` and `msix.ps1` read `brand/program` in the build directory and name the bundle, folders and archives after it, such as `ExampleRemote-1.0.3-mac-arm64-local.zip` and `ExampleRemote-Lite-win64.zip`. With `FLUX_BRAND_FILE` set, `packaging/flatpak.sh` builds the brand's ID and command into `ExampleRemote-<version>-linux-<arch>.flatpak`. It needs an icon next to the brand file, and `--dry-run` prints the names without building. The license, NOTICE and TRADEMARKS.md files and FluxDesk's copyright line stay in every package. The Windows service title, firewall rule group and virtual device names still say FluxDesk. Sign with your own certificates. A branded macOS app was built and run. The Windows and Linux packaging of a branded client was checked only as generated files and has not run on Windows or Linux yet. The resource script was checked with a compatible resource compiler only.

### Optional built-in RDP client

The release packages leave out the [built-in RDP client](desktop.md#built-in-rdp-client). To include it, install FreeRDP 3.14 or newer and configure with `-DFLUX_FREERDP=ON`, with the FreeRDP prefix in `CMAKE_PREFIX_PATH`. CMake also looks in `build-tools/freerdp`. FreeRDP is Apache 2.0 licensed and needs OpenSSL 3. Only `packaging/mac.sh --rdp` sets the option. A package that contains the client must include `licenses/FreeRDP.txt`.

This minimal FreeRDP build was used for testing. The server and sample settings only build the test server.

```sh
cmake -S freerdp-3.35.0 -B freerdp-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/build-tools/freerdp" -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)" \
  -DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=ON -DWITH_INTERNAL_MD4=ON -DWITH_INTERNAL_RC4=ON -DWITH_VERBOSE_WINPR_ASSERT=OFF \
  -DWITH_CLIENT_COMMON=ON -DWITH_CLIENT=OFF -DWITH_SERVER=ON -DWITH_SAMPLE=ON -DWITH_SHADOW=OFF -DWITH_PROXY=OFF \
  -DWITH_PLATFORM_SERVER=OFF -DWITH_X11=OFF -DWITH_WAYLAND=OFF -DWITH_CUPS=OFF -DWITH_PCSC=OFF -DWITH_SMARTCARD_PCSC=OFF \
  -DWITH_SMARTCARD_EMULATE=OFF -DWITH_ALSA=OFF -DWITH_PULSE=OFF -DWITH_OSS=OFF -DWITH_SNDIO=OFF -DWITH_MACAUDIO=OFF \
  -DWITH_FFMPEG=OFF -DWITH_SWSCALE=OFF -DWITH_CAIRO=OFF -DWITH_OPENH264=OFF -DWITH_APPLE_VIDEOTOOLBOX=OFF -DWITH_JPEG=OFF \
  -DWITH_KRB5=OFF -DWITH_PKCS11=OFF -DWITH_AAD=OFF -DWITH_JSON_DISABLED=ON -DWITH_FUSE=OFF -DWITH_URIPARSER=OFF \
  -DWITH_WINPR_TOOLS=OFF -DWITH_MANPAGES=OFF -DWITH_CLIPRDR_FILE_APPLE=OFF -DCHANNEL_URBDRC=OFF -DCHANNEL_TSMF=OFF \
  -DCHANNEL_RDPECAM=OFF -DCHANNEL_SMARTCARD=OFF -DCHANNEL_PRINTER=OFF -DCHANNEL_SERIAL=OFF -DCHANNEL_PARALLEL=OFF \
  -DCHANNEL_DRIVE=OFF -DCHANNEL_TELEMETRY=OFF -DCHANNEL_RDPEWA=OFF -DCHANNEL_CLIPRDR_CLIENT=ON -DCHANNEL_AUDIN_CLIENT=OFF \
  -DCHANNEL_AINPUT_CLIENT=OFF -DCHANNEL_ECHO_CLIENT=OFF -DCHANNEL_ENCOMSP_CLIENT=OFF -DCHANNEL_LOCATION_CLIENT=OFF \
  -DCHANNEL_RAIL_CLIENT=OFF -DCHANNEL_RDPECI_CLIENT=OFF -DCHANNEL_RDPEI_CLIENT=OFF -DCHANNEL_RDPEMSC_CLIENT=OFF \
  -DCHANNEL_REMDESK_CLIENT=OFF -DCHANNEL_GEOMETRY_CLIENT=OFF -DCHANNEL_VIDEO_CLIENT=OFF
cmake --build freerdp-build && cmake --install freerdp-build
```

The client uses the display control, graphics pipeline and dynamic channels. Like other FreeRDP clients it also loads the device channel without devices and a sound channel that plays nothing, and it tells the computer not to send sound. It turns every other kind of redirection off at run time, so a full FreeRDP from a Linux distribution also works. Network Level Authentication needs MD4 and RC4. OpenSSL 3 keeps them in its legacy provider, which packages do not ship, so build FreeRDP with its own copies as above. The macOS build copies the three FreeRDP libraries into the app's `Frameworks` and the Windows build puts them beside **FluxDesk.exe**. On Linux the libraries come from the system or from the library path.

With the option, CTest adds `rdp-session`. It starts FreeRDP's `sfreerdp-server` with a generated certificate on a free port and connects over loopback. That server has no option to bind one address, so it listens on all network interfaces while the test runs. `rdp-client` runs in every build and checks key positions and certificate pins.

**macOS.** `bash packaging/mac.sh --rdp`, with or without `--lite`, builds with the option and adds `-rdp` to the archive name. `packaging/mac-bundle.py` gives the three FreeRDP libraries `@rpath` install names, points them at the bundled OpenSSL, removes rpaths that lead outside the app and stops if `licenses/FreeRDP.txt` is missing. After `--check-runtime` the script runs `rdp-session` again with `DYLD_LIBRARY_PATH` set to the app's `Frameworks`, so FreeRDP, OpenSSL and the transport load from the bundle. It needs `sfreerdp-server`, so build FreeRDP as above. CMake finds it in `build-tools/freerdp` or through the `CMAKE_PREFIX_PATH` environment variable, and `FLUX_BUILD_DIR` reuses an existing build folder. A full FreeRDP, such as Homebrew's, links more libraries, for example FFmpeg, and the bundle step copies each of them into the app. Check their licenses first.

**Windows.** vcpkg's `freerdp` port builds against OpenSSL with FreeRDP's own MD4 and RC4 turned off, so Network Level Authentication would need OpenSSL's legacy provider. Turn them on with an overlay triplet, and use `arm64-windows` on Arm:

```powershell
mkdir triplets
Copy-Item "$env:VCPKG_ROOT\triplets\x64-windows.cmake" triplets\
Add-Content triplets\x64-windows.cmake 'if(PORT STREQUAL "freerdp")', `
  '  list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS -DWITH_INTERNAL_MD4=ON -DWITH_INTERNAL_RC4=ON)', 'endif()'
vcpkg install freerdp:x64-windows --overlay-triplets=triplets
```

Then configure FluxDesk with `-DFLUX_FREERDP=ON` and `$env:VCPKG_ROOT\installed\x64-windows` in `CMAKE_PREFIX_PATH`. The build copies only the three FreeRDP DLLs beside **FluxDesk.exe**. List the other DLLs they need with `dumpbin /dependents`, such as vcpkg's zlib and cJSON, and copy those as well. `packaging/windows.ps1` does not set the option. This has not been built on Windows.

**Linux.** Install the distribution's FreeRDP 3 development files and check that `pkg-config --modversion freerdp3` reports 3.14 or newer: `freerdp3-dev` and `libwinpr3-dev` on Debian 13, Ubuntu 25.04 and newer, or `freerdp-devel` on Fedora. Debian 12 has only FreeRDP 2. Elsewhere build FreeRDP as above. Then configure with `-DFLUX_FREERDP=ON`. The distributions do not package the sample server, so CTest adds `rdp-session` only when `sfreerdp-server` is found. `packaging/linux.sh` does not set the option. The **Desktop packages** workflow has an `rdp` input for manual runs. It starts the separate `rdp-linux` job, which builds the lite edition on Ubuntu 26.04 with the distribution's FreeRDP and runs `rdp-client`. That job cannot fail the package jobs and has not run yet.

The release packages stay without the client for now. FreeRDP is a large C library that parses everything the remote computer sends, and its security fixes would have to reach every package quickly. The Windows build needs the triplet and extra DLLs above and has not been built, older Linux distributions lack FreeRDP 3.14, and a real session has been tested only on macOS.

## Run a relay of your own

A relay helps computers find each other over the internet, and carries the encrypted session where no direct way leads. FluxDesk uses the relays of [iroh](https://github.com/n0-computer/iroh). One small server is enough for many people: it needs a public address, a name such as `relay.example.org`, and the ports TCP 443 and 80 and UDP 7842 open. A session that stays on the relay uses its data twice, in and out.

Build the server program of the version that FluxDesk contains (see `iroh` in `net/Cargo.toml`), on the server or for it:

```sh
cargo install iroh-relay --version 1.7.0 --features server
```

Write `relay.toml`. The server gets its certificate from Let's Encrypt by itself:

```toml
enable_quic_addr_discovery = true
access.shared_token = ["a-long-random-token"]

[tls]
hostname = "relay.example.org"
cert_mode = "LetsEncrypt"
cert_dir = "/var/lib/iroh-relay"
contact = "admin@example.org"
prod_tls = true
```

Start it with `iroh-relay --config-path relay.toml`, as a system service so that it comes back after a restart. Without `access.shared_token`, anyone who knows the address can use the relay. Make a token with `openssl rand -hex 24`. It may contain letters, digits and `-._~+/=`.

In FluxDesk, add `relay.example.org` and the token under **Settings → Connection → Relays**, press **Test**, and import the exported list on the other computers. For many computers, use `FLUXDESK_RELAY_URL`, a [workspace profile](teams.md), a [branded client](#branded-clients) or a settings file.

These steps follow the documentation of iroh-relay 1.7.0. FluxDesk itself was tried against the public relays, not against a server set up this way.

## Starting a build

The **Desktop packages** workflow runs only when started manually. Branch pushes, tags and pull requests leave it idle.

- For a test build, open **Actions → Desktop packages → Run workflow** and choose a branch. Select one platform to retest it independently.
- For a release, run **Desktop packages** once with **all** platforms on the version tag, for example `gh workflow run packages.yml --ref v1.0.3`. The tag must match the version in `CMakeLists.txt`. A successful run collects the packages and checksums into a draft release.
- To build only what failed again, make the packages before the tag exists: `gh workflow run packages.yml -f platform=all -f release=true`, and after a correction the same with `platform=rpm` or another kind alone. The APK comes from `gh workflow run android.yml -f collect=true`. Once each kind has succeeded, push the tag and run **Collect a release** on it with the numbers of these runs: `gh workflow run release.yml --ref v1.0.3 -f runs="111 222"`. Its log lists the files that changed after each run. A change in the code of a package means building that package again.
- After you publish a release, run **Update from an earlier version**, which lets the packages of the version before update themselves on Windows and on a Mac.

### Sign the Mac packages on GitHub

The workflow signs and notarizes the Mac packages when the repository has these secrets under **Settings → Secrets and variables → Actions**. Without them, as in a fork, the apps get an ad hoc signature and their names end in `-local.zip`.

| Secret | Value |
| --- | --- |
| `MAC_CERT_P12` | The Developer ID Application certificate with its private key, exported as a `.p12` file and encoded with `base64` |
| `MAC_CERT_PASSWORD` | The password of that file |
| `APPLE_ID` | The Apple ID of the developer account |
| `APPLE_APP_PASSWORD` | An app-specific password of that Apple ID, from account.apple.com |
| `MAC_PROFILE` | Optional, for the [camera extension](#macos-camera-extension): a Developer ID provisioning profile for the bundle ID with the System Extension capability, made with the same certificate and encoded with `base64` |

### Sign the Linux packages and the checksums

With the secret `RELEASE_GPG_KEY`, a private GPG key in ASCII form without a passphrase, the workflow signs `SHA256SUMS.txt` of a release and both Flatpak bundles. The list names every package, so its signature in `SHA256SUMS.txt.asc` covers them all. The key must belong to `packaging/release-key.asc`, or the release stops. A fork replaces that file with its own public key. Without the secret nothing is signed.

Keep a copy of the private key and its revocation certificate outside GitHub. GitHub never shows a secret again.

### Check a download

This works for every package from 1.0.2 on, on any system with GnuPG. Download the package, `SHA256SUMS.txt` and `SHA256SUMS.txt.asc` from the same release into one folder, and `packaging/release-key.asc` from this repository. For the x86_64 Flatpak of 1.0.3:

```sh
gpg --import release-key.asc
gpg --verify SHA256SUMS.txt.asc SHA256SUMS.txt
grep ' FluxDesk-1.0.3-linux-x86_64.flatpak$' SHA256SUMS.txt | sha256sum -c
```

The second command must report a good signature from **FluxDesk Releases** with the fingerprint `6978 BBDA 54B3 FCB2 43CA  2094 75A3 E1B0 F186 1A2A`, the last one `OK`. GnuPG also warns that the key is not certified, as nobody you trust has signed it. On a Mac use `shasum -a 256 -c` instead of `sha256sum -c`.

`flatpak install --gpg-file=release-key.asc` checks a bundle by itself. Some versions of Flatpak, such as 1.12.7 and 1.16.6, crash at the end of it, after the check and the installation. An installation without that option is not affected.

## Usage and download numbers

**Active users.** Release builds can count users who agree. The [desktop guide](desktop.md#anonymous-usage-statistics) lists what is sent. The app reports to a relay on Cloudflare Workers, `packaging/stats-relay`, which passes the reports to [Aptabase](https://aptabase.com). Only the relay has the Aptabase key, as an encrypted secret. The key is in no app, build, log or source file, so there is nothing in the app to extract. Never commit it or give it to CMake.

Set up the relay once, with a free Cloudflare account:

```sh
cd packaging/stats-relay
npx wrangler login
npx wrangler deploy
npx wrangler secret put APTABASE_KEY   # paste the key when asked
```

`deploy` prints the address. Add `/report` to it and save it on GitHub under **Settings → Secrets and variables → Actions → Variables** as `FLUX_STATS_URL`, such as `https://fluxdesk-stats.example.workers.dev/report`. The **Desktop packages** workflow passes it only when it runs on a version tag, so test builds and forks don't report. Other builds have statistics only with `-DFLUX_STATS_URL=...` or the environment variable of that name. A build folder keeps the value from its first configuration. Renamed clients ignore it. `build-info.json` records it, as rebuilding the same Windows binaries needs it.

The address is public, so someone can still send made-up reports to it. The relay takes only the exact values the app sends and at most 20 reports a minute from one IP address, which limits this but can't prevent it. To change the key, run `npx wrangler secret put APTABASE_KEY` again. No new app release is needed.

Read the numbers from the events in Aptabase, not from its user count, which starts over each day:

| Question | Event to count |
| --- | --- |
| New computers | `first_run` |
| Computers with FluxDesk running in a month | `active_month` |
| People using it on a day | `active_day` |

Filter by system, version, or the properties `country`, `processor` and `edition`. Aptabase's own map shows the relay, not the users. The numbers only include people who agreed, and Full and Lite on one computer count separately. Debug builds appear under Aptabase's debug mode.

**Downloads.** `python3 packaging/downloads.py` shows how often each release was downloaded, by system. GitHub keeps only running totals, so the **Download counts** workflow adds them to `packaging/downloads.csv` once a week. Downloads aren't people: bots, repeated downloads and app updates are included.

## Updates from releases

The app offers the newest published GitHub release that is not a draft or prerelease. To give everyone an update:

1. Raise the version in `project(FluxDesk VERSION …)` in `CMakeLists.txt`. The app compares only versions, so a release with the same number reaches nobody.
2. Push the tag `v<version>` and run the **Desktop packages** workflow on it with **all**. It makes a draft release.
3. Check the draft, then publish it. Its text appears in the app under what is new.
4. In the website's repository, run `python src/build.py --release` and publish the pages. The Download page offers a new release by itself, but visitors without JavaScript and the guides need the build.

**Release format.** `packaging/release-packages.json` lists the packages of every release and their file names, for each system, processor and edition. The app and the website find a package only by its name. The workflow runs `packaging/release-check.py` and makes no draft when a package is missing, has another name or a wrong checksum. Before you publish files you put together by hand, run `python3 packaging/release-check.py <folder> --version <version>`.

The updater also needs the `SHA256SUMS.txt` that the workflow adds. It refuses a package without a matching checksum. The checksum comes from the same release, so it protects against damaged downloads, not against someone who can publish releases in the repository. Protect those accounts with two-factor authentication.

**macOS permissions.**  macOS ties Screen Recording and Accessibility to an app's signature. An ordinary ad hoc signature changes with every build. `packaging/mac.sh` therefore signs with the requirement that the bundle has FluxDesk's identifier, so later versions count as the same app. Another program on the same Mac could claim that identifier. A Developer ID signature closes that gap, and apps signed with one keep the permissions given to earlier ones. The app refuses an update that doesn't meet its own requirement. Keychain items stay tied to the exact build without a Developer ID, so each version hands the key of a managed computer to the next one during an update.

**Renamed clients** have no updates, because FluxDesk's releases would replace them. Pass `-DFLUX_UPDATE_REPO=owner/name` for your own repository with packages named after your `fileName`. An empty value builds any client without updates.

`-DFLUX_UPDATE_HOST=http://127.0.0.1:<port>` takes updates from a server of yours instead of GitHub, with GitHub's paths below `/api/<owner/name>` and `/web/<owner/name>`. Use it to try a whole update with real packages. Never publish such a build.

## Before public distribution

1. Include `LICENSE`, `NOTICE` and `TRADEMARKS.md` in every package, as the packaging scripts do. Confirm redistribution rights. Audit the shipped binaries and dependency notices, including Qt PDF, FFmpeg, OpenSSL, the Rust dependencies and any bundled Homebrew libraries.
2. Run the packaging workflow on all target runners, then verify installation, launch, updates and removal on clean machines at the stated OS minimums. Check both directions between different systems with a real display. Test consent, cancellation, revocation, input, audio, clipboard, file pickers, camera, printing, GPU fallback, multi-monitor setups and the Wayland portal.
3. The project's own Windows packages have no publisher's signature for now. The signed `SHA256SUMS.txt` covers all packages, so publish it and `SHA256SUMS.txt.asc` with them. A distributor who signs updates the metadata with the publisher's keys and verifies the signatures and notarization. Archive the exact source revision and dependency inputs. Publish only after release approval.
4. For a Flathub listing, review the [Flathub requirements](https://docs.flathub.org/docs/for-app-authors/requirements#generative-ai-policy). A human maintainer must independently write the manifest without AI assistance, disclose the affected parts and extent of generated material, and handle the submission and review. This repository's direct distribution script is for local Flatpak builds.

## Try access before sign-in on a PC

The workflow **Access before sign-in on Windows** (`.github/workflows/windows-access.yml`) installs the service on a Windows machine of GitHub, comes in as a saved device, with the permanent password and through a workspace, restarts the service during a visit, asks who else is signed in, sets the service up anew while a program of its old copy still runs, lets another account keep the service busy, and uses the account of an administrator. It cannot restart that machine or show its sign-in screen, so check this on a real PC before a release. It takes ten minutes and a second computer:

1. Install FluxDesk on the PC, set a permanent password under **Settings → Access → Connect by address**, and choose **Set up access before sign-in** under **Startup and sign-in**.
2. From the other computer, type the address of the PC, enter the password and look at the desktop.
3. Restart the PC from **Sessions** or its start menu, with the session open. Don't touch it. The session has to come back by itself at the sign-in screen.
4. Sign in through the session, with **Send Ctrl+Alt+Del** if the PC asks for it. The desktop has to appear, at the latest after a short reconnect, and copying a file has to work.
5. Lock the PC with Windows+L from the session, and unlock it again.
6. Change the password on the PC during the visit. The visit has to end, and the old password must no longer work.
7. Repeat steps 2 to 4 through a workspace, with **Teams → Unattended** and nobody signed in to it on the PC.

8. Update the service while something still runs from its folder. Set up access before sign-in with an older version, sign in, and close FluxDesk. Connect from the other computer, open **Shared code** in the small window that names the visitor, type something, end the visit and leave the text open. Then install the newer version for everyone. The service has to run again, the other computer has to come in again, and the open text has to stay. After closing the text and a restart, **Program Files** must hold no folder whose name begins with **FluxDesk Service old**. The workflow above tries the same with a program that stands still.

## Try the sessions of several people on a PC

This takes a PC with Windows Pro or Enterprise, two accounts on it with a password each, called Anna and Ben here, a second Windows PC with Remote Desktop, and FluxDesk on a third computer or on that second one. The workflow above lists the sessions of a machine of GitHub and asks the service for one that does not exist, and nothing more.

1. As Anna, set up access before sign-in for a saved device with mouse and keyboard, **without** **Allow the sessions of others who are signed in**. Connect from the device. **Sessions** must not show **Windows sessions**.
2. Turn the permission on, choose **Update access before sign-in** and connect again. With nobody else signed in there is still no **Windows sessions**.
3. Sign in as Ben from the second PC over Remote Desktop. Windows Pro has only one person on a screen at a time, so the PC itself goes to its sign-in screen, and the visit has to follow it there. That is enough for the next steps. On Windows Server, Anna can stay at the PC.
4. End the visit and connect again. FluxDesk has to ask whose screen to see. Choose Ben. The picture has to change to Ben's within about ten seconds, Ben has to see the window that says who is connected, and mouse, keyboard and **Send Ctrl+Alt+Del** have to work in Ben's session and not at the PC.
5. Turn on privacy mode there, and then block the keyboard and mouse. Ben has to be affected, Anna not. Look at what Ben sees in his Remote Desktop window, as nobody has yet.
6. Connect from another saved device without the permission. It has to hear that someone is connected.
7. Close Ben's Remote Desktop window without signing out. The PC has to go back to its own screen, and the visit has to come back there.
8. Switch the PC from Anna to Ben with **Switch user**, so that Anna is signed in and on no screen. In **Windows sessions**, choose Anna. The sign-in screen has to show, and Ben's programs have to be there after he signs in again. Anna's desktop must not appear before her password was typed.
9. In Ben's session over Remote Desktop, end the visit and wait two minutes. The next visit has to begin at the PC's own screen. Then take the permission away in FluxDesk on the PC during a visit there. The visit has to leave Ben's session at once.

## Try administrator access with a typed account on a PC

The same workflow does this without the prompt of Windows, as that is off on the machines of GitHub. On a PC it takes a standard account that someone is signed in with, an administrator's account with a password, and a viewer on another computer.

1. Install FluxDesk for everyone and sign in with the standard account. Share by code with mouse and keyboard, and open an elevated program beforehand, such as Task Manager with **Run as administrator**. The viewer's mouse must not reach it yet.
2. On the viewer, choose **Request administrator access…**, **I have it**, and type the administrator's account. The question on the PC has to name the account. Choose **Allow**. Windows has to ask with only **Yes** and **No**, in front of the other windows and not only as a blinking button in the taskbar. After **Yes** the mouse and keyboard have to reach the elevated program.
3. End it from the notice, and from the viewer. Input must stop reaching the elevated program.
4. Try a wrong password, a standard account, an account without a password, a locked account, and `DOMAIN\name` and `name@domain` on a PC in a domain. Look at each message, and at how the next try waits longer. Choose **No** in the prompt of Windows once.
5. Stop and disable the service **Secondary Logon** and try again. The message has to name it. Turn it back on.
6. Repeat step 2 with the portable package in the Downloads folder of the standard account. Windows may also ask whether this program is safe. Then set up privacy mode with the FluxDesk that is installed for everyone, which adds the Windows service. From now on that one must not bring up a prompt at all, and the portable one still has to.
7. Search the logs of both sides, `%LOCALAPPDATA%\FluxDesk` and the settings in the registry for the password and for the name of the account. Neither may be there.
8. Try the ordinary way as well, where someone types the password of the administrator into the prompt of Windows on the PC of a standard account.
