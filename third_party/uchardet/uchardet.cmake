# ==============================================================================
# uchardet Prebuilt Binary Dependency Manager (Linux)
# Consumes third_party/uchardet/<arch>/{include,lib} from third-party-v1
# ==============================================================================

if(UNIX AND NOT APPLE)
    set(UCHARDET_VERSION "0.0.8")
    include("${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt_release.cmake")

    set(_UCHARDET_ARCHIVE "uchardet-${UCHARDET_VERSION}-${_SNOWREVERY_LINUX_ARCH}.tar.zst")
    snowrevery_ensure_linux_prebuilt_release(
        DISPLAY_NAME "uchardet"
        DIR_NAME "uchardet"
        PREFIX "UCHARDET"
        VERSION "${UCHARDET_VERSION}"
        ARCH "${_SNOWREVERY_LINUX_ARCH}"
        URL "https://github.com/lilucpp/snowrevery/releases/download/third-party-v1/${_UCHARDET_ARCHIVE}"
        ARCHIVE_NAME "${_UCHARDET_ARCHIVE}"
        REQUIRED_HEADER "uchardet/uchardet.h"
        REQUIRED_LIB "libuchardet.so"
    )
endif()
