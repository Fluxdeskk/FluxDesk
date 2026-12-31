# The app for phones and tablets. It views and controls other computers, and an
# Android phone can also be shared itself (mobile/hosting*). It leaves out what
# a desktop needs to be a host, printing, helper processes and the Teams
# workspace. With -DFLUX_MOBILE=ON a Mac builds the same app for testing.
# Its sources are those of the desktop app. Keep `mobile_core` in step with
# `core` in CMakeLists.txt.
if(NOT IOS AND NOT ANDROID AND NOT APPLE)
  message(FATAL_ERROR "The mobile viewer builds for iOS and Android, and for testing on macOS.")
endif()
find_package(Qt6 6.6 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent)
if(APPLE AND NOT IOS AND TARGET WrapOpenGL::WrapOpenGL)
  # As in CMakeLists.txt: Qt 6.8 links AGL, which the macOS 26 SDK lacks.
  execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE flux_sdk OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(IS_ABSOLUTE "${CMAKE_OSX_SYSROOT}")
    set(flux_sdk "${CMAKE_OSX_SYSROOT}")
  endif()
  if(IS_DIRECTORY "${flux_sdk}" AND NOT EXISTS "${flux_sdk}/System/Library/Frameworks/AGL.framework")
    get_target_property(gl_links WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    list(FILTER gl_links EXCLUDE REGEX "AGL(\\.framework)?$")
    set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${gl_links}")
  endif()
endif()
add_compile_definitions(FLUX_LITE FLUX_MOBILE)
# Phone SDKs have no OpenSSL. Give the one built for this platform and architecture.
set(FLUX_OPENSSL_ROOT "" CACHE PATH "OpenSSL 3 for the phone platform, with include/ and lib/libcrypto.a")
if(ANDROID)
  # Qt loads the same libraries for TLS, so they go into the app under the
  # names it looks for. packaging/android/openssl.sh builds them.
  foreach(name ssl crypto)
    if(NOT EXISTS "${FLUX_OPENSSL_ROOT}/lib/lib${name}_3.so")
      message(FATAL_ERROR "Set FLUX_OPENSSL_ROOT to the result of packaging/android/openssl.sh for ${ANDROID_ABI}.")
    endif()
  endforeach()
  add_library(OpenSSL::Crypto SHARED IMPORTED)
  set_target_properties(OpenSSL::Crypto PROPERTIES IMPORTED_LOCATION "${FLUX_OPENSSL_ROOT}/lib/libcrypto_3.so"
                        INTERFACE_INCLUDE_DIRECTORIES "${FLUX_OPENSSL_ROOT}/include")
elseif(FLUX_OPENSSL_ROOT)
  add_library(OpenSSL::Crypto STATIC IMPORTED)
  set_target_properties(OpenSSL::Crypto PROPERTIES IMPORTED_LOCATION "${FLUX_OPENSSL_ROOT}/lib/libcrypto.a"
                        INTERFACE_INCLUDE_DIRECTORIES "${FLUX_OPENSSL_ROOT}/include")
else()
  find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
endif()
# Unbranded. A brand file only renames the desktop app so far.
set(FLUX_BRAND_NAME FluxDesk)
set(FLUX_BRAND_ID io.github.fluxdeskk.FluxDesk)
set(FLUX_BRAND_ORGANIZATION FluxDesk)
set(FLUX_BRAND_ACCENT "")
set(FLUX_BRAND_WORKSPACE "")
set(flux_branded false)
set(flux_brand_lock false)
set(flux_brand_icon "")
configure_file(src/brandinfo.h.in brand/brandinfo.h @ONLY)
include(packaging/stats.cmake)
include_directories(BEFORE "${CMAKE_CURRENT_BINARY_DIR}/brand")

# The transport as a static library. An iOS app may not carry a loose dylib.
set(FLUX_NET_DIR "${CMAKE_CURRENT_BINARY_DIR}/net" CACHE PATH "Rust target directory")
set(net_library "${FLUX_NET_DIR}/${FLUX_RUST_TARGET}/release/${CMAKE_STATIC_LIBRARY_PREFIX}fluxnet${CMAKE_STATIC_LIBRARY_SUFFIX}")
set(net_env)
if(IOS)
  # Xcode exports the phone's SDK, which Cargo's build scripts for this Mac cannot use.
  list(APPEND net_env --unset=SDKROOT "IPHONEOS_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()
foreach(name CARGO_HOME RUSTUP_HOME)
  if(DEFINED ENV{${name}})
    list(APPEND net_env "${name}=$ENV{${name}}")
  endif()
endforeach()
if(ANDROID)
  # The C parts of the TLS library build with the NDK's compiler for this ABI.
  string(REPLACE "-" "_" triple "${FLUX_RUST_TARGET}")
  list(APPEND net_env "CC_${triple}=${CMAKE_C_COMPILER}" "CFLAGS_${triple}=--target=${CMAKE_C_COMPILER_TARGET}"
       "AR_${triple}=${CMAKE_AR}")
  # Some crates also link a library of their own, with the same compiler.
  string(TOUPPER "${triple}" triple)
  list(APPEND net_env "CARGO_TARGET_${triple}_LINKER=${CMAKE_C_COMPILER}"
       "CARGO_TARGET_${triple}_RUSTFLAGS=-Clink-arg=--target=${CMAKE_C_COMPILER_TARGET}")
endif()
add_custom_command(OUTPUT "${net_library}"
  COMMAND "${CMAKE_COMMAND}" -E env ${net_env} "${CARGO_EXECUTABLE}" rustc --locked --release --target "${FLUX_RUST_TARGET}"
          --no-default-features --crate-type staticlib --manifest-path net/Cargo.toml --target-dir "${FLUX_NET_DIR}"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS net/Cargo.toml net/Cargo.lock net/src/lib.rs net/src/check.rs net/src/guard.rs net/src/circle.rs net/src/code.rs net/src/pilot.rs net/src/places.rs net/src/repair.rs net/src/routes.rs net/src/tide.rs net/src/warm.rs net/src/ways.rs net/src/emulate.rs
  VERBATIM)
add_custom_target(fluxnet DEPENDS "${net_library}")
if(APPLE)
  # What `cargo rustc -- --print native-static-libs` lists for Apple targets.
  set(net_system resolv objc iconv "-framework Foundation" "-framework Network" "-framework Security"
      "-framework SystemConfiguration" "-framework CoreFoundation")
else()
  set(net_system log dl m)
endif()

add_library(weave STATIC lib/weave/weave.cpp lib/weave/screen.cpp)
set_target_properties(weave PROPERTIES AUTOMOC OFF)
target_include_directories(weave PUBLIC lib/weave)
find_package(Threads REQUIRED)
target_link_libraries(weave PUBLIC Threads::Threads)
# The session, codecs and sound, as in `core`, with a platform layer that only views.
add_library(mobile_core STATIC src/guard.cpp src/wake.cpp src/wakelink.cpp src/bringlink.cpp src/sideslink.cpp src/portallink.cpp src/link.cpp src/screenlink.cpp src/profilelink.cpp src/colorprofile.cpp src/media.cpp
  src/stream.cpp src/gamepad.cpp src/audio.cpp src/soundcodec.cpp src/microphones.cpp src/scale.cpp src/echo.cpp
  src/hostcontrol.cpp src/hostlink.cpp src/picturelink.cpp src/arrange.cpp src/arrangelink.cpp src/loopguard.cpp src/endlock.cpp src/followlink.cpp src/reachlink.cpp src/phonehost.cpp src/elevation.cpp src/elevationlink.cpp src/signedin.cpp src/sessionslink.cpp src/log.cpp src/revive.cpp
  src/webcam.cpp src/virtualcam.cpp src/webcamlink.cpp
  src/places.cpp src/pake.cpp third_party/lz4/lz4.c mobile/platform.cpp)
# Shared code itself is on computers only.
target_sources(mobile_core PRIVATE src/doclink.cpp)
target_include_directories(mobile_core PUBLIC src mobile PRIVATE third_party/lz4 third_party/miniaudio)
target_link_libraries(mobile_core PUBLIC weave Qt6::Widgets Qt6::Network Qt6::Concurrent OpenSSL::Crypto)
if(NOT IOS)
  # Android lets an app share the screen. The test build on a Mac has all of
  # that but the phone, which tests make up.
  target_compile_definitions(mobile_core PUBLIC FLUX_PHONE_HOST)
  target_sources(mobile_core PRIVATE mobile/hostinginput.cpp)
  # Video through the decoder of the phone, drawn with OpenGL ES. The test
  # build on a Mac has everything but the decoder.
  find_package(Qt6 6.6 REQUIRED COMPONENTS OpenGL OpenGLWidgets)
  target_compile_definitions(mobile_core PUBLIC FLUX_PHONE_VIDEO)
  target_sources(mobile_core PRIVATE mobile/avcheader.cpp mobile/phoneframe.cpp mobile/phoneplanes.cpp)
  target_link_libraries(mobile_core PUBLIC Qt6::OpenGL Qt6::OpenGLWidgets)
  if(ANDROID)
    target_sources(mobile_core PRIVATE mobile/androidvideo.cpp mobile/androidsound.cpp mobile/hostingvideo.cpp)
    set_source_files_properties(src/soundcodec.cpp PROPERTIES HEADER_FILE_ONLY ON) # androidsound.cpp instead.
    target_link_libraries(mobile_core PUBLIC mediandk android)
  else()
    target_sources(mobile_core PRIVATE mobile/novideo.cpp)
  endif()
endif()
if(IOS)
  # Sound through miniaudio's Core Audio backend. It sets up the app's audio
  # session with AVFoundation, which needs Objective-C++.
  enable_language(OBJCXX)
  set_source_files_properties(src/audio.cpp PROPERTIES LANGUAGE OBJCXX)
  set_source_files_properties(mobile/phonecamera.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(mobile_core PUBLIC "-framework AVFoundation" "-framework AudioToolbox" "-framework CoreAudio")
elseif(APPLE)
  target_link_libraries(mobile_core PUBLIC "-framework CoreAudio" "-framework AudioToolbox" "-framework AudioUnit")
endif()

# ViewingSession takes its tools from mobile/collaboration.h. A copy of the
# source finds that header first, the original would find the desktop's.
configure_file(src/viewingsession.cpp mobile/viewingsession.cpp COPYONLY)
add_library(mobile_ui OBJECT mobile/connect.cpp mobile/connect.h mobile/byaddress.cpp mobile/collaboration.cpp mobile/collaboration.h mobile/teams.cpp mobile/teams.h mobile/quickkeys.cpp mobile/quickkeys.h
  mobile/settings.cpp mobile/settings.h mobile/relaysheet.cpp mobile/relaysheet.h mobile/phonewidgets.cpp mobile/phonewidgets.h mobile/sheet.cpp mobile/sheet.h
  mobile/lastseen.cpp mobile/lastseen.h mobile/computers.cpp mobile/computers.h mobile/connectpages.cpp mobile/connectpages.h
  mobile/computernotes.cpp mobile/around.cpp mobile/devices.cpp mobile/devices.h src/nearby.cpp src/nearby.h
  mobile/phonemenu.cpp mobile/phonemenu.h mobile/chatview.cpp mobile/chatview.h mobile/phone.qrc
  src/saveddevices.cpp src/marks.cpp src/circle.cpp src/circle.h src/relays.cpp src/knock.cpp src/asking.cpp src/presence.cpp src/clipboard.cpp src/localclipboard.cpp src/toolchannel.h src/transfer.cpp src/bundle.cpp src/folder.cpp
  src/team.cpp src/teamvisit.cpp mobile/managed.cpp src/managed.h
  "${CMAKE_CURRENT_BINARY_DIR}/mobile/viewingsession.cpp" src/viewingsession.h src/viewer.cpp src/systemkeys.cpp src/shortcuts.cpp src/shortcuts.h src/touch.cpp
  src/micmenu.cpp src/webcamshare.cpp src/webcamshare.h mobile/phonecamera.cpp src/performance.cpp src/design.cpp src/foresight.cpp src/elevationmenu.cpp src/sessionsmenu.cpp
  src/arrangedialog.cpp src/displaydrag.cpp src/pointerlock.cpp src/deviceid.cpp
  src/language.cpp src/languages/languages.qrc src/stats.cpp src/code.cpp src/code.h)
set_source_files_properties(src/stats.cpp PROPERTIES COMPILE_DEFINITIONS "FLUX_STATS_URL=\"${flux_stats_url}\"")
target_include_directories(mobile_ui PUBLIC mobile PRIVATE third_party/lz4)
if(NOT IOS)
  target_sources(mobile_ui PRIVATE mobile/hosting.cpp mobile/hosting.h mobile/hostingphone.h mobile/hostingpage.cpp mobile/hostingpage.h
    src/halls.cpp src/halls.h src/sharedinput.cpp src/keymapper.cpp)
endif()
if(ANDROID)
  target_sources(mobile_ui PRIVATE mobile/androidphone.cpp mobile/hostingandroid.cpp)
  target_link_libraries(mobile_ui PUBLIC camera2ndk mediandk PRIVATE Qt6::GuiPrivate) # For links, see Phone::start().
else()
  target_sources(mobile_ui PRIVATE mobile/plainphone.cpp)
endif()
# The Mac only runs this build for tests. Its lock keys and shortcuts are in here.
if(APPLE AND NOT IOS)
  enable_language(OBJCXX)
  target_sources(mobile_ui PRIVATE src/systemkeys.mm src/macclipboard.mm)
  set_source_files_properties(src/systemkeys.mm src/macclipboard.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(mobile_ui PUBLIC "-framework AppKit" "-framework Carbon" "-framework ApplicationServices")
endif()
if(IOS)
  target_sources(mobile_ui PRIVATE mobile/phonecamera.mm)
  target_link_libraries(mobile_ui PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework UIKit")
endif()
set_target_properties(mobile_ui PROPERTIES AUTORCC ON AUTORCC_OPTIONS "--format-version;1")
target_link_libraries(mobile_ui PUBLIC mobile_core "${net_library}" ${net_system})
add_dependencies(mobile_ui fluxnet)
qt_add_executable(FluxDeskMobile MACOSX_BUNDLE mobile/main.cpp)
target_link_libraries(FluxDeskMobile PRIVATE mobile_ui)
if(APPLE)
  set_target_properties(FluxDeskMobile PROPERTIES MACOSX_BUNDLE_BUNDLE_NAME "${FLUX_BRAND_NAME}"
    MACOSX_BUNDLE_GUI_IDENTIFIER "${FLUX_BRAND_ID}" MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
endif()
if(IOS)
  # Info.plist has a plain launch screen. Qt's storyboard would need the
  # iOS platform of Xcode just to build.
  set(QT_NO_SET_DEFAULT_IOS_LAUNCH_SCREEN ON)
  # Unsigned builds: add -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO.
  set_target_properties(FluxDeskMobile PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/mobile/Info.plist"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")
elseif(ANDROID)
  set(version_code "${PROJECT_VERSION_MAJOR}")
  foreach(part "${PROJECT_VERSION_MINOR}" "${PROJECT_VERSION_PATCH}")
    math(EXPR version_code "${version_code}*100+${part}")
  endforeach()
  # The app carries the notices of what is in it. It reads them from its assets.
  set(package "${CMAKE_CURRENT_BINARY_DIR}/android-package")
  file(GLOB_RECURSE parts CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/mobile/android" mobile/android/*)
  list(FILTER parts EXCLUDE REGEX "(^|/)\\.")
  foreach(part ${parts})
    configure_file("mobile/android/${part}" "${package}/${part}" COPYONLY)
  endforeach()
  foreach(part LICENSE NOTICE)
    configure_file("${part}" "${package}/assets/licenses/${part}.txt" COPYONLY)
  endforeach()
  foreach(part Components Internet OpenSSL LZ4 miniaudio Geist LGPL-3.0 GPL-3.0)
    configure_file("packaging/licenses/${part}.txt" "${package}/assets/licenses/${part}.txt" COPYONLY)
  endforeach()
  set_target_properties(FluxDeskMobile PROPERTIES QT_ANDROID_PACKAGE_SOURCE_DIR "${package}"
    QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}" QT_ANDROID_VERSION_CODE "${version_code}"
    QT_ANDROID_MIN_SDK_VERSION 28 QT_ANDROID_TARGET_SDK_VERSION 34
    QT_ANDROID_EXTRA_LIBS "${FLUX_OPENSSL_ROOT}/lib/libcrypto_3.so;${FLUX_OPENSSL_ROOT}/lib/libssl_3.so")
endif()
include(CTest)
if(BUILD_TESTING AND NOT IOS AND NOT ANDROID)
  add_test(NAME mobile-runtime COMMAND FluxDeskMobile -platform offscreen --check-runtime)
  # The connect screen joins a host in the same process, and touches reach it.
  find_package(Qt6 6.6 QUIET COMPONENTS Test)
  if(TARGET Qt6::Test)
    # With the side of the computer that is reached by its address.
    add_executable(FluxMobileCheck tests/mobile.cpp src/reception.cpp src/entrance.cpp src/totp.cpp src/tailscale.cpp)
    target_link_libraries(FluxMobileCheck PRIVATE mobile_ui Qt6::Test)
    foreach(part session home team team-return return statistics codes address video touch)
      add_test(NAME mobile-${part} COMMAND FluxMobileCheck -platform offscreen --${part})
      set_tests_properties(mobile-${part} PROPERTIES TIMEOUT 120)
    endforeach()
    # The list of computers, with other devices and computers in the same process.
    add_executable(FluxPhoneListCheck tests/phonelist.cpp src/reception.cpp src/entrance.cpp src/totp.cpp src/tailscale.cpp)
    target_link_libraries(FluxPhoneListCheck PRIVATE mobile_ui Qt6::Test)
    foreach(part list devices typed nearby waking visit)
      add_test(NAME mobile-computers-${part} COMMAND FluxPhoneListCheck -platform offscreen --${part})
      set_tests_properties(mobile-computers-${part} PROPERTIES TIMEOUT 120)
    endforeach()
    # The other side for a trial with a real phone or an emulator, by hand.
    add_executable(FluxPhoneTry EXCLUDE_FROM_ALL tests/phonetry.cpp)
    target_link_libraries(FluxPhoneTry PRIVATE mobile_ui Qt6::Test)
    # The phone as the host, with a made-up phone.
    add_executable(FluxHostingCheck tests/hosting.cpp)
    target_link_libraries(FluxHostingCheck PRIVATE mobile_ui Qt6::Test)
    foreach(part input page visits)
      add_test(NAME mobile-hosting-${part} COMMAND FluxHostingCheck -platform offscreen --${part})
      set_tests_properties(mobile-hosting-${part} PROPERTIES TIMEOUT 120)
    endforeach()
  endif()
endif()
