set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PROVIDED_FORTRAN ON)

# Libraries keep source file names in their messages (__FILE__): cut the build folder off them, so the
# binaries don't carry the machine's paths
if(DEFINED BUILDTREES_DIR)
  file(TO_NATIVE_PATH "${BUILDTREES_DIR}" TRIM_DIR)
  set(VCPKG_C_FLAGS "/d1trimfile:${TRIM_DIR}")
  set(VCPKG_CXX_FLAGS "/d1trimfile:${TRIM_DIR}")
endif()
