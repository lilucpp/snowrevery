# ==============================================================================
# Shared Linux Prebuilt Third-Party Release Fetcher (third-party-v1)
# Populates third_party/<name>/<arch>/{include,lib} from GitHub Release .tar.zst
# ==============================================================================

include(CMakeParseArguments)

function(snowrevery_ensure_linux_prebuilt_release)
    set(options)
    set(oneValueArgs DISPLAY_NAME DIR_NAME PREFIX VERSION ARCH URL ARCHIVE_NAME REQUIRED_HEADER REQUIRED_LIB)
    set(multiValueArgs)
    cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    foreach(_req DISPLAY_NAME DIR_NAME PREFIX VERSION ARCH URL ARCHIVE_NAME REQUIRED_HEADER REQUIRED_LIB)
        if("${ARG_${_req}}" STREQUAL "")
            message(FATAL_ERROR "[PrebuiltRelease] Missing required argument: ${_req}")
        endif()
    endforeach()

    set(_BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${ARG_DIR_NAME}")
    set(_ROOT_DIR "${_BASE_DIR}/${ARG_ARCH}")
    set(_INC_DIR "${_ROOT_DIR}/include")
    set(_LIB_DIR "${_ROOT_DIR}/lib")
    set(_STAMP_FILE "${_BASE_DIR}/.installed_${ARG_VERSION}_${ARG_ARCH}")
    set(_REQ_HEADER "${_INC_DIR}/${ARG_REQUIRED_HEADER}")
    set(_REQ_LIB "${_LIB_DIR}/${ARG_REQUIRED_LIB}")

    option(${ARG_PREFIX}_USE_LOCAL "Use locally populated ${ARG_DISPLAY_NAME} binaries without downloading" OFF)
    set(${ARG_PREFIX}_LOCAL_DIR "" CACHE PATH "Optional local ${ARG_DISPLAY_NAME} root directory (containing include/ and lib/)")

    set(_READY FALSE)
    if(EXISTS "${_REQ_HEADER}" AND EXISTS "${_REQ_LIB}")
        set(_READY TRUE)
    endif()

    if(NOT _READY AND ${ARG_PREFIX}_USE_LOCAL)
        if(NOT "${${ARG_PREFIX}_LOCAL_DIR}" STREQUAL "")
            if(NOT EXISTS "${${ARG_PREFIX}_LOCAL_DIR}/include/${ARG_REQUIRED_HEADER}" OR
               NOT EXISTS "${${ARG_PREFIX}_LOCAL_DIR}/lib/${ARG_REQUIRED_LIB}")
                message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] ${ARG_PREFIX}_LOCAL_DIR='${${ARG_PREFIX}_LOCAL_DIR}' is missing include/${ARG_REQUIRED_HEADER} or lib/${ARG_REQUIRED_LIB}")
            endif()
            file(MAKE_DIRECTORY "${_ROOT_DIR}")
            execute_process(
                COMMAND cp -a "${${ARG_PREFIX}_LOCAL_DIR}/include" "${${ARG_PREFIX}_LOCAL_DIR}/lib" "${_ROOT_DIR}/"
                RESULT_VARIABLE _COPY_RET
            )
            if(NOT _COPY_RET EQUAL 0)
                message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] Failed to copy local directory from ${${ARG_PREFIX}_LOCAL_DIR} to ${_ROOT_DIR}")
            endif()
        endif()

        if(NOT EXISTS "${_REQ_HEADER}" OR NOT EXISTS "${_REQ_LIB}")
            message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] ${ARG_PREFIX}_USE_LOCAL=ON but missing ${_REQ_HEADER} or ${_REQ_LIB}")
        endif()
        file(WRITE "${_STAMP_FILE}" "${ARG_VERSION} ${ARG_ARCH} (local)\n")
        message(STATUS "[${ARG_DISPLAY_NAME}] Using locally populated ${ARG_VERSION} (${ARG_ARCH}) in ${_ROOT_DIR}")
    elseif(_READY)
        if(NOT EXISTS "${_STAMP_FILE}")
            file(WRITE "${_STAMP_FILE}" "${ARG_VERSION} ${ARG_ARCH} (prebuilt)\n")
        endif()
        message(STATUS "[${ARG_DISPLAY_NAME}] Using prebuilt ${ARG_VERSION} (${ARG_ARCH}) in ${_ROOT_DIR}")
    else()
        find_program(_SNOWREVERY_TAR_EXE tar)
        find_program(_SNOWREVERY_ZSTD_EXE zstd)
        if(NOT _SNOWREVERY_TAR_EXE OR NOT _SNOWREVERY_ZSTD_EXE)
            message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] 'tar' and 'zstd' executables are required to extract ${ARG_ARCHIVE_NAME}")
        endif()

        set(_ARCHIVE_PATH "${CMAKE_BINARY_DIR}/${ARG_ARCHIVE_NAME}")
        file(REMOVE "${_ARCHIVE_PATH}")
        message(STATUS "[${ARG_DISPLAY_NAME}] Downloading v${ARG_VERSION} (${ARG_ARCH}) from: ${ARG_URL}")
        file(DOWNLOAD "${ARG_URL}" "${_ARCHIVE_PATH}"
            SHOW_PROGRESS
            STATUS _DL_STATUS
            TIMEOUT 180
        )
        list(GET _DL_STATUS 0 _DL_RET)
        if(NOT _DL_RET EQUAL 0)
            list(GET _DL_STATUS 1 _DL_MSG)
            file(REMOVE "${_ARCHIVE_PATH}")
            message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] Failed to download ${ARG_URL}: ${_DL_MSG}")
        endif()

        file(MAKE_DIRECTORY "${_ROOT_DIR}")
        execute_process(
            COMMAND "${_SNOWREVERY_TAR_EXE}" --zstd -xf "${_ARCHIVE_PATH}" -C "${_ROOT_DIR}"
            RESULT_VARIABLE _TAR_RET
        )
        file(REMOVE "${_ARCHIVE_PATH}")
        if(NOT _TAR_RET EQUAL 0)
            message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] Failed to extract ${ARG_ARCHIVE_NAME} into ${_ROOT_DIR}")
        endif()

        if(NOT EXISTS "${_REQ_HEADER}" OR NOT EXISTS "${_REQ_LIB}")
            message(FATAL_ERROR "[${ARG_DISPLAY_NAME}] Extracted archive missing ${_REQ_HEADER} or ${_REQ_LIB}")
        endif()
        file(WRITE "${_STAMP_FILE}" "${ARG_VERSION} ${ARG_ARCH}\n")
        message(STATUS "[${ARG_DISPLAY_NAME}] Installed v${ARG_VERSION} (${ARG_ARCH}) into ${_ROOT_DIR}")
    endif()

    set(${ARG_PREFIX}_ROOT "${_ROOT_DIR}" PARENT_SCOPE)
    set(${ARG_PREFIX}_INCLUDE_DIR "${_INC_DIR}" PARENT_SCOPE)
    set(${ARG_PREFIX}_LIB_DIR "${_LIB_DIR}" PARENT_SCOPE)
endfunction()
