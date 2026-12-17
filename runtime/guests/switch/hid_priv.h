/**
 * @file hid_priv.h
 * @brief What the hid service files share: the device core that owns the
 * shared memory, the npad configuration and the update thread.
 */
#ifndef RELIFT_HID_PRIV_H
#define RELIFT_HID_PRIV_H

#include <relift/ports.h>
#include "hid.h"
#include <relift/mouse.h>
#include "services.h"

/** @brief Hid result codes (module 202). */
#define HID_RESULT_INVALID_NPAD_DEVICE_TYPE RL_MAKE_RESULT(202, 122)
#define HID_RESULT_INVALID_NPAD_ID_TYPE RL_MAKE_RESULT(202, 123)
#define HID_RESULT_INVALID_DEVICE_INDEX RL_MAKE_RESULT(202, 124)
#define HID_RESULT_INVALID_BUFFER_SIZE RL_MAKE_RESULT(202, 131)
/** @brief Irsensor result codes (module 205). */
#define IRS_RESULT_INVALID_CAMERA_HANDLE RL_MAKE_RESULT(205, 204)
#define IRS_RESULT_INVALID_BUFFER_SIZE RL_MAKE_RESULT(205, 207)
#define IRS_RESULT_NPAD_ID_OUT_OF_RANGE RL_MAKE_RESULT(205, 709)

/** @brief Npad ids as a guest sends them. */
enum {
    HID_ID_PLAYER1 = 0,
    HID_ID_PLAYER8 = 7,
    HID_ID_UNKNOWN = 16,
    HID_ID_HANDHELD = 32
};

/** @brief A slot value that is no npad. */
#define HID_SLOT_NONE 0xFFFFu

/** @brief Npad slot (0 to 9) of a guest npad id; false when the id is not valid. */
bool hid_slot_from_id(uint32_t id, uint32_t *slot);
/** @brief Npad id of a slot. */
uint32_t hid_id_from_slot(uint32_t slot);

/** @brief Returns the shared memory (creating it and starting the update thread on first use), with a new reference for the caller; NULL when out of memory. */
hos_shmem *hid_core_open(void);
/** @brief The npad button bits (HID_BTN_*, sticks as directions) the bound inputs of a player give in a snapshot. */
uint64_t hid_core_pad_buttons(uint32_t player, const rl_input_snapshot *s);
/** @brief Registers hid:sys, hid:dbg, irs and irs:sys. */
void hid_sys_install(void);
/** @brief Drops all state; called by the install function at rl_hos_init. */
void hid_core_reset(void);

/** @brief Devices that a guest activates. */
enum hid_device {
    HID_DEV_DEBUG_PAD,
    HID_DEV_TOUCH,
    HID_DEV_MOUSE,
    HID_DEV_DEBUG_MOUSE,
    HID_DEV_KEYBOARD,
    HID_DEV_NPAD
};

/** @brief Activates a device and fills its ring with 17 current entries. */
void hid_core_activate(enum hid_device d);

/** @brief Supported style set. */
void hid_core_set_styles(uint32_t styles);
uint32_t hid_core_styles(void);
/** @brief Replaces the supported npad ids. */
void hid_core_set_players(const uint32_t *ids, uint32_t n);
/** @brief True when the slot is among the supported ids. */
bool hid_core_player_supported(uint32_t slot);
/** @brief The npad style (HID_STYLE_*) slot reports now, 0 when it has none (no controller there). */
uint32_t hid_core_npad_style(uint32_t slot);
/** @brief Joy hold type. */
void hid_core_set_joy_hold(uint64_t hold);
uint64_t hid_core_joy_hold(void);
/** @brief Joy assignment mode of a slot (0 dual, 1 single). */
void hid_core_set_assignment(uint32_t slot, uint32_t mode);
/** @brief Style update event of a slot (borrowed, not referenced); NULL when out of memory. */
hos_revent *hid_core_style_event(uint32_t slot);
/** @brief Applet footer ui type of a slot (0 without shared memory). */
uint8_t hid_core_footer_type(uint32_t slot);
/** @brief Last vibration values per slot and position, in/out (4 floats). */
void hid_core_set_vibration(uint32_t slot, uint32_t position, const float v[4]);
void hid_core_get_vibration(uint32_t slot, uint32_t position, float v[4]);

/**
 * @name The Switch 2 Joy-Con mouse (srv_hid_mouse.c): IHidServer 3110-3113 (Jcms) and 3130-3143 (Nmouse).
 * @{
 */
rl_result hid_initialize_jcms(rl_ipc_req *r);
rl_result hid_finalize_jcms(rl_ipc_req *r);
rl_result hid_start_jcms(rl_ipc_req *r);
rl_result hid_stop_jcms(rl_ipc_req *r);
rl_result hid_initialize_nmouse(rl_ipc_req *r);
rl_result hid_finalize_nmouse(rl_ipc_req *r);
rl_result hid_set_ranges(rl_ipc_req *r);
rl_result hid_get_ranges(rl_ipc_req *r);
rl_result hid_set_movement_area(rl_ipc_req *r);
rl_result hid_enable_showing_cursor(rl_ipc_req *r);
rl_result hid_button_config_left(rl_ipc_req *r);
rl_result hid_button_config_right(rl_ipc_req *r);
rl_result hid_button_config_standard(rl_ipc_req *r);
rl_result hid_set_merged_source_types(rl_ipc_req *r);
rl_result hid_set_pointer_position(rl_ipc_req *r);
rl_result hid_enable_pointer(rl_ipc_req *r);
rl_result hid_restrict_pointer(rl_ipc_req *r);
/** @brief Synchronous manual tick test seams; callbacks run under the HID core lock, outside the mouse locks. */
typedef void (*hid_tick_hook)(void *);
void hid_update_with_hooks(hid_tick_hook dequeued, hid_tick_hook delivered, void *arg);
/** @brief Frozen once per tick; all publishers, including the Npad prefill, receive it read-only. */
typedef struct hid_tick {
    rl_input_snapshot input;
    rl_mouse_hid_state mouse;
    enum { HID_RAIL_NONE, HID_RAIL_LEFT, HID_RAIL_RIGHT } rail;
} hid_tick;
bool hid_snapshot(const rl_input_hid_source *source, bool consume, hid_tick *tick);
void hid_nmouse_update(const hid_tick *tick);
/** @brief Maps host pointer button bits to the Switch mouse ABI. */
uint32_t hid_mouse_buttons(uint32_t buttons);
/** @brief Whether the classic mouse (ActivateMouse) is active, for the pointer capture. */
void hid_mouse_set_classic(bool active);
/** @brief Drops the Joy-Con mouse state; called with hid_core_reset. */
void hid_mouse_reset(void);
/** @} */

/** @brief The native ports of the Switch (generated: ports_gen.c). */
extern const rl_port_decl rl_switch_ports[];
extern const uint32_t rl_switch_ports_count;
/** @brief The on-screen controller's port (touchpad.h), declared when the run uses it. */
extern const rl_port_decl rl_switch_ports_touchpad[];
/** @brief Number of entries of rl_switch_ports_touchpad. */
extern const uint32_t rl_switch_ports_touchpad_count;
struct rl_touchpad_guest;
/** @brief The Switch on-screen controller layouts. */
const struct rl_touchpad_guest *rl_switch_touchpad(void);

#endif
