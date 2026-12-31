#ifndef AXIOME_AXW_PROTOCOL_H
#define AXIOME_AXW_PROTOCOL_H

/* axiomeOS display server protocol (axw).
   Object-based wire protocol, inspired by Wayland concepts but our own
   design — no Wayland compatibility, no Linux UAPI.
   
   Wire message format (all fields little-endian, u32-aligned):
     offset 0:  u32 sender_object_id   (object the message is to/from)
     offset 4:  u16 opcode             (request or event number)
     offset 6:  u16 size               (total message size in bytes, incl. this header)
     offset 8:  u32 args[0..N]         (opcode-specific arguments)
   
   Object IDs:
     - bit 31 set (0x80000000): server-created global objects (registry, compositor, ...)
     - bit 31 clear: client-created objects (surfaces, buffers, ...)
   
   Transport: /devices/axw-0 character device (one fd per client connection).
   Pixels: shared memory via shm_create/shm_attach (GEM-backed), referenced by
   shmid in axw_shm_create_pool requests. */

#include <stdint.h>
#include <stddef.h>

/* ---- well-known global object IDs (server-created, bit 31 set) ---- */
#define AXW_ID_DISPLAY      0x80000001u
#define AXW_ID_REGISTRY     0x80000002u
#define AXW_ID_COMPOSITOR   0x80000003u
#define AXW_ID_SHM          0x80000004u
#define AXW_ID_SEAT         0x80000005u
#define AXW_ID_OUTPUT       0x80000006u

/* ---- display requests (client -> axw_display) ---- */
#define AXW_DISPLAY_SYNC           0
#define AXW_DISPLAY_GET_REGISTRY   1
#define AXW_DISPLAY_TERMINATE      2

/* ---- registry requests ---- */
#define AXW_REGISTRY_BIND          0

/* ---- compositor requests ---- */
#define AXW_COMPOSITOR_CREATE_SURFACE  0
#define AXW_COMPOSITOR_CREATE_REGION   1

/* ---- shm requests ---- */
#define AXW_SHM_CREATE_POOL            0

/* ---- buffer (client-created) ---- */

/* ---- surface requests (client-created) ---- */
#define AXW_SURFACE_DESTROY            0
#define AXW_SURFACE_ATTACH             1
#define AXW_SURFACE_DAMAGE             2
#define AXW_SURFACE_COMMIT             3
#define AXW_SURFACE_SET_TRANSFORM      4
#define AXW_SURFACE_SET_TITLE          5
#define AXW_SURFACE_SET_FULLSCREEN     6
/* Client -> server: this surface is THE panel (top-bar strip owned by
   the DE panel process, not a decorated window). Server pins it at
   (0,0), replies CONFIGURE {surface_id, scanout_w, TOPBAR_H}, and
   reserves the top strip from window placement. The panel client
   re-attaches taller buffers to show its menu dropdown over windows. */
#define AXW_SURFACE_SET_PANEL          7
/* Client -> server: panel asks to end the user session (back to login).
   Sent by the panel surface owner (axpanel menu "Log out"). */
#define AXW_PANEL_LOGOUT               8
/* Client -> server clipboard requests.  The clipboard is server-owned so
 * copy/paste works across processes.  SET carries {surface_id, offset,
 * packed bytes...}; GET carries {surface_id} and is answered with
 * AXW_SURFACE_CLIPBOARD event chunks. */
#define AXW_SURFACE_SET_CLIPBOARD      9
#define AXW_SURFACE_GET_CLIPBOARD      10
/* Client -> server: keep the window open after a CLOSE request (the app
 * showed a "save changes?" prompt and the user cancelled). */
#define AXW_SURFACE_CLOSE_CANCEL       11
/* Server -> panel-process events (sender = panel surface id). */
#define AXW_PANEL_TOGGLE_MENU          14
#define AXW_PANEL_CLOSE_MENU           15
/* Server -> client surface events. Kept in a range that cannot collide
   with pointer (0..5) or keyboard (0..2) opcodes seen by the same
   dispatch switch in clients: clients filter by surface id first, then
   switch on opcode, so a close must not alias AXW_POINTER_MOTION (0). */
#define AXW_SURFACE_CLOSE              12
/* Server -> client: window content size changed (user dragged an edge).
   Args: {surface_id, new_width, new_height}. Client reallocates its
   buffer, re-attaches, and redraws. */
