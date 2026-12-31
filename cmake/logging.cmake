# Reuse a consumer-provided spdlog target, otherwise use the pinned submodule.
if(NOT TARGET spdlog::spdlog)
    set(SPDLOG_INSTALL ${LIZARDBYTE_COMMON_INSTALL})
    if(WIN32)
        set(SPDLOG_WCHAR_FILENAMES ON)
        set(SPDLOG_WCHAR_CONSOLE ON)
    endif()
    add_subdirectory(third-party/spdlog)
endif()
