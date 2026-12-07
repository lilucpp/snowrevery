# ==============================================================================
# ONNX Runtime Prebuilt Binary Dependency Manager
# Downloads and extracts prebuilt ONNX Runtime binaries per OS & architecture
# ==============================================================================

set(ONNXRUNTIME_VERSION "1.20.0")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        set(ONNXRUNTIME_ARCH "linux-x86_64")
        set(ONNXRUNTIME_NUGET_RID "linux-x64")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(ONNXRUNTIME_ARCH "linux-arm64")
        set(ONNXRUNTIME_NUGET_RID "linux-arm64")
    else()
        message(FATAL_ERROR "Unsupported Linux architecture for ONNX Runtime: ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
elseif(WIN32)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(ONNXRUNTIME_ARCH "windows-x64")
        set(ONNXRUNTIME_NUGET_RID "win-x64")
    else()
        message(FATAL_ERROR "Unsupported Windows pointer size for ONNX Runtime: ${CMAKE_SIZEOF_VOID_P}")
    endif()
else()
    message(FATAL_ERROR "Unsupported OS for ONNX Runtime: ${CMAKE_SYSTEM_NAME}")
endif()

set(ONNXRUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime")
set(ONNXRUNTIME_LIB_DIR "${ONNXRUNTIME_DIR}/lib/${ONNXRUNTIME_ARCH}")
set(ONNXRUNTIME_INCLUDE_DIR "${ONNXRUNTIME_DIR}/include")
set(ONNXRUNTIME_STAMP "${ONNXRUNTIME_DIR}/.installed_${ONNXRUNTIME_VERSION}_${ONNXRUNTIME_ARCH}")

option(ONNXRUNTIME_USE_LOCAL "Use locally populated ONNX Runtime libraries without downloading" OFF)
set(ONNXRUNTIME_LOCAL_DIR "" CACHE PATH "Optional local ONNX Runtime lib directory when ONNXRUNTIME_USE_LOCAL=ON")

if(WIN32)
    set(_ORT_REQUIRED_LIB "${ONNXRUNTIME_LIB_DIR}/onnxruntime.lib")
else()
    set(_ORT_REQUIRED_LIB "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so")
endif()

if((NOT EXISTS "${ONNXRUNTIME_STAMP}" OR NOT EXISTS "${_ORT_REQUIRED_LIB}") AND ONNXRUNTIME_USE_LOCAL)
    if(NOT "${ONNXRUNTIME_LOCAL_DIR}" STREQUAL "")
        if(NOT EXISTS "${ONNXRUNTIME_LOCAL_DIR}")
            message(FATAL_ERROR "ONNXRUNTIME_LOCAL_DIR='${ONNXRUNTIME_LOCAL_DIR}' does not exist")
        endif()
        file(MAKE_DIRECTORY "${ONNXRUNTIME_LIB_DIR}")
        file(GLOB _ORT_LOCAL_LIBS
            "${ONNXRUNTIME_LOCAL_DIR}/*.so*"
            "${ONNXRUNTIME_LOCAL_DIR}/*.dll"
            "${ONNXRUNTIME_LOCAL_DIR}/*.lib"
        )
        foreach(_lib ${_ORT_LOCAL_LIBS})
            execute_process(COMMAND ${CMAKE_COMMAND} -E copy "${_lib}" "${ONNXRUNTIME_LIB_DIR}/" RESULT_VARIABLE _COPY_RET)
            if(NOT _COPY_RET EQUAL 0)
                message(FATAL_ERROR "Failed to copy ONNX Runtime library ${_lib} to ${ONNXRUNTIME_LIB_DIR}")
            endif()
        endforeach()
    endif()

    if(NOT EXISTS "${_ORT_REQUIRED_LIB}")
        message(FATAL_ERROR "ONNXRUNTIME_USE_LOCAL=ON but required library not found: ${_ORT_REQUIRED_LIB}")
    endif()
    message(STATUS "[ONNXRuntime] Using locally populated ${ONNXRUNTIME_VERSION} (${ONNXRUNTIME_ARCH}) in ${ONNXRUNTIME_LIB_DIR} (ONNXRUNTIME_USE_LOCAL=ON)")
    file(WRITE "${ONNXRUNTIME_STAMP}" "${ONNXRUNTIME_VERSION} ${ONNXRUNTIME_ARCH} (local)\n")
endif()

if(NOT EXISTS "${ONNXRUNTIME_STAMP}" OR NOT EXISTS "${_ORT_REQUIRED_LIB}")
    file(MAKE_DIRECTORY "${ONNXRUNTIME_LIB_DIR}")

    if(WIN32 AND EXISTS "D:/msys64/opt/onnxruntime/lib/onnxruntime.lib")
        message(STATUS "[ONNXRuntime] Copying prebuilt Windows x64 binaries from D:/msys64/opt/onnxruntime/lib...")
        file(GLOB _ORT_ENV_LIBS
            "D:/msys64/opt/onnxruntime/lib/*.lib"
            "D:/msys64/opt/onnxruntime/lib/*.dll"
        )
        foreach(_lib ${_ORT_ENV_LIBS})
            file(COPY "${_lib}" DESTINATION "${ONNXRUNTIME_LIB_DIR}/")
        endforeach()
    else()
        if(WIN32)
            set(_ORT_MIRRORS
                "https://github.com/lilucpp/snowrevery/releases/download/win-env-v1/onnxruntime-win-x64-${ONNXRUNTIME_VERSION}.zip"
                "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ONNXRUNTIME_VERSION}/microsoft.ml.onnxruntime.${ONNXRUNTIME_VERSION}.nupkg"
            )
        else()
            set(_ORT_MIRRORS
                "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ONNXRUNTIME_VERSION}/microsoft.ml.onnxruntime.${ONNXRUNTIME_VERSION}.nupkg"
            )
        endif()

        foreach(_ORT_URL ${_ORT_MIRRORS})
            if(EXISTS "${_ORT_REQUIRED_LIB}")
                break()
            endif()
            message(STATUS "[ONNXRuntime] Downloading v${ONNXRUNTIME_VERSION} (${ONNXRUNTIME_ARCH}) from: ${_ORT_URL}")
            set(_ORT_ARCHIVE "${CMAKE_BINARY_DIR}/onnxruntime-${ONNXRUNTIME_VERSION}-${ONNXRUNTIME_ARCH}.pkg")
            file(REMOVE "${_ORT_ARCHIVE}")
            file(DOWNLOAD "${_ORT_URL}" "${_ORT_ARCHIVE}"
                SHOW_PROGRESS
                STATUS _ORT_DL_STATUS
                TIMEOUT 120
            )
            list(GET _ORT_DL_STATUS 0 _ORT_DL_RET)
            if(NOT _ORT_DL_RET EQUAL 0)
                list(GET _ORT_DL_STATUS 1 _ORT_DL_MSG)
                message(WARNING "[ONNXRuntime] Download failed from ${_ORT_URL}: ${_ORT_DL_MSG}")
                continue()
            endif()

            set(_ORT_UNPACK "${CMAKE_BINARY_DIR}/ort_unpack_${ONNXRUNTIME_ARCH}")
            file(REMOVE_RECURSE "${_ORT_UNPACK}")
            file(MAKE_DIRECTORY "${_ORT_UNPACK}")
            execute_process(
                COMMAND ${CMAKE_COMMAND} -E tar xf "${_ORT_ARCHIVE}"
                WORKING_DIRECTORY "${_ORT_UNPACK}"
                RESULT_VARIABLE _ORT_TAR_RET
            )
            if(NOT _ORT_TAR_RET EQUAL 0)
                message(WARNING "[ONNXRuntime] Failed to unpack ${_ORT_ARCHIVE}")
                continue()
            endif()

            if(WIN32)
                file(GLOB_RECURSE _ORT_FOUND_LIBS
                    "${_ORT_UNPACK}/runtimes/${ONNXRUNTIME_NUGET_RID}/native/*.lib"
                    "${_ORT_UNPACK}/runtimes/${ONNXRUNTIME_NUGET_RID}/native/*.dll"
                )
                if(NOT _ORT_FOUND_LIBS)
                    file(GLOB_RECURSE _ORT_FOUND_LIBS
                        "${_ORT_UNPACK}/*.lib"
                        "${_ORT_UNPACK}/*.dll"
                    )
                endif()
                foreach(_f ${_ORT_FOUND_LIBS})
                    file(COPY "${_f}" DESTINATION "${ONNXRUNTIME_LIB_DIR}/")
                endforeach()
            else()
                set(_ORT_NATIVE_DIR "${_ORT_UNPACK}/runtimes/${ONNXRUNTIME_NUGET_RID}/native")
                if(EXISTS "${_ORT_NATIVE_DIR}/libonnxruntime.so")
                    file(COPY "${_ORT_NATIVE_DIR}/libonnxruntime.so"
                        DESTINATION "${ONNXRUNTIME_LIB_DIR}/"
                        FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
                    )
                    file(RENAME
                        "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so"
                        "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.so.${ONNXRUNTIME_VERSION}"
                    )
                    execute_process(
                        COMMAND ${CMAKE_COMMAND} -E create_symlink "libonnxruntime.so.${ONNXRUNTIME_VERSION}" "libonnxruntime.so.1"
                        WORKING_DIRECTORY "${ONNXRUNTIME_LIB_DIR}"
                        RESULT_VARIABLE _ORT_SYM1_RET
                    )
                    if(NOT _ORT_SYM1_RET EQUAL 0)
                        message(FATAL_ERROR "[ONNXRuntime] Failed to create symlink libonnxruntime.so.1 in ${ONNXRUNTIME_LIB_DIR}")
                    endif()
                    execute_process(
                        COMMAND ${CMAKE_COMMAND} -E create_symlink "libonnxruntime.so.1" "libonnxruntime.so"
                        WORKING_DIRECTORY "${ONNXRUNTIME_LIB_DIR}"
                        RESULT_VARIABLE _ORT_SYM2_RET
                    )
                    if(NOT _ORT_SYM2_RET EQUAL 0)
                        message(FATAL_ERROR "[ONNXRuntime] Failed to create symlink libonnxruntime.so in ${ONNXRUNTIME_LIB_DIR}")
                    endif()
                    if(EXISTS "${_ORT_NATIVE_DIR}/libonnxruntime_providers_shared.so")
                        file(COPY "${_ORT_NATIVE_DIR}/libonnxruntime_providers_shared.so"
                            DESTINATION "${ONNXRUNTIME_LIB_DIR}/"
                            FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
                        )
                    endif()
                endif()
            endif()
        endforeach()
    endif()

    if(NOT EXISTS "${_ORT_REQUIRED_LIB}")
        message(FATAL_ERROR "[ONNXRuntime] Failed to install v${ONNXRUNTIME_VERSION} (${ONNXRUNTIME_ARCH}); expected ${_ORT_REQUIRED_LIB}")
    endif()
    if(DEFINED _ORT_ARCHIVE)
        file(REMOVE "${_ORT_ARCHIVE}")
    endif()
    if(DEFINED _ORT_UNPACK)
        file(REMOVE_RECURSE "${_ORT_UNPACK}")
    endif()
    file(WRITE "${ONNXRUNTIME_STAMP}" "${ONNXRUNTIME_VERSION} ${ONNXRUNTIME_ARCH}\n")
    message(STATUS "[ONNXRuntime] Installed v${ONNXRUNTIME_VERSION} (${ONNXRUNTIME_ARCH}) into ${ONNXRUNTIME_LIB_DIR}")
endif()
