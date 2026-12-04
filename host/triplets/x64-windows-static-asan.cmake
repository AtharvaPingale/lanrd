# Like x64-windows-static, but every dependency is compiled with AddressSanitizer.
# MSVC refuses to link ASan objects with non-ASan C++ libraries ("mismatch detected for
# 'annotate_vector'"), so the windows-asan and windows-fuzz presets need instrumented deps.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_C_FLAGS "/fsanitize=address")
set(VCPKG_CXX_FLAGS "/fsanitize=address")
# The asan and fuzz presets build RelWithDebInfo, which links the release libraries only.
set(VCPKG_BUILD_TYPE release)
