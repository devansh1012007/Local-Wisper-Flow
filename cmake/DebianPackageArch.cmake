# Debian package architecture for the CPack DEB generator (issue #89).
#
# The .deb's Architecture field and file name must follow the architecture the
# binaries are BUILT for - CMAKE_SYSTEM_PROCESSOR (uname -m on a native build,
# the toolchain file's value when cross-compiling) - never the host's
# `dpkg --print-architecture`, which CPackDeb falls back to when
# CPACK_DEBIAN_PACKAGE_ARCHITECTURE is unset and which is wrong the moment the
# two differ. Only the two architectures the project packages for are
# accepted; anything else fails the configure, so a mislabelled .deb (an arm64
# binary sold as amd64, say) can never be produced.
#
# lwf_debian_package_arch(<out-var> <processor>)
#   x86_64 | amd64  -> amd64
#   aarch64 | arm64 -> arm64
#   anything else   -> FATAL_ERROR
#
# tests/test_deb_package_arch.cpp runs this function through `cmake -P` with
# every mapping below; keep the two in step.
function(lwf_debian_package_arch out_var processor)
    if(processor STREQUAL "x86_64" OR processor STREQUAL "amd64")
        set(${out_var} "amd64" PARENT_SCOPE)
    elseif(processor STREQUAL "aarch64" OR processor STREQUAL "arm64")
        set(${out_var} "arm64" PARENT_SCOPE)
    else()
        message(FATAL_ERROR
            "Unsupported CMAKE_SYSTEM_PROCESSOR '${processor}' for .deb packaging: "
            "Local WisperFlow packages only x86_64/amd64 (-> amd64) and "
            "aarch64/arm64 (-> arm64). Build on a supported architecture, or "
            "set CMAKE_SYSTEM_PROCESSOR to one of those in the toolchain file.")
    endif()
endfunction()
