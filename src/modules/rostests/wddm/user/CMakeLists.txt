
add_executable(wddmgpu_test EXCLUDE_FROM_ALL
    borderless.c
    client.c
    colors.c
    components.c
    display.c
    engine.c
    gpu.c
    memory.c
    remapping.c
    restart.c
    start.c
    taskbars.c
    testlist.c
    virtual.c)

target_link_libraries(wddmgpu_test wine)
set_module_type(wddmgpu_test win32cui)
add_importlibs(wddmgpu_test d3d11 dxgi newdev setupapi cfgmgr32 dwmapi gdi32 user32 msvcrt kernel32 ntdll)
