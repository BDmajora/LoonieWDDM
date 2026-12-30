host_c_test(NAME pci.registry_type SOURCE t_registry_type.c COMPONENT pci)
host_c_test(NAME pci.resizable_bar SOURCE t_resizable_bar.c COMPONENT pci)
host_c_test(NAME pci.express_state SOURCE t_express_state.c COMPONENT pci)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME pci.boot_resource_window COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/boot-resource-window-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
endif()
host_c_test(NAME pci.pdo_properties SOURCE t_pdo_properties.c COMPONENT pci)

# pci.pdo_power_restart compiles the power-sequencing translation unit against
# a kernel shim and drives the restart-time wake against an emulated PCI
# configuration space whose D-state transitions complete asynchronously.
add_executable(pci_pdo_power_restart t_pdo_power_restart.c)
target_include_directories(pci_pdo_power_restart PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/pdopwshim
    ${REACTOS_HOST_SOURCE_ROOT}/drivers/bus/pci)
target_compile_options(pci_pdo_power_restart PRIVATE -fms-extensions -fshort-wchar -fgnu89-inline -w)
add_test(NAME pci.pdo_power_restart COMMAND pci_pdo_power_restart)
