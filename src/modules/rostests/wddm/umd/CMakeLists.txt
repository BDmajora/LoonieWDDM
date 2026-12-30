
spec2def(wddmgpu_um.dll wddmgpu_um.spec)

add_library(wddmgpu_um MODULE EXCLUDE_FROM_ALL
    umd.c
    umd12.c
    ${CMAKE_CURRENT_BINARY_DIR}/wddmgpu_um.def)

remove_definitions(-DD3D_UMD_INTERFACE_VERSION=${REACTOS_WDDM_EFFECTIVE_UMD_INTERFACE_VERSION})
set_source_files_properties(umd.c PROPERTIES COMPILE_DEFINITIONS D3D_UMD_INTERFACE_VERSION=${REACTOS_WDDM_EFFECTIVE_UMD_INTERFACE_VERSION})
set_source_files_properties(umd12.c PROPERTIES COMPILE_DEFINITIONS D3D_UMD_INTERFACE_VERSION=0x11000)
set_module_type(wddmgpu_um win32dll)
add_importlibs(wddmgpu_um user32 msvcrt kernel32)
add_dependencies(wddmgpu_um psdk)
