
spec2def(wddmgpu_um.dll wddmgpu_um.spec)

add_library(wddmgpu_um MODULE EXCLUDE_FROM_ALL
    umd.c
    ${CMAKE_CURRENT_BINARY_DIR}/wddmgpu_um.def)

set_module_type(wddmgpu_um win32dll)
add_importlibs(wddmgpu_um user32 msvcrt kernel32)
add_dependencies(wddmgpu_um psdk)
