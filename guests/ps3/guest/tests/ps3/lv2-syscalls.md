# PS3 LV2 syscall coverage

Status: 2026-12-07, lane ps3. Source: psdevwiki, "LV2 Functions and Syscalls" (page revision oldid 78585, read 2026-12-07): 755 numbered syscalls, 646 with a name, 632 on retail (CEX) firmware. Facts only (numbers, names, signatures, who may call); nothing from RPCS3 code. relift's runtime has no PS3 guest yet (`runtime/guests/ps3` does not exist), so the only syscalls that run today are the 18 the end-to-end test's LV2 shim answers (`cpus/ppc/tests/ps3.rs`); everything else is a plan, not code.

Status words: **modelled** = answered by the test shim and exercised by `hello-spu-simd`; **planned (game surface)** = the runtime implements it in the order `ps3-guest.md` section 3 gives, mechanism named; **planned (stub)** = answered with a fixed value or refusal; **later** = after the first games; **not for games** = root, debug, hypervisor, storage control, test or devices no game calls (relift stops with a report if a game does).

## By group

| Group | Syscalls | modelled | planned (game) | planned (stub) | later | not for games | Mechanism |
|---|---|---|---|---|---|---|---|
| sys_dbg | 89 | 0 | 0 | 0 | 0 | 89 | not for games |
| sys_spu/sys_raw_spu | 85 | 5 | 62 | 0 | 0 | 18 | SPU host threads, local store, MFC (cpus/spu) |
| sys_vm/sys_memory/sys_mmapper | 57 | 2 | 40 | 0 | 0 | 15 | one 4 GiB guest window; 256 MiB main memory budget |
| lv2Fs | 53 | 6 | 47 | 0 | 0 | 0 | host-folder backend: /dev_hdd0, /dev_bdvd, /app_home |
| sys_usbd | 47 | 0 | 0 | 0 | 33 | 14 | not for games |
| sys_prx | 35 | 0 | 28 | 0 | 0 | 7 | game PRX lifted at build time, bound by hash |
| sys_process | 30 | 2 | 18 | 0 | 0 | 10 | loader state; exit, getpid, sdk version, paramsfo |
| sys_net | 27 | 0 | 0 | 0 | 27 | 0 | bsd layer, after the first games |
| sys_sm/sys_ctrl | 25 | 0 | 0 | 0 | 0 | 25 | not for games |
| sys_storage | 24 | 0 | 0 | 0 | 0 | 24 | not for games |
| sys_bluetooth | 22 | 0 | 0 | 0 | 0 | 22 | not for games |
| sys_event | 20 | 0 | 20 | 0 | 0 | 0 | kobj wait queues, event queue and port |
| Bluetooth USB Audio | 19 | 0 | 0 | 0 | 0 | 19 | not for games |
| sys_ppu_thread | 18 | 0 | 15 | 0 | 0 | 3 | host threads on the ksched run token |
| sys_deci3 | 16 | 0 | 0 | 0 | 0 | 16 | not for games |
| sys_hid_manager | 15 | 0 | 0 | 0 | 14 | 1 | not for games |
| sys_ss/sys_get | 15 | 0 | 0 | 15 | 0 | 0 | answered or refused |
| sys_rsx | 14 | 0 | 13 | 0 | 0 | 1 | GCM FIFO in the runtime, Vulkan (through cellGcmSys HLE) |
| sys_trace | 12 | 0 | 0 | 0 | 0 | 12 | not for games |
| sys_game | 11 | 0 | 0 | 7 | 0 | 4 | answered by the loader / stubs |
| USB Bluetooth Audio | 11 | 0 | 0 | 0 | 0 | 11 | not for games |
| sys_config | 10 | 0 | 0 | 10 | 0 | 0 | answered "none" |
| RSX Audio | 10 | 0 | 0 | 0 | 0 | 10 | not for games |
| sys_timer | 9 | 1 | 8 | 0 | 0 | 0 | host clock and wait queues |
| sys_semaphore | 9 | 0 | 9 | 0 | 0 | 0 | kobj wait queues |
| sys_rwlock | 9 | 0 | 9 | 0 | 0 | 0 | kobj wait queues |
| sys_overlay | 9 | 0 | 9 | 0 | 0 | 0 | PRX overlays at load |
| sys_tty | 8 | 1 | 3 | 0 | 0 | 4 | log |
| sys_cond | 6 | 0 | 6 | 0 | 0 | 0 | kobj wait queues |
| sys_interrupt | 5 | 0 | 5 | 0 | 0 | 0 | raw SPU interrupts (rare) |
| sys_lwmutex | 5 | 0 | 5 | 0 | 0 | 0 | kobj wait queues (guest fast path is in sysPrxForUser, HLE) |
| sys_mutex | 5 | 0 | 5 | 0 | 0 | 0 | kobj wait queues |
| sys_time | 5 | 1 | 4 | 0 | 0 | 0 | host monotonic clock at the PS3 time base |
| sys_uart | 4 | 0 | 0 | 0 | 0 | 4 | not for games |
| sys_io | 4 | 0 | 4 | 0 | 0 | 0 | pad, mouse, keyboard through cellPad HLE |
| Bluetooth | 4 | 0 | 0 | 0 | 0 | 4 | not for games |
| sys_lwcond | 3 | 0 | 3 | 0 | 0 | 0 | kobj wait queues |
| sys_gpio | 2 | 0 | 0 | 0 | 0 | 2 | not for games |
| sys_fsw | 2 | 0 | 0 | 0 | 0 | 2 | not for games |
| sys_bdemu | 1 | 0 | 0 | 0 | 0 | 1 | not for games |
| **Total** | **755** | **18** | **313** | **32** | **74** | **318** | |

## Every syscall

