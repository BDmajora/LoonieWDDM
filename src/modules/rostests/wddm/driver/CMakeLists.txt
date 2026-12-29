
add_library(wddmgpu MODULE EXCLUDE_FROM_ALL
    device.c
    display.c
    fence.c
    flipqueue.c
    hwqueue.c
    mmu.c
    render.c
    trace.c)

set_module_type(wddmgpu kernelmodedriver)
target_link_libraries(wddmgpu displib ${PSEH_LIB})
add_importlibs(wddmgpu ntoskrnl hal)
