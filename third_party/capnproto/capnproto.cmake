# ==============================================================================
# CapnProto Prebuilt Binary Dependency Manager (Linux)
# Consumes third_party/capnproto/<arch>/{include,lib} from third-party-v1
# ==============================================================================

if(UNIX AND NOT APPLE)
    set(CAPNPROTO_VERSION "1.0.1")
    include("${CMAKE_CURRENT_SOURCE_DIR}/third_party/prebuilt_release.cmake")

    set(_CAPNP_ARCHIVE "capnproto-${CAPNPROTO_VERSION}-${_SNOWREVERY_LINUX_ARCH}.tar.zst")
    snowrevery_ensure_linux_prebuilt_release(
        DISPLAY_NAME "CapnProto"
        DIR_NAME "capnproto"
        PREFIX "CAPNPROTO"
        VERSION "${CAPNPROTO_VERSION}"
        ARCH "${_SNOWREVERY_LINUX_ARCH}"
        URL "https://github.com/lilucpp/snowrevery/releases/download/third-party-v1/${_CAPNP_ARCHIVE}"
        ARCHIVE_NAME "${_CAPNP_ARCHIVE}"
        REQUIRED_HEADER "capnp/message.h"
        REQUIRED_LIB "libcapnp.so"
    )
endif()