#define AXW_SURFACE_CONFIGURE          13

/* ---- buffer requests (client-created) ---- */
/* Distinct high opcode: the server dispatch switches on opcode alone for
   client objects, so 64 cannot alias any surface opcode above. */
#define AXW_BUFFER_DESTROY             64

/* ---- seat requests ---- */
#define AXW_SEAT_GET_POINTER           0
#define AXW_SEAT_GET_KEYBOARD          1

/* ---- output events (server -> client) ---- */
#define AXW_OUTPUT_GEOMETRY            0
#define AXW_OUTPUT_MODE                1
#define AXW_OUTPUT_DONE                2

/* ---- pointer events (server -> client) ---- */
#define AXW_POINTER_MOTION             0
#define AXW_POINTER_BUTTON             1
#define AXW_POINTER_AXIS               2
#define AXW_POINTER_FRAME              3
#define AXW_POINTER_ENTER              4
#define AXW_POINTER_LEAVE              5

/* ---- keyboard events (server -> client) ----
   Keyboard opcodes MUST NOT overlap pointer opcodes (0..5): clients
   dispatch on opcode after filtering by surface id, and both pointer
   and keyboard events share that sender. AXW_KEYBOARD_KEY used to be 1,
   identical to AXW_POINTER_BUTTON, so axmui (which checks pointer
   first) swallowed every keystroke as a mouse button event and text
   input in axinfo/axlogin/axoobe never worked over axw. */
#define AXW_KEYBOARD_KEYMAP            16
#define AXW_KEYBOARD_KEY               17
#define AXW_KEYBOARD_MODIFIERS         18
/* Server -> client: the compositor is done reading a committed buffer and
 * the client may reuse/redraw it.  Args: {surface_id, buffer_id}. */
#define AXW_SURFACE_RELEASE            19
/* Server -> client clipboard reply chunk:
 * args = {surface_id, byte_offset, total_len, packed bytes...}. */
#define AXW_SURFACE_CLIPBOARD          20
/* AXW_KEYBOARD_KEY args: {surface_id, keycode, mods | press_flag}.
   Low byte bits mirror AXINPUT_MOD_* (kernel/input_abi.h); bit 8
   (AXW_KEY_FLAG_PRESS) is set for presses, clear for releases. */
#define AXW_KEY_FLAG_PRESS             0x100u
#define AXW_KEY_MODS(arg2)             ((arg2) & 0xFFu)

/* ---- callback events ---- */
#define AXW_CALLBACK_DONE              0

/* ---- pixel formats (mirrors drm_format) ---- */
#define AXW_FORMAT_XRGB8888 0
#define AXW_FORMAT_XBGR8888 1

/* ---- fixed-size wire message header ---- */
struct axw_msg_hdr {
    uint32_t sender_id;
    uint32_t conn_id;    /* v2: kernel-stamped sender connection id */
    uint16_t opcode;
    uint16_t size;   /* total bytes, including this 12-byte header */
};

#define AXW_HDR_SIZE ((uint32_t)sizeof(struct axw_msg_hdr))

/* AXW device ioctl: resolve a stamped conn_id to the pid that opened
   it. arg = struct axw_conn_pid* (conn_id in, pid out). */
#define AXW_IOC_CONN_PID 0x60u
struct axw_conn_pid {
    uint32_t conn_id;
    int32_t pid;
};

/* Maximum inline args per message (size = 8 + nargs*4). */
#define AXW_MAX_ARGS 16

/* ---- surface damage rectangle ---- */
struct axw_damage {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
};

/* ---- output geometry ---- */
struct axw_output_geometry {
    int32_t x;
    int32_t y;
    int32_t physical_width;
    int32_t physical_height;
    int32_t subpixel;
    int32_t make;
    int32_t model;
    int32_t transform;
};

/* ---- output mode ---- */
struct axw_output_mode {
    uint32_t flags;   /* 0x1 = current */
    int32_t width;
    int32_t height;
    int32_t refresh;  /* mHz */
};

/* ---- input device caps ---- */
#define AXW_POINTER_CAP_BUTTON  1u
#define AXW_KEYBOARD_CAP_KEY    1u

#endif
