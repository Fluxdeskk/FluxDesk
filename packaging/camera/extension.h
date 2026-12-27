#pragma once
// What the camera extension and FluxDesk have to agree on. The names and
// numbers of the devices come from packaging/camera.cmake, one set per brand.
#define FLUX_CAMERA_WIDTH 1280
#define FLUX_CAMERA_HEIGHT 720
#define FLUX_CAMERA_RATE 30
// Properties of the first stream: whether a program takes pictures, and what
// the extension can do. The form is that of CoreMediaIO: selector, scope, element.
#define FLUX_CAMERA_USE "4cc_fxus_glob_0000"
#define FLUX_CAMERA_VERSION "4cc_fxvr_glob_0000"
#define FLUX_CAMERA_PROTOCOL "1"
