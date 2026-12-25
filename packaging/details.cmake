# Every Windows file says what it is, who made it and which version it has.
# Security software and the people who run it look for that first.
set(details_company "TLK Industries")
set(details_product "FluxDesk")
function(flux_details name file type text)
  set(details_name "${name}")
  set(details_file "${file}")
  set(details_type "${type}")
  set(details_text "${text}")
  configure_file("${CMAKE_SOURCE_DIR}/packaging/details.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/details/${name}.rc" @ONLY)
endfunction()
# A program: its details, and the manifest that names the versions of Windows it is for.
function(flux_describe target text)
  flux_details(${target} "${target}.exe" VFT_APP "${text}")
  target_sources(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/details/${target}.rc")
  flux_manifest(${target})
endfunction()
function(flux_manifest target)
  if(MSVC)
    target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/packaging/windows.manifest")
  endif()
endfunction()
# Signs a file right after it was linked, so that hashes of it that other
# programs hold are those of the signed file. For example:
#   -DFLUX_SIGN_COMMAND="signtool;sign;/fd;SHA256;/tr;http://timestamp.digicert.com;/td;SHA256;/n;Name"
# The environment variable of the same name does it too, for packaging/windows.ps1.
set(FLUX_SIGN_COMMAND "$ENV{FLUX_SIGN_COMMAND}" CACHE STRING "Command that signs the Windows file given as its last argument")
function(flux_sign target)
  if(FLUX_SIGN_COMMAND)
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${FLUX_SIGN_COMMAND} "$<TARGET_FILE:${target}>" VERBATIM)
  endif()
endfunction()