| # | Name | Firmware | Caller | Group | relift |
|---|---|---|---|---|---|
| 1 | sys_process_getpid | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 2 | sys_process_wait_for_child | DECR/DEX/CEX | root | sys_process | planned (game surface) |
| 3 | sys_process_exit | DECR/DEX/CEX | any | sys_process | modelled (test shim) |
| 4 | sys_process_get_status | DECR/DEX/CEX | dbg | sys_process | planned (game surface) |
| 5 | sys_process_detach_child | DECR/DEX/CEX | dbg | sys_process | planned (game surface) |
| 6 | (sys_process_create_program_segment) | - | any | sys_process | not for games |
| 7 | (sys_process_destroy_program_segment) | - | any | sys_process | not for games |
| 8 | (sys_process_authenticate_program_segment) | - | any | sys_process | not for games |
| 9 | (sys_process_load_program_segment) | - | any | sys_process | not for games |
| 10 | (sys_process_unload_program_segment) | - | any | sys_process | not for games |
| 11 | (sys_process_find_program_segment) | - | any | sys_process | not for games |
| 12 | sys_process_get_number_of_object | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 13 | sys_process_get_id | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 14 | sys_process_is_spu_lock_line_reservation_address | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 15 | (sys_process_create) | - | any | sys_process | not for games |
| 17 | (sys_process_create_primary_ppu_thread) | - | any | sys_process | not for games |
| 18 | sys_process_getppid | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 19 | sys_process_kill | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 20 | (sys_process_create_primary_ppu_thread_tls) | - | any | sys_process | not for games |
| 21 | _sys_process_spawn | DECR/DEX/CEX | dbg | sys_process | planned (game surface) |
| 22 | sys_process_exit2 | DECR/DEX/CEX | any | sys_process | modelled (test shim) |
| 23 | sys_process_wait_for_child2 | DECR/DEX/CEX | dbg | sys_process | planned (game surface) |
| 24 | (unnamed) | DECR/DEX/CEX | dbg | sys_process | not for games |
| 25 | sys_process_get_sdk_version | DECR/DEX/CEX | root | sys_process | planned (game surface) |
| 26 | _sys_process_exit as well | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 27 | sys_process_spawns_a_self2 | DECR/DEX/CEX | dbg | sys_process | planned (game surface) |
| 28 | _sys_process_get_number_of_object as well kinda | DECR/DEX/CEX | root | sys_process | planned (game surface) |
| 29 | sys_process_get_id as well | DECR/DEX/CEX | root | sys_process | planned (game surface) |
| 30 | _sys_process_get_paramsfo | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 31 | sys_process_get_ppu_guid | DECR/DEX/CEX | any | sys_process | planned (game surface) |
| 41 | sys_ppu_thread_exit | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 42 | (sys_ppu_thread_get_id) | - | any | sys_ppu_thread | not for games |
| 43 | sys_ppu_thread_yield | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 44 | sys_ppu_thread_join | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 45 | sys_ppu_thread_detach | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 46 | sys_ppu_thread_get_join_state | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 47 | sys_ppu_thread_set_priority | DECR/DEX/CEX | dbg | sys_ppu_thread | planned (game surface) |
| 48 | sys_ppu_thread_get_priority | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 49 | sys_ppu_thread_get_stack_information | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 50 | sys_ppu_thread_stop | DECR/DEX/CEX | root | sys_ppu_thread | planned (game surface) |
| 51 | sys_ppu_thread_restart | DECR/DEX/CEX | root | sys_ppu_thread | planned (game surface) |
| 52 | sys_ppu_thread_create | DECR/DEX/CEX | dbg | sys_ppu_thread | planned (game surface) |
| 53 | sys_ppu_thread_start | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 54 | (unnamed) | DECR/DEX/CEX | root | sys_ppu_thread | not for games |
| 55 | (unnamed) | DECR/DEX/CEX | root | sys_ppu_thread | not for games |
| 56 | sys_ppu_thread_rename | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 57 | sys_ppu_thread_recover_page_fault | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 58 | sys_ppu_thread_get_page_fault_context | DECR/DEX/CEX | any | sys_ppu_thread | planned (game surface) |
| 60 | sys_trace_create | DECR/DEX | any | sys_trace | not for games |
| 61 | sys_trace_start | DECR/DEX | any | sys_trace | not for games |
| 62 | sys_trace_stop | DECR/DEX | any | sys_trace | not for games |
| 63 | sys_trace_update_top_index | DECR/DEX | any | sys_trace | not for games |
| 64 | sys_trace_destroy | DECR/DEX | any | sys_trace | not for games |
| 65 | sys_trace_drain | DECR/DEX | any | sys_trace | not for games |
| 66 | sys_trace_attach_process | DECR/DEX | any | sys_trace | not for games |
| 67 | sys_trace_allocate_buffer | DECR/DEX | any | sys_trace | not for games |
| 68 | sys_trace_free_buffer | DECR/DEX | any | sys_trace | not for games |
| 69 | sys_trace_create2 | DECR/DEX | any | sys_trace | not for games |
| 70 | sys_timer_create | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 71 | sys_timer_destroy | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 72 | sys_timer_get_information | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 73 | sys_timer_start | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 74 | sys_timer_stop | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 75 | sys_timer_connect_event_queue | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 76 | sys_timer_disconnect_event_queue | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 77 | sys_trace_create2_in_cbepm | DECR/DEX | any | sys_trace | not for games |
| 78 | sys_trace_ | DECR | any | sys_trace | not for games |
| 80 | sys_interrupt_tag_create | DECR/DEX/CEX | any | sys_interrupt | planned (game surface) |
| 81 | sys_interrupt_tag_destroy | DECR/DEX/CEX | any | sys_interrupt | planned (game surface) |
| 82 | sys_event_flag_create | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 83 | sys_event_flag_destroy | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 84 | sys_interrupt_thread_establish | DECR/DEX/CEX | any | sys_interrupt | planned (game surface) |
| 85 | sys_event_flag_wait | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 86 | sys_event_flag_trywait | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 87 | sys_event_flag_set | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 88 | sys_interrupt_thread_eoi | DECR/DEX/CEX | any | sys_interrupt | planned (game surface) |
| 89 | sys_interrupt_thread_disestablish | DECR/DEX/CEX | any | sys_interrupt | planned (game surface) |
| 90 | sys_semaphore_create | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 91 | sys_semaphore_destroy | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 92 | sys_semaphore_wait | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 93 | sys_semaphore_trywait | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 94 | sys_semaphore_post | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 95 | _sys_lwmutex_create | DECR/DEX/CEX | any | sys_lwmutex | planned (game surface) |
| 96 | _sys_lwmutex_destroy | DECR/DEX/CEX | any | sys_lwmutex | planned (game surface) |
| 97 | _sys_lwmutex_lock | DECR/DEX/CEX | any | sys_lwmutex | planned (game surface) |
| 98 | _sys_lwmutex_unlock | DECR/DEX/CEX | any | sys_lwmutex | planned (game surface) |
| 99 | _sys_lwmutex_trylock | DECR/DEX/CEX | any | sys_lwmutex | planned (game surface) |
| 100 | sys_mutex_create | DECR/DEX/CEX | any | sys_mutex | planned (game surface) |
| 101 | sys_mutex_destroy | DECR/DEX/CEX | any | sys_mutex | planned (game surface) |
| 102 | sys_mutex_lock | DECR/DEX/CEX | any | sys_mutex | planned (game surface) |
| 103 | sys_mutex_trylock | DECR/DEX/CEX | any | sys_mutex | planned (game surface) |
| 104 | sys_mutex_unlock | DECR/DEX/CEX | any | sys_mutex | planned (game surface) |
| 105 | sys_cond_create | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 106 | sys_cond_destroy | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 107 | sys_cond_wait | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 108 | sys_cond_signal | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 109 | sys_cond_signal_all | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 110 | sys_cond_signal_to | DECR/DEX/CEX | any | sys_cond | planned (game surface) |
| 111 | _sys_lwcond_create | DECR/DEX/CEX | any | sys_lwcond | planned (game surface) |
| 112 | _sys_lwcond_destroy | DECR/DEX/CEX | any | sys_lwcond | planned (game surface) |
| 113 | _sys_lwcond_queue_wait | DECR/DEX/CEX | any | sys_lwcond | planned (game surface) |
| 114 | sys_semaphore_get_value | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 115 | _sys_lwcond_signal | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 116 | _sys_lwcond_signal_all | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 117 | _sys_lwmutex_unlock2 | DECR/DEX/CEX | any | sys_semaphore | planned (game surface) |
| 118 | sys_event_flag_clear | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 119 | sys_time_get_rtc | DECR/DEX/CEX | root | sys_event | planned (game surface) |
| 120 | sys_rwlock_create | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 121 | sys_rwlock_destroy | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 122 | sys_rwlock_rlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 123 | sys_rwlock_tryrlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 124 | sys_rwlock_runlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 125 | sys_rwlock_wlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 126 | sys_rwlock_trywlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 127 | sys_rwlock_wunlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 128 | sys_event_queue_create | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 129 | sys_event_queue_destroy | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 130 | sys_event_queue_receive | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 131 | sys_event_queue_tryreceive | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 132 | sys_event_flag_cancel | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 133 | sys_event_queue_drain | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 134 | sys_event_port_create | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 135 | sys_event_port_destroy | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 136 | sys_event_port_connect_local | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 137 | sys_event_port_disconnect | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 138 | sys_event_port_send | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 139 | sys_event_flag_get | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 140 | sys_event_port_connect_ipc | DECR/DEX/CEX | any | sys_event | planned (game surface) |
| 141 | sys_timer_usleep | DECR/DEX/CEX | any | sys_timer | modelled (test shim) |
| 142 | sys_timer_sleep | DECR/DEX/CEX | any | sys_timer | planned (game surface) |
| 143 | sys_time_set_timezone | DECR/DEX/CEX | root | sys_time | planned (game surface) |
| 144 | sys_time_get_timezone | DECR/DEX/CEX | any | sys_time | planned (game surface) |
| 145 | sys_time_get_current_time | DECR/DEX/CEX | any | sys_time | modelled (test shim) |
| 146 | sys_time_set_current_time | DECR/DEX/CEX | root | sys_time | planned (game surface) |
| 147 | sys_time_get_timebase_frequency | DECR/DEX/CEX | any | sys_time | planned (game surface) |
| 148 | sys_rwlock_trywlock | DECR/DEX/CEX | any | sys_rwlock | planned (game surface) |
| 150 | sys_raw_spu_create_interrupt_tag | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 151 | sys_raw_spu_set_int_mask | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 152 | sys_raw_spu_get_int_mask | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 153 | sys_raw_spu_set_int_stat | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 154 | sys_raw_spu_get_int_stat | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 155 | sys_spu_image_get_information | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 156 | sys_spu_image_open | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 157 | sys_spu_image_import | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 158 | sys_spu_image_close | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 159 | sys_spu_image_get_segments | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 160 | sys_raw_spu_create | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 161 | sys_raw_spu_destroy | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 163 | sys_raw_spu_read_puint_mb | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 165 | sys_spu_thread_get_exit_status | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 166 | sys_spu_thread_set_argument | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 167 | sys_spu_thread_group_start_on_exit | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 169 | sys_spu_initialize | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | modelled (test shim) |
| 170 | sys_spu_thread_group_create | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | modelled (test shim) |
| 171 | sys_spu_thread_group_destroy | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 172 | sys_spu_thread_initialize | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | modelled (test shim) |
| 173 | sys_spu_thread_group_start | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | modelled (test shim) |
| 174 | sys_spu_thread_group_suspend | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 175 | sys_spu_thread_group_resume | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 176 | sys_spu_thread_group_yield | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 177 | sys_spu_thread_group_terminate | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 178 | sys_spu_thread_group_join | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | modelled (test shim) |
| 179 | sys_spu_thread_group_set_priority | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 180 | sys_spu_thread_group_get_priority | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 181 | sys_spu_thread_write_ls | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 182 | sys_spu_thread_read_ls | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 183 | (sys_spu_thread_enqueue_dma) | - | any | sys_spu/sys_raw_spu | not for games |
| 184 | sys_spu_thread_write_snr | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 185 | sys_spu_thread_group_connect_event | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 186 | sys_spu_thread_group_disconnect_event | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 187 | sys_spu_thread_set_spu_cfg | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 188 | sys_spu_thread_get_spu_cfg | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 189 | (sys_spu_thread_read_pu_mb) | - | any | sys_spu/sys_raw_spu | not for games |
| 190 | sys_spu_thread_write_spu_mb | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 191 | sys_spu_thread_connect_event | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 192 | sys_spu_thread_disconnect_event | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 193 | sys_spu_thread_bind_queue | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 194 | sys_spu_thread_unbind_queue | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 196 | sys_raw_spu_set_spu_cfg | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 197 | sys_raw_spu_get_spu_cfg | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 198 | sys_spu_thread_recover_page_fault | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 199 | sys_raw_spu_recover_page_fault | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 200 | (console_putc) | - | any | sys_spu/sys_raw_spu | not for games |
| 201 | (console_getc) | - | any | sys_spu/sys_raw_spu | not for games |
| 202 | (event_create_port) | - | any | sys_spu/sys_raw_spu | not for games |
| 203 | (event_send_locally) | - | any | sys_spu/sys_raw_spu | not for games |
| 209 | (sys_pseudo_fs_read) | - | any | sys_spu/sys_raw_spu | not for games |
| 210 | (sys_pseudo_fs_write) | - | any | sys_spu/sys_raw_spu | not for games |
| 211 | (sys_pseudo_fs_append) | - | any | sys_spu/sys_raw_spu | not for games |
| 212 | (start_debug) | - | any | sys_spu/sys_raw_spu | not for games |
| 213 | (console_write) | - | any | sys_spu/sys_raw_spu | not for games |
| 214 | (sys_pseudo_fs_get_file_size) | - | any | sys_spu/sys_raw_spu | not for games |
| 215 | sys_dbg_mat_set_condition<br>```<br>(logical_console_open)<br>``` | DECR/DEX | any | sys_spu/sys_raw_spu | not for games |
| 216 | sys_dbg_mat_get_condition<br>```<br>(logical_console_close)<br>``` | DECR/DEX | any | sys_spu/sys_raw_spu | not for games |
| 217 | (logical_console_getc) | DECR | dbg | sys_spu/sys_raw_spu | not for games |
| 218 | (logical_console_putc) | DECR | dbg | sys_spu/sys_raw_spu | not for games |
| 219 | (logical_console_flush) | DECR | dbg | sys_spu/sys_raw_spu | not for games |
| 226 | (get_logical_partition_id) | - | any | sys_spu/sys_raw_spu | not for games |
| 230 | sys_isolated_spu_create | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 231 | sys_isolated_spu_destroy | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 232 | sys_isolated_spu_start | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 233 | sys_isolated_spu_create_interrupt_tag | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 234 | sys_isolated_spu_set_int_mask | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 235 | sys_isolated_spu_get_int_mask | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 236 | sys_isolated_spu_set_int_stat | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 237 | sys_isolated_spu_get_int_stat | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 238 | sys_isolated_spu_set_spu_cfg | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 239 | sys_isolated_spu_get_spu_cfg | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 240 | sys_isolated_spu_read_puint_mb | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 244 | sys_spu_thread_group_system_set_next_group | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 245 | sys_spu_thread_group_system_unset_next_group | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 246 | sys_spu_thread_group_system_set_switch_group | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 247 | sys_spu_thread_group_system_unset_switch_group | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 248 | sys_spu_thread_group.... | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 249 | sys_spu_thread_group.... | DECR/DEX/CEX | root | sys_spu/sys_raw_spu | planned (game surface) |
| 250 | sys_spu_thread_group_set_cooperative_victims | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 251 | sys_spu_thread_group_connect_event_all_threads | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 252 | sys_spu_thread_group_disconnect_event_all_threads | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 253 | sys_spu_thread_group_get_cooperative_information | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 254 | sys_spu_thread_group_log | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 260 | sys_spu_image_open_by_fd | DECR/DEX/CEX | any | sys_spu/sys_raw_spu | planned (game surface) |
| 300 | sys_vm_memory_map | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 301 | sys_vm_unmap | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 302 | sys_vm_append_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 303 | sys_vm_return_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 304 | sys_vm_lock | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 305 | sys_vm_unlock | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 306 | sys_vm_touch | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 307 | sys_vm_flush | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 308 | sys_vm_invalidate | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 309 | sys_vm_store | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 310 | sys_vm_sync | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 311 | sys_vm_test | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 312 | sys_vm_get_statistics | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 313 | diff sys_vm_memory_map | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 314 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 315 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 324 | sys_memory_container_create | DECR/DEX/CEX | dbg | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 325 | sys_memory_container_destroy | DECR/DEX/CEX | dbg | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 326 | sys_mmapper_allocate_fixed_address | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 327 | sys_mmapper_enable_page_fault_notification | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 328 | sys_mmapper_allocate_shared_memory_from_container_ext | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 329 | sys_mmapper_free_shared_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 330 | sys_mmapper_allocate_address | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 331 | sys_mmapper_free_address | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 332 | sys_mmapper_allocate_shared_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 333 | sys_mmapper_set_shared_memory_flag | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 334 | sys_mmapper_map_shared_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 335 | sys_mmapper_unmap_shared_memory | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 336 | sys_mmapper_change_address_access_right | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 337 | sys_mmapper_search_and_map | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 338 | sys_mmapper_get_shared_memory_attribute | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 339 | sys_mmapper_allocate_shared_memory_ext | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 340 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 341 | _sys_memory_container_create | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 342 | sys_memory_container_destroy | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 343 | sys_memory_container_get_size | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 344 | sys_memory_budget_set | - | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 345 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 346 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 347 | (sys_mmapper_map_mmio_area) | - | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 348 | sys_memory_allocate | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | modelled (test shim) |
| 349 | sys_memory_free | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 350 | sys_memory_allocate_from_container | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 351 | sys_memory_get_page_attribute | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 352 | sys_memory_get_user_memory_size | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | modelled (test shim) |
| 353 | sys_memory_get_user_memory_stat | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 354 | (unnamed) | DECR/DEX/CEX | root | sys_vm/sys_memory/sys_mmapper | not for games |
| 355 | (unnamed) | DECR/DEX/CEX | root | sys_vm/sys_memory/sys_mmapper | not for games |
| 356 | sys_memory_allocate_colored | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 357 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 358 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 359 | (sys_mmapper_unmap_mmio_area) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 360 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 361 | sys_memory_allocate_from_container_colored | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 362 | sys_mmapper_allocate_memory_from_container | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | planned (game surface) |
| 363 | (unnamed) | DECR/DEX/CEX | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 364 | (unnamed) | DECR | any | sys_vm/sys_memory/sys_mmapper | not for games |
| 367 | sys_uart_initialize | DECR/DEX/CEX | root | sys_uart | not for games |
| 368 | sys_uart_receive | DECR/DEX/CEX | root | sys_uart | not for games |
| 369 | sys_uart_send | DECR/DEX/CEX | root | sys_uart | not for games |
| 370 | sys_uart_get_params | DECR/DEX/CEX | root | sys_uart | not for games |
| 372 | sys_game_watchdog_start | DECR/DEX/CEX | any | sys_game | planned (stub) |
| 373 | sys_game_watchdog_stop | DECR/DEX/CEX | any | sys_game | planned (stub) |
| 374 | sys_game_watchdog_clear | DECR/DEX/CEX | any | sys_game | planned (stub) |
| 375 | sys_game_set_system_sw_version | DECR/DEX/CEX | root | sys_game | planned (stub) |
| 376 | sys_game_get_system_sw_version | DECR/DEX/CEX | root | sys_game | planned (stub) |
| 377 | sys_sm_set_shop_mode | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 378 | sys_sm_get_ext_event2 | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 379 | sys_sm_shutdown | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 380 | sys_sm_get_params | DECR/DEX/CEX | dbg | sys_sm/sys_ctrl | not for games |
| 381 | sys_sm_get_inter_lpar_parameter | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 382 | sys_sm_initialize | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 383 | sys_game_get_temperature | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 384 | sys_sm_get_tzpb | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 385 | sys_sm_request_led | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 386 | sys_sm_control_led | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 387 | sys_sm_get_system_info | DECR/DEX/CEX | dbg | sys_sm/sys_ctrl | not for games |
| 388 | sys_sm_ring_buzzer_too | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 389 | sys_sm_set_fan_policy | DECR/DEX/CEX | pm | sys_sm/sys_ctrl | not for games |
| 390 | sys_sm_request_error_log | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 391 | sys_sm_request_be_count | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 392 | sys_sm_ring_buzzer | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 393 | sys_sm_get_hw_config | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 394 | sys_sm_request_scversion | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 395 | sys_sm_request_system_event_log | DECR/DEX/CEX | pm | sys_sm/sys_ctrl | not for games |
| 396 | sys_sm_set_rtc_alarm | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 397 | sys_sm_get_rtc_alarm | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 398 | sys_console_write | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 399 | (sys_kernel_test) | - | any | sys_sm/sys_ctrl | not for games |
| 400 | (unnamed) | DECR/DEX/CEX | pm | sys_sm/sys_ctrl | not for games |
| 401 | (unnamed) | DECR/DEX/CEX | root | sys_sm/sys_ctrl | not for games |
| 402 | sys_tty_read | DECR/DEX/CEX | any | sys_tty | planned (game surface) |
| 403 | sys_tty_write | DECR/DEX/CEX | any | sys_tty | modelled (test shim) |
| 404 | (unnamed) | DECR/DEX/CEX | root | sys_tty | not for games |
| 405 | (unnamed) | DECR/DEX/CEX | pm | sys_tty | not for games |
| 406 | (unnamed) | DECR/DEX/CEX | pm | sys_tty | not for games |
| 407 | (unnamed) | DECR/DEX/CEX | pm | sys_tty | not for games |
| 408 | sys_sm_get_tzpb too | DECR/DEX/CEX | pm | sys_tty | planned (game surface) |
| 409 | sys_sm_get_fan_policy | DECR/DEX/CEX | pm | sys_tty | planned (game surface) |
| 410 | sys_game_board_storage_read | DECR/DEX/CEX | any | sys_game | planned (stub) |
| 411 | sys_game_board_storage_write | DECR/DEX/CEX | any | sys_game | planned (stub) |
| 412 | sys_game_get_rtc_status | DECR/DEX | any | sys_game | not for games |
| 413 | (unnamed) | DECR/DEX/CEX | root | sys_game | not for games |
| 414 | (unnamed) | DECR/DEX/CEX | root | sys_game | not for games |
| 415 | (unnamed) | DECR/DEX/CEX | root | sys_game | not for games |
| 450 | sys_overlay_load_module | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 451 | sys_overlay_unload_module | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 452 | sys_overlay_get_module_list | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 453 | sys_overlay_get_module_info | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 454 | sys_overlay_load_module_by_fd | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 455 | sys_overlay_get_module_info2 | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 456 | sys_overlay_get_sdk_version | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 457 | sys_overlay_get_module_dbg_info | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 458 | sys_overlay_get_module_dbg_info too | DECR/DEX/CEX | any | sys_overlay | planned (game surface) |
| 460 | sys_prx_dbg_get_module_id_list | DECR/DEX | root | sys_prx | not for games |
| 461 | sys_prx_get_module_id_by_address | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 462 | (unnamed) | DECR/DEX | any | sys_prx | not for games |
| 463 | sys_prx_load_module_by_fd | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 464 | sys_prx_load_module_on_memcontainer_by_fd | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 465 | sys_prx_load_module_list | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 466 | sys_prx_load_module_list_on_memcontainer | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 467 | sys_prx_get_ppu_guid | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 468 | (unnamed) | DECR/DEX | root | sys_prx | not for games |
| 470 | sys_npdrm_check_ekc | DECR/DEX/CEX | root | sys_prx | planned (game surface) |
| 471 | sys_npdrm_regist_ekc | DECR/DEX/CEX | root | sys_prx | planned (game surface) |
| 472 | (unnamed) | DECR/DEX/CEX | root | sys_prx | not for games |
| 473 | (unnamed) | DECR/DEX/CEX | any | sys_prx | not for games |
| 474 | (unnamed) | DECR/DEX/CEX | any | sys_prx | not for games |
| 475 | sys_npdrm_regist_ekc2 ? | DECR/DEX/CEX | root | sys_prx | planned (game surface) |
| 476 | (unnamed) | DECR/DEX/CEX | root | sys_prx | not for games |
| 480 | sys_prx_load_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 481 | sys_prx_start_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 482 | sys_prx_stop_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 483 | sys_prx_unload_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 484 | sys_prx_register_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 485 | sys_prx_query_module | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 486 | sys_prx_register_library | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 487 | sys_prx_unregister_library | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 488 | sys_prx_link_library | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 489 | sys_prx_unlink_library | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 490 | sys_prx_query_library | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 492 | sys_prx_dbg_get_module_list | DECR/DEX/CEX | dbg | sys_prx | planned (game surface) |
| 493 | sys_prx_dbg_get_module_info | DECR/DEX/CEX | dbg | sys_prx | planned (game surface) |
| 494 | sys_prx_get_module_list | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 495 | sys_prx_get_module_info | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 496 | sys_prx_get_module_id_by_name | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 497 | sys_prx_load_module_on_memcontainer | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 498 | sys_prx_start | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 499 | sys_prx_stop | DECR/DEX/CEX | any | sys_prx | planned (game surface) |
| 500 | sys_hid_manager_open | DECR/DEX/CEX | any | sys_hid_manager | later |
| 501 | sys_hid_manager_close | DECR/DEX/CEX | any | sys_hid_manager | later |
| 502 | sys_hid_manager_read | DECR/DEX/CEX | root | sys_hid_manager | later |
| 503 | sys_hid_manager_ioctl | DECR/DEX/CEX | any | sys_hid_manager | later |
| 504 | sys_hid_manager_map_logical_id_to_port_id | DECR/DEX/CEX | root | sys_hid_manager | later |
| 505 | sys_hid_manager_unmap_logical_id_to_port_id | DECR/DEX/CEX | root | sys_hid_manager | later |
| 506 | sys_hid_manager_add_hot_key_observer | DECR/DEX/CEX | root | sys_hid_manager | later |
| 507 | sys_hid_manager_remove_hot_key_observer | DECR/DEX/CEX | root | sys_hid_manager | later |
| 508 | sys_hid_manager_grab_focus | DECR/DEX/CEX | root | sys_hid_manager | later |
| 509 | sys_hid_manager_release_focus | DECR/DEX/CEX | root | sys_hid_manager | later |
| 510 | sys_hid_manager_check_focus | DECR/DEX/CEX | any | sys_hid_manager | later |
| 511 | sys_hid_manager_set_master_process | DECR/DEX/CEX | root | sys_hid_manager | later |
| 512 | (unnamed) | DECR/DEX/CEX | root | sys_hid_manager | not for games |
| 513 | sys_hid_manager_... | DECR/DEX/CEX | any | sys_hid_manager | later |
| 514 | sys_hid_manager_... | DECR/DEX/CEX | any | sys_hid_manager | later |
| 516 | sys_config_open | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 517 | sys_config_close | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 518 | sys_config_get_service_event | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 519 | sys_config_add_service_listener | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 520 | sys_config_remove_service_listener | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 521 | sys_config_register_service | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 522 | sys_config_unregister_service | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 523 | sys_config_io_event | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 524 | sys_config_register_io_error_listener | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 525 | sys_config_unregister_io_error_listener | DECR/DEX/CEX | any | sys_config | planned (stub) |
| 530 | sys_usbd_initialize | DECR/DEX/CEX | any | sys_usbd | later |
| 531 | sys_usbd_finalize | DECR/DEX/CEX | any | sys_usbd | later |
| 532 | sys_usbd_get_device_list | DECR/DEX/CEX | any | sys_usbd | later |
| 533 | sys_usbd_get_descriptor_size | DECR/DEX/CEX | any | sys_usbd | later |
| 534 | sys_usbd_get_descriptor | DECR/DEX/CEX | any | sys_usbd | later |
| 535 | sys_usbd_register_ldd | DECR/DEX/CEX | any | sys_usbd | later |
| 536 | sys_usbd_unregister_ldd | DECR/DEX/CEX | any | sys_usbd | later |
| 537 | sys_usbd_open_pipe | DECR/DEX/CEX | any | sys_usbd | later |
| 538 | sys_usbd_open_default_pipe | DECR/DEX/CEX | any | sys_usbd | later |
| 539 | sys_usbd_close_pipe | DECR/DEX/CEX | any | sys_usbd | later |
| 540 | sys_usbd_receive_event | DECR/DEX/CEX | any | sys_usbd | later |
| 541 | sys_usbd_detect_event | DECR/DEX/CEX | any | sys_usbd | later |
| 542 | sys_usbd_attach | DECR/DEX/CEX | any | sys_usbd | later |
| 543 | sys_usbd_transfer_data | DECR/DEX/CEX | any | sys_usbd | later |
| 544 | sys_usbd_isochronous_transfer_data | DECR/DEX/CEX | any | sys_usbd | later |
| 545 | sys_usbd_get_transfer_status | DECR/DEX/CEX | any | sys_usbd | later |
| 546 | sys_usbd_get_isochronous_transfer_status | DECR/DEX/CEX | any | sys_usbd | later |
| 547 | sys_usbd_get_device_location | DECR/DEX/CEX | any | sys_usbd | later |
| 548 | sys_usbd_send_event | DECR/DEX/CEX | any | sys_usbd | later |
| 549 | sys_usbd_event_port_send | DECR/DEX/CEX | any | sys_usbd | later |
| 550 | sys_usbd_allocate_memory | DECR/DEX/CEX | any | sys_usbd | later |
| 551 | sys_usbd_free_memory | DECR/DEX/CEX | any | sys_usbd | later |
| 552 | sys_usbd_enable_wake_on? | DECR/DEX/CEX | any | sys_usbd | later |
| 553 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 554 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 555 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 556 | sys_usbd_get_device_speed | DECR/DEX/CEX | any | sys_usbd | later |
| 557 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 558 | sys_usbd_unregister_extra_ldd | DECR/DEX/CEX | any | sys_usbd | later |
| 559 | sys_usbd_register_extra_ldd | DECR/DEX/CEX | any | sys_usbd | later |
| 560 | (sys_usbmass_ioctl) | DECR/DEX/CEX | root | sys_usbd | not for games |
| 561 | (unnamed) | DECR/DEX/CEX | root | sys_usbd | not for games |
| 562 | (unnamed) | DECR/DEX/CEX | root | sys_usbd | not for games |
| 563 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 564 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 565 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 566 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 567 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 568 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 569 | (unnamed) | DECR/DEX/CEX | any | sys_usbd | not for games |
| 570 | sys_pad_ldd_register_controller | DECR/DEX/CEX | any | sys_usbd | later |
| 571 | sys_pad_ldd_unregister_controller | DECR/DEX/CEX | any | sys_usbd | later |
| 572 | sys_pad_ldd_data_insert | DECR/DEX/CEX | any | sys_usbd | later |
| 573 | sys_pad_dbg_ldd_set_data_insert_mode | DECR/DEX/CEX | any | sys_usbd | later |
| 574 | sys_pad_ldd_register_controller | DECR/DEX/CEX | any | sys_usbd | later |
| 575 | sys_pad_ldd_get_port_no | DECR/DEX/CEX | any | sys_usbd | later |
| 577 | sys_pad_manager_.... | DECR/DEX/CEX | rootpm | sys_usbd | later |
| 578 | (unnamed) | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 579 | sys_bluetooth_aud_serial_unk1... | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 580 | (unnamed) | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 581 | (unnamed) | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 582 | (unnamed) | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 583 | sys_bt_read_firmware_version | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 584 | sys_bt_complete_wake_on_host | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 585 | sys_bt_disable_bluetooth | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 586 | sys_bt_enable_bluetooth | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 587 | sys_bt_bccmd | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 588 | sys_bt_read_hq | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 589 | sys_bt_hid_get_remote_status | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 590 | sys_bt_register_controller | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 591 | sys_bt_clear_registered_contoller | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 592 | sys_bt_connect_accept_controller | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 593 | sys_bt_get_local_bdaddress | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 594 | sys_bt_hid_get_data | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 595 | sys_bt_hid_set_report | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 596 | sys_bt_sched_log | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 597 | sys_bt_cancel_connect_accept_controller | DECR/DEX/CEX | any | sys_bluetooth | not for games |
| 598 | (unnamed) | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 599 | (unnamed) | DECR/DEX/CEX | root | sys_bluetooth | not for games |
| 600 | sys_storage_open | DECR/DEX/CEX | root | sys_storage | not for games |
| 601 | sys_storage_close | DECR/DEX/CEX | any | sys_storage | not for games |
| 602 | sys_storage_read | DECR/DEX/CEX | any | sys_storage | not for games |
| 603 | sys_storage_write | DECR/DEX/CEX | any | sys_storage | not for games |
| 604 | sys_storage_send_device_command | DECR/DEX/CEX | any | sys_storage | not for games |
| 605 | sys_storage_async_configure | DECR/DEX/CEX | any | sys_storage | not for games |
| 606 | sys_storage_async_read | DECR/DEX/CEX | any | sys_storage | not for games |
| 607 | sys_storage_async_write | DECR/DEX/CEX | any | sys_storage | not for games |
| 608 | sys_storage_async_cancel | DECR/DEX/CEX | any | sys_storage | not for games |
| 609 | sys_storage_get_device_info | DECR/DEX/CEX | root | sys_storage | not for games |
| 610 | sys_storage_get_device_config | DECR/DEX/CEX | root | sys_storage | not for games |
| 611 | sys_storage_report_devices | DECR/DEX/CEX | root | sys_storage | not for games |
| 612 | sys_storage_configure_medium_event | DECR/DEX/CEX | root | sys_storage | not for games |
| 613 | sys_storage_set_medium_polling_interval | DECR/DEX/CEX | any | sys_storage | not for games |
| 614 | sys_storage_create_region | DECR/DEX/CEX | any | sys_storage | not for games |
| 615 | sys_storage_delete_region | DECR/DEX/CEX | any | sys_storage | not for games |
| 616 | sys_storage_execute_device_command | DECR/DEX/CEX | any | sys_storage | not for games |
| 617 | sys_storage_check_region_acl | DECR/DEX/CEX | any | sys_storage | not for games |
| 618 | sys_storage_set_region_acl | DECR/DEX/CEX | any | sys_storage | not for games |
| 619 | sys_storage_async_send_device_command | DECR/DEX/CEX | any | sys_storage | not for games |
| 620 | (unnamed) | DECR/DEX/CEX | root | sys_storage | not for games |
| 621 | sys_gamepad_ycon_if | DECR/DEX/CEX | any | sys_storage | not for games |
| 622 | sys_storage_get_region_offset | DECR/DEX/CEX | any | sys_storage | not for games |
| 623 | sys_storage_set_emulated_speed | DECR | any | sys_storage | not for games |
| 624 | sys_io_buffer_create | DECR/DEX/CEX | any | sys_io | planned (game surface) |
| 625 | sys_io_buffer_destroy | DECR/DEX/CEX | any | sys_io | planned (game surface) |
| 626 | sys_io_buffer_allocate | DECR/DEX/CEX | any | sys_io | planned (game surface) |
| 627 | sys_io_buffer_free | DECR/DEX/CEX | any | sys_io | planned (game surface) |
| 630 | sys_gpio_set | DECR/DEX/CEX | any | sys_gpio | not for games |
| 631 | sys_gpio_get | DECR/DEX/CEX | any | sys_gpio | not for games |
| 633 | sys_fsw_connect_event | DECR | any | sys_fsw | not for games |
| 634 | sys_fsw_disconnect_event | DECR | any | sys_fsw | not for games |
| 635 | sys_btsetting_if? | DECR/DEX/CEX | root | Bluetooth | not for games |
| 636 | (unnamed) | DECR/DEX/CEX | root | Bluetooth | not for games |
| 637 | (unnamed) | DECR/DEX/CEX | root | Bluetooth | not for games |
| 638 | (unnamed) | DECR/DEX/CEX | root | Bluetooth | not for games |
| 639 | (unnamed) | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 640 | sys_usbbtaudio_initialize | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 641 | sys_usbbtaudio_finalize | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 642 | sys_usbbtaudio_discovery | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 643 | sys_usbbtaudio_cancel_discovery | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 644 | sys_usbbtaudio_pairing | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 645 | sys_usbbtaudio_set_passkey | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 646 | sys_usbbtaudio_connect | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 647 | sys_usbbtaudio_disconnect | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 648 | (unnamed) | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 649 | (unnamed) | DECR/DEX/CEX | any | USB Bluetooth Audio | not for games |
| 650 | sys_rsxaudio_initialize | DECR/DEX/CEX | any | RSX Audio | not for games |
| 651 | sys_rsxaudio_finalize | DECR/DEX/CEX | any | RSX Audio | not for games |
| 652 | sys_rsxaudio_import_shared_memory | DECR/DEX/CEX | any | RSX Audio | not for games |
| 653 | sys_rsxaudio_unimport_shared_memory | DECR/DEX/CEX | any | RSX Audio | not for games |
| 654 | sys_rsxaudio_create_connection | DECR/DEX/CEX | any | RSX Audio | not for games |
| 655 | sys_rsxaudio_close_connection | DECR/DEX/CEX | any | RSX Audio | not for games |
| 656 | sys_rsxaudio_prepare_process | DECR/DEX/CEX | any | RSX Audio | not for games |
| 657 | sys_rsxaudio_start_process | DECR/DEX/CEX | any | RSX Audio | not for games |
| 658 | sys_rsxaudio_stop_process | DECR/DEX/CEX | any | RSX Audio | not for games |
| 659 | sys_rsxaudio_get_dma_param | DECR/DEX/CEX | any | RSX Audio | not for games |
| 666 | sys_rsx_device_open | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 667 | sys_rsx_device_close | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 668 | sys_rsx_memory_allocate | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 669 | sys_rsx_memory_free | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 670 | sys_rsx_context_allocate | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 671 | sys_rsx_context_free | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 672 | sys_rsx_context_iomap | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 673 | sys_rsx_context_iounmap | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 674 | sys_rsx_context_attribute | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 675 | sys_rsx_device_map | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 676 | sys_rsx_device_unmap | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 677 | sys_rsx_attribute<br>```<br>(sys_rsx_audio_setup)<br>``` | DECR/DEX/CEX | any | sys_rsx | planned (game surface) |
| 678 | ```<br>(sys_rsx_audio_queue)<br>``` | DECR/DEX | any | sys_rsx | not for games |
| 679 | ```<br>(sys_rsx_audio_iomap)<br>``` | DECR/DEX/CEX | root | sys_rsx | planned (game surface) |
| 680 | ```<br>(sys_rsx_audio_iounmap?)<br>``` | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 681 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 682 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 683 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 684 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 685 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 686 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 687 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 688 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 689 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 690 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 691 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 692 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 693 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 694 | (unnamed) | DECR/DEX/CEX | any | Bluetooth USB Audio | not for games |
| 695 | (unnamed) | DECR/DEX/CEX | any | Bluetooth USB Audio | not for games |
| 696 | (unnamed) | DECR/DEX/CEX | root | Bluetooth USB Audio | not for games |
| 697 | ```<br>(sys_iosys_infra_test_open)<br>``` | - | any | Bluetooth USB Audio | not for games |
| 698 | ```<br>(sys_iosys_infra_test_execute)<br>``` | - | any | Bluetooth USB Audio | not for games |
| 699 | sys_bdemu_send_command | DECR/DEX | any | sys_bdemu | not for games |
| 700 | sys_net_bnet_accept | DECR/DEX/CEX | any | sys_net | later |
| 701 | sys_net_bnet_bind | DECR/DEX/CEX | any | sys_net | later |
| 702 | sys_net_bnet_connect | DECR/DEX/CEX | any | sys_net | later |
| 703 | sys_net_bnet_getpeername | DECR/DEX/CEX | any | sys_net | later |
| 704 | sys_net_bnet_getsockname | DECR/DEX/CEX | any | sys_net | later |
| 705 | sys_net_bnet_getsockopt | DECR/DEX/CEX | any | sys_net | later |
| 706 | sys_net_bnet_listen | DECR/DEX/CEX | any | sys_net | later |
| 707 | sys_net_bnet_recvfrom | DECR/DEX/CEX | any | sys_net | later |
| 708 | sys_net_bnet_recvmsg | DECR/DEX/CEX | any | sys_net | later |
| 709 | sys_net_bnet_sendmsg | DECR/DEX/CEX | any | sys_net | later |
| 710 | sys_net_bnet_sendto | DECR/DEX/CEX | any | sys_net | later |
| 711 | sys_net_bnet_setsockop | DECR/DEX/CEX | any | sys_net | later |
| 712 | sys_net_bnet_shutdown | DECR/DEX/CEX | any | sys_net | later |
| 713 | sys_net_bnet_socket | DECR/DEX/CEX | any | sys_net | later |
| 714 | sys_net_bnet_close | DECR/DEX/CEX | any | sys_net | later |
| 715 | sys_net_bnet_poll | DECR/DEX/CEX | any | sys_net | later |
| 716 | sys_net_bnet_select | DECR/DEX/CEX | any | sys_net | later |
| 717 | sys_net_open_dump | DECR/DEX/CEX | any | sys_net | later |
| 718 | sys_net_read_dump | DECR/DEX/CEX | any | sys_net | later |
| 719 | sys_net_close_dump | DECR/DEX/CEX | any | sys_net | later |
| 720 | sys_net_write_dump | DECR/DEX/CEX | any | sys_net | later |
| 721 | sys_net_abort | DECR/DEX/CEX | any | sys_net | later |
| 722 | sys_net_infoctl | DECR/DEX/CEX | any | sys_net | later |
| 723 | sys_net_control | DECR/DEX/CEX | any | sys_net | later |
| 724 | sys_net_bnet_ioctl | DECR/DEX/CEX | any | sys_net | later |
| 725 | sys_net_bnet_sysctl | DECR/DEX/CEX | any | sys_net | later |
| 726 | sys_net_eurus_post_command | DECR/DEX/CEX | any | sys_net | later |
| 800 | sys_fs_test | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 801 | sys_fs_open | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 802 | sys_fs_read | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 803 | sys_fs_write | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 804 | sys_fs_close | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 805 | sys_fs_opendir | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 806 | sys_fs_readdir | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 807 | sys_fs_closedir | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 808 | sys_fs_stat | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 809 | sys_fs_fstat | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 810 | sys_fs_link | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 811 | sys_fs_mkdir | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 812 | sys_fs_rename | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 813 | sys_fs_rmdir | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 814 | sys_fs_unlink | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 815 | sys_fs_utime | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 816 | sys_fs_access | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 817 | sys_fs_fcntl | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 818 | sys_fs_lseek | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 819 | sys_fs_fdatasync | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 820 | sys_fs_fsync | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 821 | sys_fs_fget_block_size | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 822 | sys_fs_get_block_size | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 823 | sys_fs_acl_read | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 824 | sys_fs_acl_write | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 825 | sys_fs_lsn_get_cda_size | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 826 | sys_fs_lsn_get_cda | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 827 | sys_fs_lsn_lock | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 828 | sys_fs_lsn_unlock | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 829 | sys_fs_lsn_read | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 830 | sys_fs_lsn_write | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 831 | sys_fs_truncate | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 832 | sys_fs_ftruncate | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 833 | sys_fs_symbolic_link | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 834 | sys_fs_chmod | DECR/DEX/CEX | any | lv2Fs | modelled (test shim) |
| 835 | sys_fs_chown | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 836 | sys_fs_newfs | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 837 | sys_fs_mount | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 838 | sys_fs_unmount | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 839 | sys_fs_sync | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 840 | sys_fs_disk_free | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 841 | sys_fs_get_mount_info_size | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 842 | sys_fs_get_mount_info | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 843 | sys_fs_get_fs_info_size | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 844 | sys_fs_get_fs_info | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 845 | sys_fs_mapped_allocate | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 846 | sys_fs_mapped_free | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 847 | sys_fs_truncate2 | DECR/DEX/CEX | any | lv2Fs | planned (game surface) |
| 860 | syscall_sys_ss_get_cache_of_analog_sunset_flag | DECR/DEX/CEX | AuthID | lv2Fs | planned (game surface) |
| 861 | sys_ss_protected_file_db | DECR/DEX/CEX | root | lv2Fs | planned (game surface) |
| 862 | sys_ss_virtual_trm_manager | DECR/DEX/CEX | root | lv2Fs | planned (game surface) |
| 863 | sys_ss_update_manager | DECR/DEX/CEX | root | lv2Fs | planned (game surface) |
| 864 | sys_ss_sec_hw_framework | DECR/DEX/CEX | dbg | lv2Fs | planned (game surface) |
| 865 | sys_ss_random_number_generator | DECR/DEX/CEX | rootAuthID | sys_ss/sys_get | planned (stub) |
| 866 | sys_ss_secure_rtc | DECR/DEX/CEX | root | sys_ss/sys_get | planned (stub) |
| 867 | sys_ss_appliance_info_manager | DECR/DEX/CEX | root | sys_ss/sys_get | planned (stub) |
| 868 | sys_ss_individual_info_manager | DECR/DEX/CEX | rootdbgAuthID | sys_ss/sys_get | planned (stub) |
| 869 | sys_ss_factory_data_manager | DECR/DEX/CEX | root | sys_ss/sys_get | planned (stub) |
| 870 | sys_ss_get_console_id | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 871 | sys_ss_access_control_engine | DECR/DEX/CEX | dbg | sys_ss/sys_get | planned (stub) |
| 872 | sys_ss_get_open_psid | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 873 | sys_ss_get_cache_of_product_mode | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 874 | sys_ss_get_cache_of_flash_ext_flag | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 875 | sys_ss_get_boot_device | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 876 | sys_ss_disc_access_control | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 877 | sys_ss_~utoken_if | DECR/DEX/CEX | root | sys_ss/sys_get | planned (stub) |
| 878 | sys_ss_ad_sign | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 879 | sys_ss_media_id | DECR/DEX/CEX | any | sys_ss/sys_get | planned (stub) |
| 880 | sys_deci3_open | DECR/DEX | any | sys_deci3 | not for games |
| 881 | sys_deci3_create_event_path | DECR/DEX | any | sys_deci3 | not for games |
| 882 | sys_deci3_close | DECR/DEX | any | sys_deci3 | not for games |
| 883 | sys_deci3_send | DECR/DEX | any | sys_deci3 | not for games |
| 884 | sys_deci3_receive | DECR/DEX | any | sys_deci3 | not for games |
| 885 | sys_deci3_open2 | DECR | any | sys_deci3 | not for games |
| 889 | sys_ | DECR | root | sys_deci3 | not for games |
| 890 | sys_deci3_initialize | - | any | sys_deci3 | not for games |
| 891 | sys_deci3_terminate | - | any | sys_deci3 | not for games |
| 892 | sys_deci3_debug_mode | - | any | sys_deci3 | not for games |
| 893 | sys_deci3_show_status | - | any | sys_deci3 | not for games |
| 894 | sys_deci3_echo_test | - | any | sys_deci3 | not for games |
| 895 | sys_deci3_send_dcmp_packet | - | any | sys_deci3 | not for games |
| 896 | sys_deci3_dump_cp_register | - | any | sys_deci3 | not for games |
| 897 | sys_deci3_dump_cp_buffer | - | any | sys_deci3 | not for games |
| 899 | sys_deci3_test | - | any | sys_deci3 | not for games |
| 900 | sys_dbg_stop_processes | DECR/DEX/CEX | any | sys_dbg | not for games |
| 901 | sys_dbg_continue_processes | DECR/DEX | any | sys_dbg | not for games |
| 902 | sys_dbg_stop_threads | DECR/DEX/CEX | any | sys_dbg | not for games |
| 903 | sys_dbg_continue_threads | DECR/DEX/CEX | any | sys_dbg | not for games |
| 904 | sys_dbg_read_process_memory | DECR/DEX | any | sys_dbg | not for games |
| 905 | sys_dbg_write_process_memory | DECR/DEX | any | sys_dbg | not for games |
| 906 | sys_dbg_read_thread_register | DECR/DEX/CEX | any | sys_dbg | not for games |
| 907 | sys_dbg_write_thread_register | DECR/DEX | any | sys_dbg | not for games |
| 908 | sys_dbg_get_process_list | DECR/DEX | any | sys_dbg | not for games |
| 909 | sys_dbg_get_thread_list | DECR/DEX/CEX | any | sys_dbg | not for games |
| 910 | sys_dbg_get_thread_info | DECR/DEX/CEX | any | sys_dbg | not for games |
| 911 | sys_dbg_spu_thread_read_from_ls | DECR/DEX/CEX | any | sys_dbg | not for games |
| 912 | sys_dbg_spu_thread_write_to_ls | DECR/DEX | any | sys_dbg | not for games |
| 913 | sys_dbg_kill_process | DECR/DEX | any | sys_dbg | not for games |
| 914 | sys_dbg_get_process_info | DECR/DEX/CEX | any | sys_dbg | not for games |
| 915 | sys_dbg_set_run_control_bit_to_spu | DECR/DEX | any | sys_dbg | not for games |
| 916 | sys_dbg_spu_thread_get_exception_cause | DECR/DEX | any | sys_dbg | not for games |
| 917 | sys_dbg_create_kernel_event_queue | DECR/DEX | any | sys_dbg | not for games |
| 918 | sys_dbg_read_kernel_event_queue | DECR/DEX | any | sys_dbg | not for games |
| 919 | sys_dbg_destroy_kernel_event_queue | DECR/DEX | any | sys_dbg | not for games |
| 920 | sys_dbg_get_process_event_ctrl_flag | DECR/DEX | any | sys_dbg | not for games |
| 921 | sys_dbg_set_process_event_cntl_flag | DECR/DEX | any | sys_dbg | not for games |
| 922 | sys_dbg_get_spu_thread_group_event_cntl_flag | DECR/DEX | any | sys_dbg | not for games |
| 923 | sys_dbg_set_spu_thread_group_event_cntl_flag | DECR/DEX | any | sys_dbg | not for games |
| 924 | sys_dbg_get_module_list | DECR/DEX | any | sys_dbg | not for games |
| 925 | sys_dbg_get_raw_spu_list | DECR/DEX | any | sys_dbg | not for games |
| 926 | sys_dbg_initialize_scratch_executable_area | DECR/DEX | any | sys_dbg | not for games |
| 927 | sys_dbg_terminate_scratch_executable_area | DECR/DEX | any | sys_dbg | not for games |
| 928 | sys_dbg_initialize_scratch_data_area | DECR/DEX | any | sys_dbg | not for games |
| 929 | sys_dbg_terminate_scratch_data_area | DECR/DEX | any | sys_dbg | not for games |
| 930 | sys_dbg_get_user_memory_stat | DECR/DEX | any | sys_dbg | not for games |
| 931 | sys_dbg_get_shared_memory_attribute_list | DECR/DEX | any | sys_dbg | not for games |
| 932 | sys_dbg_get_mutex_list | DECR/DEX | any | sys_dbg | not for games |
| 933 | sys_dbg_get_mutex_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 934 | sys_dbg_get_cond_list | DECR/DEX | any | sys_dbg | not for games |
| 935 | sys_dbg_get_cond_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 936 | sys_dbg_get_rwlock_list | DECR/DEX | any | sys_dbg | not for games |
| 937 | sys_dbg_get_rwlock_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 938 | sys_dbg_get_lwmutex_list | DECR/DEX | any | sys_dbg | not for games |
| 939 | sys_dbg_get_address_from_dabr | DECR/DEX | any | sys_dbg | not for games |
| 940 | sys_dbg_set_address_to_dabr | DECR/DEX | any | sys_dbg | not for games |
| 941 | sys_dbg_get_lwmutex_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 942 | sys_dbg_get_event_queue_list | DECR/DEX | any | sys_dbg | not for games |
| 943 | sys_dbg_get_event_queue_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 944 | sys_dbg_initialize_ppu_exception_handler | DECR/DEX/CEX | any | sys_dbg | not for games |
| 945 | sys_dbg_finalize_ppu_exception_handler | DECR/DEX/CEX | dbg | sys_dbg | not for games |
| 946 | sys_dbg_get_semaphore_list | DECR/DEX | any | sys_dbg | not for games |
| 947 | sys_dbg_get_semaphore_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 948 | sys_dbg_get_kernel_thread_list | DECR/DEX | any | sys_dbg | not for games |
| 949 | sys_dbg_get_kernel_thread_info | DECR/DEX | any | sys_dbg | not for games |
| 950 | sys_dbg_get_lwcond_list | DECR/DEX | any | sys_dbg | not for games |
| 951 | sys_dbg_get_lwcond_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 952 | sys_dbg_create_scratch_data_area_ext | DECR/DEX | any | sys_dbg | not for games |
| 953 | sys_dbg_vm_get_page_information | DECR/DEX | any | sys_dbg | not for games |
| 954 | sys_dbg_vm_get_info | DECR/DEX | any | sys_dbg | not for games |
| 955 | sys_dbg_enable_floating_point_enabled_exception | DECR/DEX | any | sys_dbg | not for games |
| 956 | sys_dbg_disable_floating_point_enabled_exception | DECR/DEX | any | sys_dbg | not for games |
| 957 | sys_dbg_get_process_memory_container_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 959 | sys_dbg_(send event flags?) | DECR/DEX/CEX | any | sys_dbg | not for games |
| 960 | sys_control_performance_monitor | DECR | any | sys_dbg | not for games |
| 961 | sys_performance_monitor_hidden | DECR | any | sys_dbg | not for games |
| 962 | sys_performance_monitor_bookmark | DECR | any | sys_dbg | not for games |
| 963 | sys_lv1_pc_trace_create | DECR | any | sys_dbg | not for games |
| 964 | sys_lv1_pc_trace_start | DECR | any | sys_dbg | not for games |
| 965 | sys_lv1_pc_trace_stop | DECR | any | sys_dbg | not for games |
| 966 | sys_lv1_pc_trace_get_status | DECR | any | sys_dbg | not for games |
| 967 | sys_lv1_pc_trace_destroy | DECR | any | sys_dbg | not for games |
| 968 | sys_rsx_trace_ioctl | DECR | any | sys_dbg | not for games |
| 969 | (unnamed) | DECR | any | sys_dbg | not for games |
| 970 | sys_dbg_get_event_flag_list | DECR/DEX | any | sys_dbg | not for games |
| 971 | sys_dbg_get_event_flag_information | DECR/DEX/CEX | any | sys_dbg | not for games |
| 972 | sys_dbg_(send event flags?) | DECR/DEX/CEX | any | sys_dbg | not for games |
| 973 | (unnamed) | DECR/DEX | any | sys_dbg | not for games |
| 974 | (unnamed) | DECR/DEX/CEX | any | sys_dbg | not for games |
| 975 | sys_dbg_read_spu_thread_context2 | DECR/DEX/CEX | any | sys_dbg | not for games |
| 976 | sys_crypto_engine_create | DECR/DEX/CEX | any | sys_dbg | not for games |
| 977 | sys_crypto_engine_destroy | DECR/DEX/CEX | any | sys_dbg | not for games |
| 978 | sys_crypto_engine_hasher_prepare | DECR/DEX/CEX | root | sys_dbg | not for games |
| 979 | sys_crypto_engine_hasher_run | DECR/DEX/CEX | any | sys_dbg | not for games |
| 980 | sys_crypto_engine_hasher_get_hash | DECR/DEX/CEX | any | sys_dbg | not for games |
| 981 | sys_crypto_engine_cipher_prepare | DECR/DEX/CEX | root | sys_dbg | not for games |
| 982 | sys_crypto_engine_cipher_run | DECR/DEX/CEX | any | sys_dbg | not for games |
| 983 | sys_crypto_engine_cipher_get_hash | DECR/DEX/CEX | any | sys_dbg | not for games |
| 984 | sys_crypto_engine_random_generate | DECR/DEX/CEX | any | sys_dbg | not for games |
| 985 | sys_dbg_get_console_type? | DECR/DEX/CEX | root | sys_dbg | not for games |
| 986 | (unnamed) | DECR/DEX/CEX | rootdbg | sys_dbg | not for games |
| 987 | (unnamed) | DECR/DEX/CEX | root | sys_dbg | not for games |
| 988 | sys_dbg_(something)_ppu_exception_handler | CEX | any | sys_dbg | not for games |
| 989 | (unnamed) | DECR/DEX/CEX | any | sys_dbg | not for games |
