# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     DirectX graphics kernel host regression tests
# COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>

add_executable(v3d42_ct1_test v3d42-ct1-test.c)
add_test(NAME dxgkrnl.v3d42_ct1 COMMAND v3d42_ct1_test)
add_executable(v3d42_phase_test v3d42-phase-test.c)
add_test(NAME dxgkrnl.v3d42_phase COMMAND v3d42_phase_test)
add_executable(v3d42_tfu_test v3d42-tfu-test.c)
add_test(NAME dxgkrnl.v3d42_tfu COMMAND v3d42_tfu_test)
add_executable(v3d42_scanout_test v3d42-scanout-test.c)
add_test(NAME dxgkrnl.v3d42_scanout COMMAND v3d42_scanout_test)
add_executable(v3d42_vidpn_test v3d42-vidpn-test.c)
add_test(NAME dxgkrnl.v3d42_vidpn COMMAND v3d42_vidpn_test)
host_c_test(NAME dxgkrnl.extended_outputs SOURCE t_extended_outputs.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.off_desktop_mode SOURCE t_off_desktop_mode.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.gamma_ramps SOURCE t_gamma_ramps.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.child_status SOURCE t_child_status.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.children_at_start SOURCE t_children_at_start.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.source_display_surfaces SOURCE t_source_display_surfaces.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.removed_desktop_memory SOURCE t_removed_desktop_memory.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.primary_placement SOURCE t_primary_placement.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.invalid_memory_ranges SOURCE t_invalid_memory_ranges.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/vidmm_worker_drain_core.c)
host_c_test(NAME dxgkrnl.softgpu_display_off SOURCE t_softgpu_display_off.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.softgpu_screen_given_up SOURCE t_softgpu_screen_given_up.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.map_memory SOURCE t_map_memory.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.first_frame_visible SOURCE t_first_frame.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.flip_source_size SOURCE t_flip_source_size.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.detached_ownership SOURCE t_detached_ownership.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.ownable_sources SOURCE t_ownable_sources.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.unlit_frames SOURCE t_unlit_frames.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.stopping_page_tables SOURCE t_stopping_page_tables.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.process_sync_objects SOURCE t_process_sync_objects.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/context_sync.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/context_sync_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync_wait_core.c)
host_c_test(NAME dxgkrnl.redirection_placement SOURCE t_redirection_placement.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.window_blt_open SOURCE t_window_blt_open.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.desktop_settings SOURCE t_desktop_settings.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.scheduler_preemption SOURCE t_scheduler_preemption.c COMPONENT dxgmms2)
host_c_test(NAME dxgkrnl.fence_watermark SOURCE t_fence_watermark.c COMPONENT dxgmms2)
host_c_test(NAME dxgkrnl.hardware_queues SOURCE t_hardware_queues.c COMPONENT dxgmms2)
host_c_test(NAME dxgkrnl.hwqueue_rules SOURCE t_hwqueue_rules.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.flip_queue_rules SOURCE t_flip_queue_rules.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.node_power SOURCE t_node_power.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.remap SOURCE t_remap.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.segment_space SOURCE t_segment_space.c COMPONENT dxgmms2
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c)
host_c_test(NAME dxgkrnl.resource_search SOURCE t_resource_search.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.page_tables SOURCE t_page_tables.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.map_alignment SOURCE t_map_alignment.c COMPONENT dxgkrnl
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/gpuva_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c)
host_c_test(NAME dxgkrnl.page_table_pool SOURCE t_page_table_pool.c COMPONENT dxgkrnl
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/gpuva_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c)
host_c_test(NAME dxgkrnl.client_reset_wait SOURCE t_client_reset_wait.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.process_during_reset SOURCE t_process_during_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.backing_prepare SOURCE t_backing_prepare.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.moved_mappings SOURCE t_moved_mappings.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.shared_mappings SOURCE t_shared_mappings.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.shared_owner SOURCE t_shared_owner.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.present_destroy SOURCE t_present_destroy.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.dma_fault SOURCE t_dma_fault.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.hw_queue_page_fault SOURCE t_hw_queue_page_fault.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.feature_answers SOURCE t_feature_answers.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.preempted_fence SOURCE t_preempted_fence.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c)
host_c_test(NAME dxgkrnl.same_device_handle SOURCE t_same_device_handle.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.released_sources SOURCE t_released_sources.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.lent_source SOURCE t_lent_source.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.driver_start_rules SOURCE t_driver_start_rules.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.primary_size SOURCE t_primary_size.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.listed_timings SOURCE t_listed_timings.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.turned_desktop SOURCE t_turned_desktop.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.affected_source SOURCE t_affected_source.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.joint_arrivals SOURCE t_joint_arrivals.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.eviction_victim SOURCE t_eviction_victim.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/submit_reservation_core.c)
host_c_test(NAME dxgkrnl.memory_swap SOURCE t_memory_swap.c COMPONENT dxgkrnl
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/submit_reservation_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/residency_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/memory_gate_core.c)
host_c_test(NAME dxgkrnl.forced_batch_drain SOURCE t_forced_batch_drain.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.stop_evicts_destroyed SOURCE t_stop_evicts_destroyed.c COMPONENT dxgkrnl
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/submit_reservation_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/residency_core.c)
host_c_test(NAME dxgkrnl.destroy_during_monitor_power SOURCE t_destroy_during_monitor_power.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/submit_reservation_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/residency_core.c)
host_c_test(NAME dxgkrnl.stop_shared_handles SOURCE t_stop_shared_handles.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.render_partner SOURCE t_render_partner.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/memory_gate_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/handles.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/gpuva_update.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync_wait_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/device_work_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/present_queue_core.c)
host_c_test(NAME dxgkrnl.context_allocation_backing SOURCE t_context_allocation_backing.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.block_list_memory SOURCE t_block_list_memory.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.render_only_boot_screen SOURCE t_render_only_boot_screen.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.stop_screen_without_firmware SOURCE t_stop_screen_without_firmware.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.stop_screen_targets SOURCE t_stop_screen_targets.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.graphics_power_arrival SOURCE t_graphics_power_arrival.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.power_up_failure SOURCE t_power_up_failure.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.power_down_failure SOURCE t_power_down_failure.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.stopped_program_call SOURCE t_stopped_program_call.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.dependent_engine_reset SOURCE t_dependent_engine_reset.c COMPONENT dxgkrnl LIBS pthread)
host_c_test(NAME dxgkrnl.reset_suffix_terminal SOURCE t_reset_suffix_terminal.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.softgpu_acpi_panel SOURCE t_softgpu_acpi_panel.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.tegradc SOURCE t_tegradc.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.hung_device_fences SOURCE t_hung_device_fences.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/memory_gate_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync_wait_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/device_work_core.c)
host_c_test(NAME dxgkrnl.failed_device_fences SOURCE t_failed_device_fences.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/memory_gate_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/sync_wait_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/device_work_core.c)
host_c_test(NAME dxgkrnl.lost_device_escape SOURCE t_lost_device_escape.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.periodic_fence_level SOURCE t_periodic_fence_level.c COMPONENT dxgkrnl
    SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c)
