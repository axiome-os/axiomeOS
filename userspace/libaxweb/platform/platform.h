#ifndef AXWEB_PLATFORM_H
#define AXWEB_PLATFORM_H

/*
 * platform.h — operating-system abstraction for libaxweb.
 *
 * libaxweb never calls OS primitives directly. Everything that touches the
 * kernel/display server/file system goes through this interface, so the
 * engine can be ported to another OS by providing a new platform backend.
 *
 * An axiomeOS implementation lives in platform/platform_axiome.c.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* Opaque handles -------------------------------------------------------- */

struct aw_window;   /* a top-level window / surface host */
struct aw_surface;  /* pixel buffer owned by a window */
struct aw_font;     /* a loaded font face */

/* ---- window ---------------------------------------------------------- */

/* Create a window of `w` x `h` pixels titled `title`.
   Returns NULL on failure. */
struct aw_window *aw_window_create(const char *title, int w, int h);

/* Destroy a window and release all its resources. */
void aw_window_destroy(struct aw_window *win);

/* Resize the window's backing surface. Returns 0 on success. */
int aw_window_resize(struct aw_window *win, int w, int h);

/* Commit the window's surface to the screen. Returns 0 on success. */
int aw_window_present(struct aw_window *win);

/* The drawable surface belonging to a window. */
struct aw_surface *aw_window_surface(struct aw_window *win);

/* ---- surface / pixels ------------------------------------------------ */

int  aw_surface_width(struct aw_surface *surf);
int  aw_surface_height(struct aw_surface *surf);
int  aw_surface_pitch(struct aw_surface *surf);   /* bytes per row */
uint32_t *aw_surface_pixels(struct aw_surface *surf);

/* Fill a rect on the surface (0x00RRGGBB), clipped to the clip rect. */
void aw_surface_fill(struct aw_surface *surf, int x, int y, int w, int h,
                     uint32_t rgb);

/* Set an inclusive-exclusive clip rect in surface coordinates.
   aw_surface_clip_off(surf) disables clipping. */
void aw_surface_clip(struct aw_surface *surf, int x0, int y0, int x1, int y1);
void aw_surface_clip_off(struct aw_surface *surf);

/* ---- fonts ----------------------------------------------------------- */

/* Load a TrueType font from `path` at `size_px` pixels. Returns NULL on
   failure (missing file, bad font). */
struct aw_font *aw_font_load(const char *path, int size_px);

/* Release a font. */
void aw_font_free(struct aw_font *font);

/* Return the underlying font handle (platform-specific: FT_Face on Linux,
   struct ft_font * on axiomeOS). */
void *aw_font_handle(struct aw_font *font);

/* Measure UTF-8 text width in pixels. */
int aw_font_text_width(struct aw_font *font, const char *utf8);

/* Font line height in pixels (for vertical spacing). */
int aw_font_line_height(struct aw_font *font);

/* Draw UTF-8 text at line-top (x, y) in colour `fg` over the surface's
   current background, clipped to the surface clip rect. Returns advance x. */
int aw_font_draw_text(struct aw_font *font, struct aw_surface *surf,
                      const char *utf8, int x, int y, uint32_t fg);

/* Get the surface clip rect. Returns 1 if clipping is on, 0 if off.
   When on, x0/y0/x1/y1 are filled with the inclusive-exclusive clip rect. */
int aw_surface_get_clip(struct aw_surface *surf,
                        int *x0, int *y0, int *x1, int *y1);

/* ---- time ------------------------------------------------------------ */

uint64_t aw_time_now_ms(void);
void aw_msleep(uint64_t ms);

/* ---- HTTP / network -------------------------------------------------- */

/* Perform an HTTP/1.0 GET of `url` (https:// supported) following redirects.
   Writes the body (NUL-terminated) into `out` (capacity `cap` bytes,
   including the NUL). Returns 0 on success, -1 on failure. */
int aw_http_get(const char *url, char *out, size_t cap);

/* Get the platform User-Agent string. Writes into `out` (cap `cap`),
   including the NUL. Returns 0 on success, -1 on failure. */
int platform_get_user_agent(char *out, size_t cap);

/* ---- input events ---------------------------------------------------- */

enum aw_event_type {
    AW_EV_NONE,      /* no event pending */
    AW_EV_QUIT,      /* window closed / user wants to exit */
    AW_EV_RESIZE,    /* window resized: {resize.w, resize.h} */
    AW_EV_KEY,       /* key press: {key.key, key.mods} */
    AW_EV_BUTTON,    /* mouse button: {button.x, button.y, button.buttons} */
    AW_EV_SCROLL,    /* wheel: {scroll.dy} (lines, sign = direction) */
};

struct aw_event {
    enum aw_event_type type;
    union {
        struct { int w, h; } resize;
        struct { uint32_t key; uint32_t mods; } key;
        struct { int x, y; uint32_t buttons; } button;
        struct { int dy; } scroll;
    };
};

/* Poll for one event. Returns 1 if an event was stored in `ev`,
   0 if none is pending, -1 on error. */
int aw_event_poll(struct aw_event *ev);

/* Pump the platform's event source (e.g. one round of display-server
   dispatch), filling the event queue for aw_event_poll to consume.
   Returns events processed, or -1 on error. */
int aw_window_dispatch(struct aw_window *win);

/* Wait until the window has input or timeout_ms elapses. Returns the
   number of ready descriptors (0 on timeout, <0 on error). */
int aw_window_wait(struct aw_window *win, int timeout_ms);

/* ---- logging --------------------------------------------------------- */

void aw_log(const char *fmt, ...) __attribute__((format (printf, 1, 2)));

/* ---- Linux platform lifecycle ---------------------------------------- */

/* Initialise platform globals (curl, event state). Call before
   aw_window_create. Returns 0 on success. */
int platform_linux_init(void);

/* Clean up platform globals. Call after all windows are destroyed. */
void platform_linux_cleanup(void);

#endif /* AXWEB_PLATFORM_H */
