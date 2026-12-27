# Original driver files, including the signed catalogs. The display driver is from
# https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3
# and the gamepad bus from the setup program at
# https://github.com/nefarius/ViGEmBus/releases/tag/v1.22.0
if(FLUX_ARCH STREQUAL "aarch64")
  set(vdd_arch ARM64)
  set(vdd_sha 7cab01391c58219fd37d04d01114a1f9b55241c321b3b0b074ffbaa3868c2274)
  set(pad_sha 201ac9bee3504a56995cca40db33fa5cfce84f029c3cbd4cbf5fcb578e06ff96)
elseif(FLUX_ARCH STREQUAL "x86_64")
  set(vdd_arch x64)
  set(vdd_sha 9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066)
  set(pad_sha 68bc85a21ceadfaae69e500a367fdc2c1a98259f806bc094bc72808c856c3da9)
else()
  message(FATAL_ERROR "The Windows drivers require x64 or ARM64")
endif()
function(unpack_driver folder sha out)
  set(zip "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${folder}/${vdd_arch}.zip")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${zip}")
  file(SHA256 "${zip}" actual)
  if(NOT actual STREQUAL sha)
    message(FATAL_ERROR "The ${folder} driver archive failed verification")
  endif()
  file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/${folder}")
  set(${out} "${CMAKE_CURRENT_BINARY_DIR}/${folder}" PARENT_SCOPE)
endfunction()
unpack_driver(virtualdisplay ${vdd_sha} vdd_dir)
unpack_driver(virtualgamepad ${pad_sha} pad_dir)
file(CONFIGURE OUTPUT "${vdd_dir}/driver.rc" CONTENT [=[
101 RCDATA "@vdd_dir@/MttVDD.inf"
102 RCDATA "@vdd_dir@/MttVDD.cat"
103 RCDATA "@vdd_dir@/MttVDD.dll"
111 RCDATA "@pad_dir@/ViGEmBus.inf"
112 RCDATA "@pad_dir@/ViGEmBus.cat"
113 RCDATA "@pad_dir@/ViGEmBus.sys"
]=] @ONLY)
# The camera for programs here. Windows' camera service and other programs load
# it, so it brings its C runtime along and takes libraries from System32 only.
add_library(FluxCamera SHARED packaging/camera/windows.cpp packaging/camera/directshow.cpp packaging/camera/pictures.h packaging/camera/wire.h
            packaging/camera/camera.def)
set_target_properties(FluxCamera PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/camera/built")
target_link_libraries(FluxCamera PRIVATE mfplat mfuuid strmiids ole32 uuid delayimp)
if(MSVC)
  # Editions of Windows without Media Foundation can still use the part for Windows 10.
  target_link_options(FluxCamera PRIVATE /DEPENDENTLOADFLAG:0x800 /DELAYLOAD:mfplat.dll)
endif()
flux_details(FluxCamera "FluxCamera.dll" VFT_DLL "FluxDesk camera for other programs")
target_sources(FluxCamera PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/details/FluxCamera.rc")
flux_sign(FluxCamera)
# FluxScreen carries it, after it was signed, and installs it.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/camera/FluxCamera.dll"
  COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:FluxCamera>" "${CMAKE_CURRENT_BINARY_DIR}/camera/FluxCamera.dll"
  DEPENDS FluxCamera VERBATIM)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/camera/camera.rc" CONTENT "121 RCDATA \"@CMAKE_CURRENT_BINARY_DIR@/camera/FluxCamera.dll\"\n" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/camera/camera.rc" PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/camera/FluxCamera.dll")
# packaging/screeninput.cpp is the administrator input helper for one session.
add_executable(FluxScreen WIN32 packaging/screen.cpp packaging/screentask.h packaging/screeninput.cpp packaging/screeninput.h
               packaging/screencamera.cpp packaging/screencamera.h "${CMAKE_CURRENT_BINARY_DIR}/camera/FluxCamera.dll"
               "${CMAKE_CURRENT_BINARY_DIR}/camera/camera.rc" "${vdd_dir}/driver.rc")
set_source_files_properties(packaging/screencamera.cpp PROPERTIES COMPILE_DEFINITIONS "FLUX_CAMERA_NAME=L\"${FLUX_BRAND_NAME} Camera\"")
set_target_properties(FluxScreen PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(FluxScreen PRIVATE strmiids swdevice setupapi advapi32 ole32 oleaut32 crypt32 shell32 taskschd user32)
# It runs elevated, also from a portable folder its user can write to, and swdevice.dll and
# crypt32.dll are not KnownDLLs. The loader takes static imports from System32 only, so a copy
# planted beside it never loads. wWinMain does the same for everything loaded later.
if(MSVC)
  target_link_options(FluxScreen PRIVATE /DEPENDENTLOADFLAG:0x800)
endif()
flux_describe(FluxScreen "FluxDesk virtual screens and administrator input")
flux_sign(FluxScreen)
# Access before sign-in and the cover for privacy mode. See packaging/service.cpp.
set_property(SOURCE packaging/service.rc PROPERTY COMPILE_DEFINITIONS
  "FLUX_MAJOR=${PROJECT_VERSION_MAJOR};FLUX_MINOR=${PROJECT_VERSION_MINOR};FLUX_PATCH=${PROJECT_VERSION_PATCH}")
set_source_files_properties(packaging/service.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/FluxDesk.ico")
add_executable(FluxService WIN32 packaging/service.cpp packaging/servicelink.h packaging/curtain.h packaging/service.rc)
set_target_properties(FluxService PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(FluxService PRIVATE advapi32 crypt32 gdi32 ole32 oleaut32 shell32 user32 userenv wtsapi32)
# It is installed by an administrator from a folder that anyone may write to,
# so it takes its libraries from the system folder only, like FluxScreen.
if(MSVC)
  target_link_options(FluxService PRIVATE /DEPENDENTLOADFLAG:0x800)
endif()
flux_manifest(FluxService)
flux_sign(FluxService)
if(FLUX_SAFE_MODE)
  target_compile_definitions(FluxService PRIVATE FLUX_SAFE_MODE)
endif()
if(flux_branded)
  # The service starts the renamed program (packaging/brand.py).
  target_compile_definitions(FluxService PRIVATE "FLUX_PROGRAM=L\"${FLUX_BRAND_FILE_NAME}.exe\"")
endif()
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/screenhash.h"
  COMMAND "${CMAKE_COMMAND}" "-DHELPER=$<TARGET_FILE:FluxScreen>" "-DSERVICE=$<TARGET_FILE:FluxService>"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/packaging/screenhash.cmake"
  DEPENDS FluxScreen FluxService packaging/screenhash.cmake VERBATIM)
