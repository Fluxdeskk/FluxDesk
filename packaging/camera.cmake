# The camera for other apps on macOS: a camera extension that the app carries in
# Contents/Library/SystemExtensions. packaging/camera/extension.mm describes it.
# macOS starts it only from an app in /Applications that is signed with a
# Developer ID and a profile for system extensions, see packaging/mac.sh.
set(flux_camera_id "${FLUX_BUNDLE_ID}.camera")
string(REPLACE "&" "&amp;" flux_camera_bundle_name "${FLUX_BRAND_NAME} Camera")
string(REPLACE "\\" "\\\\" flux_camera_c_name "${FLUX_BRAND_NAME} Camera")
string(REPLACE "\"" "\\\"" flux_camera_c_name "${flux_camera_c_name}")
string(REPLACE "\\" "\\\\" flux_camera_c_org "${FLUX_BRAND_ORGANIZATION}")
string(REPLACE "\"" "\\\"" flux_camera_c_org "${flux_camera_c_org}")
set(flux_camera_definitions "FLUX_CAMERA_NAME=\"${flux_camera_c_name}\"" "FLUX_CAMERA_MAKER=\"${flux_camera_c_org}\""
  "FLUX_CAMERA_FEEDER=\"${FLUX_BUNDLE_ID}\"" "FLUX_CAMERA_ID=\"${flux_camera_id}\"")
foreach(part DEVICE OUTPUT INPUT)
  string(UUID flux_camera_uuid NAMESPACE 6ba7b811-9dad-11d1-80b4-00c04fd430c8 NAME "${flux_camera_id}.${part}" TYPE SHA1 UPPER)
  list(APPEND flux_camera_definitions "FLUX_CAMERA_${part}=\"${flux_camera_uuid}\"")
endforeach()
configure_file(packaging/camera/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/camera/Info.plist" @ONLY)
add_executable(FluxCamera packaging/camera/extension.mm packaging/camera/extension.h)
set_target_properties(FluxCamera PROPERTIES AUTOMOC OFF OUTPUT_NAME "${flux_camera_id}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/camera/${flux_camera_id}.systemextension/Contents/MacOS")
target_compile_options(FluxCamera PRIVATE -fobjc-arc)
target_compile_definitions(FluxCamera PRIVATE ${flux_camera_definitions})
target_link_libraries(FluxCamera PRIVATE "-framework CoreMediaIO" "-framework CoreMedia" "-framework CoreVideo" "-framework Foundation")
set(flux_camera_bundle "${CMAKE_CURRENT_BINARY_DIR}/camera/${flux_camera_id}.systemextension")
add_custom_command(TARGET FluxCamera POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/camera/Info.plist" "${flux_camera_bundle}/Contents/Info.plist"
  COMMAND codesign --force --sign - "${flux_camera_bundle}"
  VERBATIM)
add_dependencies(FluxDesk FluxCamera)
add_custom_command(TARGET FluxDesk POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/Library/SystemExtensions"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/Library/SystemExtensions"
  COMMAND ditto "${flux_camera_bundle}" "$<TARGET_BUNDLE_DIR:FluxDesk>/Contents/Library/SystemExtensions/${flux_camera_id}.systemextension"
  VERBATIM)
# The app finds the camera by the same names.
set_property(SOURCE src/virtualcammac.mm APPEND PROPERTY COMPILE_DEFINITIONS "${flux_camera_definitions}")