host_c_test(NAME dxgkrnl.address_space_idle SOURCE t_address_space_idle.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.submit_during_reset SOURCE t_submit_during_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.empty_submission SOURCE t_empty_submission.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.removed_handles SOURCE t_removed_handles.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.reset_end_kick SOURCE t_reset_end_kick.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.flip_during_reset SOURCE t_flip_during_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.flip_old_mode SOURCE t_flip_old_mode.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.immediate_flips SOURCE t_immediate_flips.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.destroy_during_reset SOURCE t_destroy_during_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.engine_reset_wait SOURCE t_engine_reset_wait.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.destroy_allocation_reset SOURCE t_destroy_allocation_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.hung_device_work SOURCE t_hung_device_work.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.closed_device_reset SOURCE t_closed_device_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.cancel_device_packets SOURCE t_cancel_device_packets.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.failed_aperture_map SOURCE t_failed_aperture_map.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.aperture_page_tables SOURCE t_aperture_page_tables.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.failed_device_paging SOURCE t_failed_device_paging.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.exiting_process_gate SOURCE t_exiting_process_gate.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.gpuva_update_queue SOURCE t_gpuva_update_queue.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.gpuva_update_fence SOURCE t_gpuva_update_fence.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.gpuva_update_freed SOURCE t_gpuva_update_freed.c COMPONENT dxgkrnl
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/gpuva_update.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/gpuva_core.c
                    ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/object_core.c)
host_c_test(NAME dxgkrnl.gpuva_update_failures SOURCE t_gpuva_update_failures.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.paging_fence_node SOURCE t_paging_fence_node.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.open_resource_reset SOURCE t_open_resource_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.vram_cpu_cache SOURCE t_vram_cpu_cache.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.tdr_hung_device SOURCE t_tdr_hung_device.c COMPONENT dxgkrnl
            SOURCES ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/dxgkrnl/vidsch.c)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME dxgkrnl.flip_recovery COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/flip-recovery-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.vidmm_deadline COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/vidmm-deadline-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.graphics_trace COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/graphics-trace-test.py
        ${REACTOS_HOST_SOURCE_ROOT})
    add_test(NAME dxgkrnl.create_handle COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dxgkrnl-create-handle-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.timed_operation COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/timed-operation-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.scheduler_wrap COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scheduler-wrap-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.paging_bringup COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dxgkrnl-paging-bringup-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.display_mode_index COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/display-mode-index-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.present_user_lock COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/present-user-lock-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.mode_change_primary COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/mode-change-primary-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.paging_pool_retire COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/paging-pool-retire-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.page_table_batch_split COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/page-table-batch-split-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.scanout_mpo3_sync COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scanout-mpo3-sync-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.scanout_flip_queue COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scanout-flip-queue-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.mode_scanout_pin COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/mode-scanout-pin-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.paging_patch_once COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/paging-patch-once-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.paging_publication COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/paging-publication-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
    add_test(NAME dxgkrnl.paging_wait_order COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/paging-wait-order-test.py
        --root ${REACTOS_HOST_SOURCE_ROOT} --cc ${CMAKE_C_COMPILER})
endif()
