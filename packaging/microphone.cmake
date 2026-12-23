# The microphone for other apps on macOS: a CoreAudio driver bundle that an
# administrator copies to /Library/Audio/Plug-Ins/HAL. packaging/microphone/driver.c
# describes it. The app bundle carries a copy in Contents/PlugIns, and the guide
# names the commands that install and remove it.
set(flux_mic_uid "${FLUX_BRAND_ID}.microphone")
set(flux_mic_program "${FLUX_BRAND_FILE_NAME}Microphone")
# Info.plist is XML, the driver's names are C string literals.
string(REPLACE "&" "&amp;" flux_mic_bundle_name "${FLUX_BRAND_NAME} Microphone")
string(REPLACE "\\" "\\\\" flux_mic_c_name "${FLUX_BRAND_NAME}")
string(REPLACE "\"" "\\\"" flux_mic_c_name "${flux_mic_c_name}")
string(REPLACE "\\" "\\\\" flux_mic_c_org "${FLUX_BRAND_ORGANIZATION}")
string(REPLACE "\"" "\\\"" flux_mic_c_org "${flux_mic_c_org}")
# CFPlugIn finds the driver by this factory. Each brand gets its own.
string(UUID flux_mic_factory NAMESPACE 6ba7b811-9dad-11d1-80b4-00c04fd430c8 NAME "${flux_mic_uid}" TYPE SHA1 UPPER)
configure_file(packaging/microphone/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/microphone/Info.plist" @ONLY)
add_library(FluxMicrophone MODULE packaging/microphone/driver.c)
set_target_properties(FluxMicrophone PROPERTIES
  BUNDLE TRUE BUNDLE_EXTENSION driver OUTPUT_NAME "${flux_mic_program}"
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/microphone/Info.plist"
  C_STANDARD 11 C_VISIBILITY_PRESET hidden AUTOMOC OFF)
target_compile_definitions(FluxMicrophone PRIVATE
  "FLUX_MIC_NAME=\"${flux_mic_c_name}\"" "FLUX_MIC_MANUFACTURER=\"${flux_mic_c_org}\"" "FLUX_MIC_UID=\"${flux_mic_uid}\"")
target_link_libraries(FluxMicrophone PRIVATE "-framework CoreFoundation")
# coreaudiod loads only signed code. Ad hoc is enough for a driver built here.
add_custom_command(TARGET FluxMicrophone POST_BUILD
  COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:FluxMicrophone>"
  COMMAND codesign --verify --strict "$<TARGET_BUNDLE_DIR:FluxMicrophone>"
  VERBATIM)
# The app carries the driver, so an installed app is all that is needed.
add_dependencies(FluxDesk FluxMicrophone)
add_custom_command(TARGET FluxDesk POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/PlugIns/${flux_mic_program}.driver"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/PlugIns"
  COMMAND ditto "$<TARGET_BUNDLE_DIR:FluxMicrophone>" "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/PlugIns/${flux_mic_program}.driver"
  VERBATIM)
