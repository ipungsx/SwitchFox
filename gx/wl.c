/*
 * wl.c - a Wayland compositor for one client with one window.
 *
 * A Chromium that has a window (chromium-shell with --ozone-platform=wayland)
 * wants a display server. This is one, cut down to what that takes: it
 * listens on a socket of the guest's kernel, speaks the wire protocol by
 * hand, and has a single screen that the client's window fills. The window's
 * pixels are in shared memory the client made (wl_shm); that memory is ours
 * already (gmem.c keeps the one copy of every shared file), so a frame is
 * shown straight from where the client drew it, with nothing in between.
 *
 * What is here is what Chromium uses, found by running it: the core globals,
 * xdg-shell for the window, a seat with touch and pointer. Requests that
 * change nothing for a single full-screen window are read and dropped.
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>
#include "gx.h"
#include "cdp.h"
#include "wl.h"

#define SOCKET_PATH "/run/wayland-0"
#define KEYMAP_PATH "/usr/share/gx/keymap.xkb"
#define MAX_OBJECTS 4096
#define MAX_POOLS 64
#define MAX_CALLBACKS 16
static uint64_t frame_ns = 33333333ULL;   /* 30 FPS in software, 60 FPS in hardware WebRender */

void wl_set_fps(int fps)
{
	frame_ns = fps >= 60 ? 16666666ULL : 33333333ULL;
}

enum {
	T_NONE, T_DISPLAY, T_REGISTRY, T_COMPOSITOR, T_SHM, T_POOL, T_BUFFER, T_SURFACE,
	T_REGION, T_SEAT, T_TOUCH, T_POINTER, T_KEYBOARD, T_OUTPUT, T_SUBCOMPOSITOR,
	T_SUBSURFACE, T_WM_BASE, T_POSITIONER, T_XDG_SURFACE, T_TOPLEVEL, T_POPUP,
	T_DECORATION_MANAGER, T_DECORATION, T_DATA_MANAGER, T_DATA_SOURCE, T_DATA_DEVICE,
	T_RELATIVE_MANAGER, T_RELATIVE_POINTER, T_CONSTRAINTS, T_LOCKED, T_CONFINED,
	T_TEXT_INPUT_MANAGER, T_TEXT_INPUT,
	T_VIEWPORTER, T_VIEWPORT, T_FRACTION_MANAGER, T_FRACTION,
};

static const char *const type_names[] = {
	"?", "wl_display", "wl_registry", "wl_compositor", "wl_shm", "wl_shm_pool", "wl_buffer",
	"wl_surface", "wl_region", "wl_seat", "wl_touch", "wl_pointer", "wl_keyboard", "wl_output",
	"wl_subcompositor", "wl_subsurface", "xdg_wm_base", "xdg_positioner", "xdg_surface",
	"xdg_toplevel", "xdg_popup", "zxdg_decoration_manager_v1", "zxdg_toplevel_decoration_v1",
	"wl_data_device_manager", "wl_data_source", "wl_data_device",
	"zwp_relative_pointer_manager_v1", "zwp_relative_pointer_v1", "zwp_pointer_constraints_v1",
	"zwp_locked_pointer_v1", "zwp_confined_pointer_v1",
	"zwp_text_input_manager_v3", "zwp_text_input_v3",
	"wp_viewporter", "wp_viewport",
	"wp_fractional_scale_manager_v1", "wp_fractional_scale_v1",
};

/* What the registry announces; the name of a global is its place here + 1. */
static const struct {
	const char *interface;
	uint32_t version;
	uint8_t type;
} globals[] = {
	{ "wl_compositor", 4, T_COMPOSITOR },
	{ "wl_subcompositor", 1, T_SUBCOMPOSITOR },
	{ "wl_shm", 1, T_SHM },
	{ "wl_output", 2, T_OUTPUT },
	{ "wl_seat", 5, T_SEAT },
	{ "xdg_wm_base", 2, T_WM_BASE },
	/* So that we can say the window's frame is ours to draw, and the client
	 * draws no title bar buttons: there is nothing to minimise to. */
	{ "zxdg_decoration_manager_v1", 1, T_DECORATION_MANAGER },
	/* The clipboard, of which we only read what the client copies: that is
	 * how the text of a field gets to the on-screen keyboard to be edited
	 * (see edit_step()). */
	{ "wl_data_device_manager", 3, T_DATA_MANAGER },
	/* A pointer that stays where it is and says how far it would have
	 * moved: what a page gets with requestPointerLock() (a game that looks
	 * around with the mouse). The pad moves it in game mode. */
	{ "zwp_relative_pointer_manager_v1", 1, T_RELATIVE_MANAGER },
	{ "zwp_pointer_constraints_v1", 1, T_CONSTRAINTS },
	/* Lets GTK3/Gecko notify us when any search bar or text field is focused,
	 * so the Switch on-screen keyboard opens automatically on tap or A-click. */
	{ "zwp_text_input_manager_v3", 1, T_TEXT_INPUT_MANAGER },
	/* On a TV only (wl_scale > 1, which is not a whole number): the client
	 * is told to draw wl_scale pixels to the window's unit, and says with a
	 * viewport that its pictures, that large, are to be shown at the
	 * window's size. We lay them on the screen as they are, so what it asks
	 * of a viewport needs nothing more. Last, so that they can be left out. */
	{ "wp_viewporter", 1, T_VIEWPORTER },
	{ "wp_fractional_scale_manager_v1", 1, T_FRACTION_MANAGER },
};

struct object {
	uint8_t type;
	uint8_t version;
	/* wl_buffer: its pool, and where the picture is in it. wl_surface: the
	 * buffer attached and not shown yet, and its roles. xdg_surface and
	 * xdg_toplevel: the wl_surface. */
	uint32_t pool, surface, pending, xdg, toplevel;
	int32_t offset, width, height, stride;
	int32_t vp_w, vp_h;    /* wp_viewport.set_destination logical size (0: unset) */
	uint8_t attached, configured;
	uint8_t full_screen;   /* wl_surface of a window: asked for and not undone */
	uint8_t input_slot;    /* 1-based index into surf_inputs[], 0 = default full */
};

struct pool {
	int fd, refs;   /* refs is 0 when the slot is free */
};

static struct object objects[MAX_OBJECTS];
static struct pool pools[MAX_POOLS];
static int client = -1;
static uint32_t serial = 1;
#define MAX_SEATS 8
static uint32_t main_surface, output_id;
static uint32_t touch_ids[MAX_SEATS], pointer_ids[MAX_SEATS], keyboard_ids[MAX_SEATS];
static uint8_t pointer_entered[MAX_SEATS], keyboard_entered[MAX_SEATS];
static uint32_t touch_id, pointer_id, pointer_inside, pointer_surface, pointer_buttons;
static int pointer_dx, pointer_dy;
static uint32_t keyboard_id, keyboard_inside, keyboard_surface;

static void seat_add(uint32_t *arr, uint8_t *entered, uint32_t id)
{
	for (int i = 0; i < MAX_SEATS; i++) {
		if (!arr[i]) {
			arr[i] = id;
			if (entered)
				entered[i] = 0;
			return;
		}
	}
}

static void seat_del(uint32_t *arr, uint8_t *entered, uint32_t id)
{
	for (int i = 0; i < MAX_SEATS; i++) {
		if (arr[i] == id) {
			arr[i] = 0;
			if (entered)
				entered[i] = 0;
		}
	}
}

static uint32_t seat_first(const uint32_t *arr)
{
	for (int i = 0; i < MAX_SEATS; i++)
		if (arr[i])
			return arr[i];
	return 0;
}
/* The pointer lock: the relative pointer told of moves, and the lock that is
 * on (0: none); where the pointer is when it is not locked. */
static uint32_t relative_id, locked_id;
static int pointer_x = WL_SCREEN_WIDTH / 2, pointer_y = WL_SCREEN_HEIGHT / 2;
/* The screen as the window has it: turned (portrait) or not. */
int wl_width = WL_SCREEN_WIDTH, wl_height = WL_SCREEN_HEIGHT;
float wl_scale = 1;   /* the screen's pixels to a unit of the window (wl.h) */
static int base_width = WL_SCREEN_WIDTH, base_height = WL_SCREEN_HEIGHT;   /* not turned */
static int portrait, portrait_wanted;
/* The scale the host wants (wl_set_screen()), in 120ths as
 * wp_fractional_scale_v1 has it, and whether it may change at all: the
 * protocols that say it are only offered then. */
static int scale_wanted = 120, scalable;
static int has_keymap;
/* The client's clipboard: the wl_data_source it last set as the selection,
 * the kind of text it offers (0: none), and a count of the times it changed. */
#define SERVER_ID_BASE 0xFF000000u
static uint32_t data_device_id, selection, selection_changes;
static uint32_t next_server_id = SERVER_ID_BASE, clip_offer_id;
static char selection_mime[48];
static char clip_buf[16384];
static size_t clip_len;
static int clip_pipe = -1;
static uint64_t clip_since;
enum { EDIT_IDLE, EDIT_COPYING, EDIT_READING };
static int edit_state;
/* The kind of text each of the last few data sources offers, by id. */
static char source_mime[8][48];
static uint32_t source_mime_id[8];
static uint32_t callbacks[MAX_CALLBACKS];
static int callback_count;
static uint64_t last_frame;
static int frames, counted;
static uint64_t count_since, present_ns;

/*
 * Windows on top of the window: menus, the list under an address being typed.
 * The client says where each goes relative to what it comes out of (a
 * positioner), and draws it like the window; we keep its picture, put it over
 * the window's, and give it the touches that land on it.
 */
#define MAX_POPUPS 32
#define MAX_POSITIONERS 32
#define MAX_REGIONS 64
#define MAX_INPUT_SLOTS 64
#define MAX_REGION_RECTS 16

enum { INPUT_FULL = 0, INPUT_EMPTY = 1, INPUT_RECTS = 2 };

struct wl_rect {
	int32_t x, y, w, h;
};

struct region_data {
	uint32_t id;   /* 0 when the slot is free */
	uint8_t count;
	struct wl_rect rects[MAX_REGION_RECTS];
};

struct input_region {
	uint8_t mode;
	uint8_t count;
	struct wl_rect rects[MAX_REGION_RECTS];
};

struct surf_input {
	uint8_t used;
	uint8_t has_pending;
	struct input_region active, pending;
};

struct positioner {
	uint32_t id;
	int32_t width, height;               /* of the popup */
	int32_t x, y, w, h;                  /* what it is anchored to, in its parent */
	uint32_t anchor, gravity;
	int32_t dx, dy;
};

struct popup {
	uint32_t id, surface, xdg, parent;   /* id is 0 when the slot is free */
	int32_t x, y;                        /* where its picture goes on the screen */
	int32_t from_x, from_y;              /* a subsurface: where its parent's is */
	int32_t rel_x, rel_y;                /* a subsurface: offset set by set_position */
	int32_t width, height;               /* of the picture, once there is one */
	int32_t geo_x, geo_y, geo_w, geo_h;  /* xdg_surface.set_window_geometry */
	int32_t pos_w, pos_h;                /* xdg_positioner.set_size */
	uint8_t toplevel;                    /* 1 if secondary xdg_toplevel */
	uint8_t grabbed;                     /* 1 if xdg_popup.grab was requested */
	uint8_t unmapped;                    /* 1 if wl_surface.attach(NULL) committed */
	uint32_t shm_serial;                 /* bumped on each wl_shm pixel update */
	uint8_t *pixels;
};

static struct region_data regions[MAX_REGIONS];
static struct surf_input surf_inputs[MAX_INPUT_SLOTS];
static struct positioner positioners[MAX_POSITIONERS];
static struct popup popups[MAX_POPUPS];   /* packed 0..popup_count-1, later ones are on top */
static int popup_count;
static volatile int shm_spin;
static uint32_t shm_gen;
static uint32_t main_buffer;              /* the window's picture: kept until the next */
static uint8_t *canvas;                   /* the screen when there are popups */
static uint32_t touch_surface[WL_FINGERS];   /* what each finger went down on */
static int32_t touch_dx[WL_FINGERS], touch_dy[WL_FINGERS];

/* The kernel's socket structures, which LKL's headers do not have. */
struct wl_msghdr {
	void *name;
	int name_len;
	void *iov;
	uint64_t iov_len;
	void *control;
	uint64_t control_len;
	unsigned flags;
};
struct wl_iovec { void *base; uint64_t len; };
struct wl_cmsg { uint64_t len; int level, type; int fds[28]; };

static int received_fds[64];
static int fd_head, fd_count;

/* ---------- events, to the client ---------- */

static uint8_t out[1 << 16];
static size_t out_len;

static void flush(void)
{
	for (size_t done = 0; client >= 0 && done < out_len;) {
		long n = lkl_sys_write(client, (char *)out + done, out_len - done);

		if (n <= 0)
			break;
		done += n;
	}
	out_len = 0;
}

/* Queues an event. The format says what follows: u an unsigned word, i a
 * signed one, f a number of pixels (sent as Wayland's fixed point), s a
 * string, a an array of words (a pointer, then how many). */
static void event(uint32_t object, uint16_t opcode, const char *format, ...)
{
	uint32_t *msg, n = 2;
	va_list ap;

	if (out_len + 512 > sizeof(out))
		flush();
	msg = (uint32_t *)(out + out_len);
	va_start(ap, format);
	for (; *format; format++) {
		if (*format == 'u' || *format == 'i') {
			msg[n++] = va_arg(ap, uint32_t);
		} else if (*format == 'f') {
			msg[n++] = (uint32_t)(va_arg(ap, int32_t) * 256);
		} else if (*format == 'F') {       /* fixed point already: 256ths */
			msg[n++] = va_arg(ap, uint32_t);
		} else if (*format == 's') {
			const char *text = va_arg(ap, const char *);
			uint32_t len = strlen(text) + 1;

			msg[n++] = len;
			msg[n + (len - 1) / 4] = 0;
			memcpy(&msg[n], text, len);
			n += (len + 3) / 4;
		} else if (*format == 'a') {
			const uint32_t *words = va_arg(ap, const uint32_t *);
			uint32_t count = va_arg(ap, uint32_t);

			msg[n++] = count * 4;
			memcpy(&msg[n], words, count * 4);
			n += count;
		}
	}
	va_end(ap);
	msg[0] = object;
	msg[1] = n * 4 << 16 | opcode;
	out_len += n * 4;
}

static void delete_id(uint32_t id)
{
	if (id < MAX_OBJECTS)
		memset(&objects[id], 0, sizeof(objects[id]));
	event(1, 1, "u", id);   /* wl_display.delete_id */
}

static struct object *create(uint32_t id, uint8_t type, uint8_t version)
{
	if (!id || id >= MAX_OBJECTS)
		return &objects[0];   /* a scrap to write to: the id is unusable */
	memset(&objects[id], 0, sizeof(objects[id]));
	objects[id].type = type;
	objects[id].version = version;
	return &objects[id];
}

/* ---------- the window's picture ---------- */

static void pool_unref(uint32_t index)
{
	if (index < MAX_POOLS && pools[index].refs && !--pools[index].refs)
		lkl_sys_close(pools[index].fd);
}

/* The pixels of a buffer, if they are all there. */
static uint8_t *buffer_pixels(uint32_t id)
{
	struct object *buffer = id && id < MAX_OBJECTS ? &objects[id] : NULL;
	uint64_t size = 0;
	uint8_t *memory;

	if (!buffer || buffer->type != T_BUFFER || buffer->pool >= MAX_POOLS || !pools[buffer->pool].refs)
		return NULL;
	memory = gmem_shared_peek(pools[buffer->pool].fd, &size);
	if (!memory || buffer->width <= 0 || buffer->height <= 0 || buffer->offset < 0 ||
	    (uint64_t)buffer->offset + (uint64_t)buffer->stride * buffer->height > size)
		return NULL;
	return memory + buffer->offset;
}

static struct region_data *region_of(uint32_t id)
{
	if (!id)
		return NULL;
	for (int i = 0; i < MAX_REGIONS; i++)
		if (regions[i].id == id)
			return &regions[i];
	return NULL;
}

static struct region_data *region_alloc(uint32_t id)
{
	struct region_data *r = region_of(id);

	if (r) {
		memset(r, 0, sizeof(*r));
		r->id = id;
		return r;
	}
	for (int i = 0; i < MAX_REGIONS; i++) {
		if (!regions[i].id) {
			memset(&regions[i], 0, sizeof(regions[i]));
			regions[i].id = id;
			return &regions[i];
		}
	}
	return NULL;
}

static void region_free(uint32_t id)
{
	struct region_data *r = region_of(id);

	if (r)
		memset(r, 0, sizeof(*r));
}

static void region_add(struct region_data *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
	if (!r || w <= 0 || h <= 0)
		return;
	if (r->count < MAX_REGION_RECTS) {
		r->rects[r->count++] = (struct wl_rect){ x, y, w, h };
	} else {
		/* Merge overflow rects into the last slot's bounding box so complex
		 * rounded-corner regions never lose clickable coverage. */
		struct wl_rect *last = &r->rects[MAX_REGION_RECTS - 1];
		int64_t x0 = last->x < x ? last->x : x;
		int64_t y0 = last->y < y ? last->y : y;
		int64_t x1 = (int64_t)last->x + last->w;
		int64_t y1 = (int64_t)last->y + last->h;
		int64_t nx1 = (int64_t)x + w;
		int64_t ny1 = (int64_t)y + h;

		if (nx1 > x1)
			x1 = nx1;
		if (ny1 > y1)
			y1 = ny1;
		last->x = (int32_t)x0;
		last->y = (int32_t)y0;
		last->w = (int32_t)(x1 - x0);
		last->h = (int32_t)(y1 - y0);
	}
}

static void region_subtract(struct region_data *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
	if (!r || w <= 0 || h <= 0)
		return;
	for (int i = 0; i < r->count;) {
		struct wl_rect *q = &r->rects[i];
		int64_t qx1 = (int64_t)q->x + q->w;
		int64_t qy1 = (int64_t)q->y + q->h;

		if ((int64_t)x <= q->x && (int64_t)y <= q->y &&
		    (int64_t)x + w >= qx1 && (int64_t)y + h >= qy1) {
			if (i + 1 < r->count)
				memmove(&r->rects[i], &r->rects[i + 1],
					(size_t)(r->count - i - 1) * sizeof(r->rects[0]));
			r->count--;
		} else {
			i++;
		}
	}
}

static struct surf_input *surf_input_get(uint32_t surface, int alloc)
{
	struct object *o;

	if (!surface || surface >= MAX_OBJECTS)
		return NULL;
	o = &objects[surface];
	if (o->input_slot && o->input_slot <= MAX_INPUT_SLOTS)
		return &surf_inputs[o->input_slot - 1];
	if (!alloc)
		return NULL;
	for (int i = 0; i < MAX_INPUT_SLOTS; i++) {
		if (!surf_inputs[i].used) {
			memset(&surf_inputs[i], 0, sizeof(surf_inputs[i]));
			surf_inputs[i].used = 1;
			surf_inputs[i].active.mode = INPUT_FULL;
			o->input_slot = (uint8_t)(i + 1);
			return &surf_inputs[i];
		}
	}
	return NULL;
}

static void surf_input_free(uint32_t surface)
{
	if (!surface || surface >= MAX_OBJECTS)
		return;
	if (objects[surface].input_slot && objects[surface].input_slot <= MAX_INPUT_SLOTS) {
		memset(&surf_inputs[objects[surface].input_slot - 1], 0, sizeof(surf_inputs[0]));
		objects[surface].input_slot = 0;
	}
}

static int surface_input_mode(uint32_t surface)
{
	const struct surf_input *si = surf_input_get(surface, 0);

	return si ? si->active.mode : INPUT_FULL;
}

static int surface_input_contains(uint32_t surface, int32_t lx, int32_t ly)
{
	const struct surf_input *si = surf_input_get(surface, 0);

	if (!si || si->active.mode == INPUT_FULL)
		return 1;
	if (si->active.mode == INPUT_EMPTY)
		return 0;
	for (int i = 0; i < si->active.count; i++) {
		const struct wl_rect *r = &si->active.rects[i];

		if (lx >= r->x && lx < r->x + r->w && ly >= r->y && ly < r->y + r->h)
			return 1;
	}
	return 0;
}

static struct popup *popup_of(uint32_t surface)
{
	for (int i = 0; i < popup_count; i++)
		if (popups[i].id && popups[i].surface == surface)
			return &popups[i];
	return NULL;
}

static int popup_is_descendant_subsurface(const struct popup *p, uint32_t ancestor)
{
	uint32_t cur;

	if (!p || !p->id || p->xdg || !ancestor)
		return 0;
	cur = p->parent;
	for (int depth = 0; depth < MAX_POPUPS && cur; depth++) {
		const struct popup *par;

		if (cur == ancestor)
			return 1;
		par = popup_of(cur);
		if (!par || par->xdg)
			return 0;
		cur = par->parent;
	}
	return 0;
}

static int popup_visible(const struct popup *p)
{
	uint32_t cur;

	if (!p || !p->id || p->unmapped)
		return 0;
	if (p->toplevel)
		return 1;
	cur = p->parent;
	for (int depth = 0; depth < MAX_POPUPS && cur; depth++) {
		const struct popup *par;

		if (cur == main_surface)
			return main_surface != 0;
		par = popup_of(cur);
		if (!par || par->unmapped)
			return 0;
		if (par->toplevel)
			return 1;
		cur = par->parent;
	}
	return 0;
}

static int popup_has_own_content(const struct popup *p)
{
	return p && p->id && !p->unmapped && p->width > 1 && p->height > 1;
}

static int popup_has_content(const struct popup *p)
{
	if (!popup_visible(p))
		return 0;
	if (popup_has_own_content(p))
		return 1;
	for (int i = 0; i < popup_count; i++)
		if (popup_is_descendant_subsurface(&popups[i], p->surface) &&
		    popup_has_own_content(&popups[i]))
			return 1;
	return 0;
}

static struct popup *popup_insert(int idx)
{
	if (popup_count >= MAX_POPUPS)
		return NULL;
	if (idx < 0)
		idx = 0;
	if (idx > popup_count)
		idx = popup_count;
	if (idx < popup_count)
		memmove(&popups[idx + 1], &popups[idx], (size_t)(popup_count - idx) * sizeof(popups[0]));
	memset(&popups[idx], 0, sizeof(popups[0]));
	popup_count++;
	return &popups[idx];
}

static void popup_move(int from, int to)
{
	struct popup tmp;

	if (from == to || from < 0 || from >= popup_count || to < 0 || to >= popup_count)
		return;
	tmp = popups[from];
	if (from < to)
		memmove(&popups[from], &popups[from + 1], (size_t)(to - from) * sizeof(tmp));
	else
		memmove(&popups[to + 1], &popups[to], (size_t)(from - to) * sizeof(tmp));
	popups[to] = tmp;
}

/* Place a new wl_subsurface right above its parent (and its parent's earlier
 * sibling subsurfaces), never above unrelated xdg_popups or secondary windows. */
static struct popup *popup_insert_subsurface(uint32_t parent_surface)
{
	int ins = popup_count;

	if (parent_surface && parent_surface == main_surface) {
		ins = 0;
		while (ins < popup_count && !popups[ins].xdg &&
		       popup_is_descendant_subsurface(&popups[ins], main_surface))
			ins++;
	} else if (parent_surface) {
		struct popup *par = popup_of(parent_surface);

		if (par) {
			ins = (int)(par - popups) + 1;
			while (ins < popup_count && !popups[ins].xdg &&
			       popup_is_descendant_subsurface(&popups[ins], parent_surface))
				ins++;
		}
	}
	return popup_insert(ins);
}

static void popup_shift_children(uint32_t parent_surface, int32_t dx, int32_t dy, int depth)
{
	if ((!dx && !dy) || depth >= MAX_POPUPS)
		return;
	for (int i = 0; i < popup_count; i++) {
		if (popups[i].id && !popups[i].xdg && popups[i].parent == parent_surface) {
			popups[i].from_x += dx;
			popups[i].from_y += dy;
			popups[i].x = popups[i].from_x + popups[i].rel_x;
			popups[i].y = popups[i].from_y + popups[i].rel_y;
			popup_shift_children(popups[i].surface, dx, dy, depth + 1);
		}
	}
}

/* Re-sync any child wl_subsurfaces that were created before their parent
 * xdg_popup / secondary xdg_toplevel was mapped (or kept across remap). */
static void popup_reattach_children(uint32_t parent_surface, int32_t px, int32_t py)
{
	for (int i = 0; i < popup_count; i++) {
		if (popups[i].id && !popups[i].xdg && popups[i].parent == parent_surface) {
			int32_t dx = px - popups[i].from_x;
			int32_t dy = py - popups[i].from_y;

			popups[i].from_x = px;
			popups[i].from_y = py;
			popups[i].x = px + popups[i].rel_x;
			popups[i].y = py + popups[i].rel_y;
			popup_shift_children(popups[i].surface, dx, dy, 1);
		}
	}
	/* Keep any pre-existing descendant subsurfaces stacked directly above parent_surface. */
	for (int pass = 0; pass < popup_count; pass++) {
		struct popup *par = popup_of(parent_surface);
		int pi, moved = 0;

		if (!par)
			break;
		pi = (int)(par - popups);
		for (int i = 0; i < pi; i++) {
			if (popup_is_descendant_subsurface(&popups[i], parent_surface)) {
				popup_move(i, pi);
				moved = 1;
				break;
			}
		}
		if (!moved)
			break;
	}
}

static void keyboard_focus(void);

int wl_dirty_y0, wl_dirty_y1;
static int dmg_any, dmg_y0, dmg_y1, was_covered;

static void damage_add(int32_t y, int32_t h)
{
	int y0, y1;

	if (h <= 0)
		return;
	y0 = y < 0 ? 0 : y;
	y1 = y > 16384 - h ? 16384 : y + h;
	if (!dmg_any || y0 < dmg_y0)
		dmg_y0 = y0;
	if (!dmg_any || y1 > dmg_y1)
		dmg_y1 = y1;
	dmg_any = 1;
}

/* Puts the screen together and shows it: the window, and the popups over it
 * in the order they came. Their pixels come with their colours already
 * multiplied by their opacity, which is how they are laid over. */
static void compose(void)
{
	struct object *buffer = &objects[main_buffer < MAX_OBJECTS ? main_buffer : 0];
	uint8_t *window = buffer_pixels(main_buffer);
	uint64_t start = host_now_ns(), took;
	int covered = 0;

	if (!window)
		return;
	for (int i = 0; i < popup_count; i++)
		covered |= popups[i].id && popups[i].pixels && popup_visible(&popups[i]);
	if (covered && !canvas)
		canvas = malloc(WL_SCREEN_WIDTH * WL_SCREEN_HEIGHT * 4);
	if (!covered || !canvas || buffer->width != WL_SCREEN_WIDTH || buffer->height != WL_SCREEN_HEIGHT) {
		if (!covered && !was_covered && dmg_any) {
			wl_dirty_y0 = dmg_y0;
			wl_dirty_y1 = dmg_y1;
		} else {
			wl_dirty_y0 = 0;
			wl_dirty_y1 = buffer->height;
		}
		was_covered = covered;
		dmg_any = 0;
		host_present(window, buffer->width, buffer->height, buffer->stride);
	} else {
		wl_dirty_y0 = 0;
		wl_dirty_y1 = WL_SCREEN_HEIGHT;
		was_covered = 1;
		dmg_any = 0;
		for (int y = 0; y < WL_SCREEN_HEIGHT; y++)
			memcpy(canvas + (size_t)y * WL_SCREEN_WIDTH * 4, window + (size_t)y * buffer->stride,
			       WL_SCREEN_WIDTH * 4);
		for (int i = 0; i < popup_count; i++) {
			const struct popup *p = &popups[i];

			if (!p->id || !p->pixels || !popup_visible(p))
				continue;
			for (int y = 0; y < p->height; y++) {
				const uint8_t *src = p->pixels + (size_t)y * p->width * 4;
				int sy = p->y + y;

				if (sy < 0 || sy >= WL_SCREEN_HEIGHT)
					continue;
				for (int x = 0; x < p->width; x++, src += 4) {
					int sx = p->x + x;
					uint8_t *dst;
					unsigned keep = 255 - src[3];

					if (sx < 0 || sx >= WL_SCREEN_WIDTH || !src[3])
						continue;
					dst = canvas + ((size_t)sy * WL_SCREEN_WIDTH + sx) * 4;
					if (!keep) {
						memcpy(dst, src, 4);
						continue;
					}
					for (int c = 0; c < 3; c++)
						dst[c] = src[c] + dst[c] * keep / 255;
				}
			}
		}
		host_present(canvas, WL_SCREEN_WIDTH, WL_SCREEN_HEIGHT, WL_SCREEN_WIDTH * 4);
	}
	took = host_now_ns() - start;
	if (!frames++ || gx_trace)
		host_log("gx: wayland: picture %d, %dx%d\n", frames, buffer->width, buffer->height);
	/* How smooth it is, every five seconds something was shown. */
	if (!count_since)
		count_since = start;
	counted++;
	present_ns += took;
	if (start - count_since >= 5000000000ULL) {
		host_log("gx: wayland: %d pictures in %lu ms, %lu ms each to show\n", counted,
			 (unsigned long)((start - count_since) / 1000000),
			 (unsigned long)(present_ns / counted / 1000000));
		count_since = start;
		counted = 0;
		present_ns = 0;
	}
}

/* Shows the buffer a surface just committed, if it is the window's or a
 * popup's. The window's buffer stays ours until its next one: a popup that
 * comes or goes needs the window drawn again under it. A popup's is copied. */
void wl_shm_popup_lock(int on)
{
	if (on) {
		while (__atomic_test_and_set(&shm_spin, __ATOMIC_ACQUIRE))
			;
	} else {
		__atomic_clear(&shm_spin, __ATOMIC_RELEASE);
	}
}

uint32_t wl_shm_popup_gen(void)
{
	return __atomic_load_n(&shm_gen, __ATOMIC_ACQUIRE);
}

int wl_shm_popup_count(void)
{
	int n = 0;

	wl_shm_popup_lock(1);
	for (int i = 0; i < popup_count; i++)
		if (popups[i].id && popups[i].pixels && popups[i].width > 1 && popups[i].height > 1 &&
		    popup_visible(&popups[i]))
			n++;
	wl_shm_popup_lock(0);
	return n;
}

int wl_shm_popup_get(int index, const uint8_t **pixels, int *x, int *y, int *w, int *h,
		     uint32_t *serial_out)
{
	int n = 0;

	for (int i = 0; i < popup_count; i++) {
		const struct popup *p = &popups[i];

		if (!p->id || !p->pixels || p->width <= 1 || p->height <= 1 || !popup_visible(p))
			continue;
		if (n++ == index) {
			*pixels = p->pixels;
			*x = p->x;
			*y = p->y;
			*w = p->width;
			*h = p->height;
			*serial_out = p->shm_serial;
			return 1;
		}
	}
	return 0;
}

static void popup_unhide_ancestors(struct popup *p)
{
	uint32_t cur;

	if (!p)
		return;
	p->unmapped = 0;
	cur = p->parent;
	for (int depth = 0; depth < MAX_POPUPS && cur && cur != main_surface; depth++) {
		struct popup *par = popup_of(cur);

		if (!par)
			break;
		par->unmapped = 0;
		cur = par->parent;
	}
}

static void show(struct object *surface, uint32_t surface_id)
{
	struct popup *p = popup_of(surface_id);
	struct object *buffer = surface->pending < MAX_OBJECTS ? &objects[surface->pending] : NULL;

	if (!buffer || buffer->type != T_BUFFER)
		return;
	if (surface_id == main_surface) {
		if (main_buffer && main_buffer != surface->pending)
			event(main_buffer, 0, "");   /* wl_buffer.release */
		main_buffer = surface->pending;
		compose();
		return;
	}
	if (p) {
		const uint8_t *pixels = buffer_pixels(surface->pending);

		if (pixels && buffer->width <= 4096 && buffer->height <= 4096) {
			wl_shm_popup_lock(1);
			if (!p->pixels || p->width != buffer->width || p->height != buffer->height) {
				free(p->pixels);
				p->pixels = malloc((size_t)buffer->width * buffer->height * 4);
				p->width = buffer->width;
				p->height = buffer->height;
			}
			for (int y = 0; p->pixels && y < p->height; y++)
				memcpy(p->pixels + (size_t)y * p->width * 4,
				       pixels + (size_t)y * buffer->stride, p->width * 4);
			popup_unhide_ancestors(p);
			p->shm_serial = __atomic_add_fetch(&shm_gen, 1, __ATOMIC_SEQ_CST);
			wl_shm_popup_lock(0);
			keyboard_focus();
			compose();
		}
	}
	/* We keep nothing of it: the client may draw in it again. */
	event(surface->pending, 0, "");   /* wl_buffer.release */
}

/* For the host's GL (glwin.c), whose windows are not pictures that come
 * through here: where a surface goes. 1 for the window, 2 and up for the
 * popups in the order they are laid, 0 for anything else. */
int wl_surface_place(uint32_t surface, int *x, int *y)
{
	int order = 0;

	if (!surface)
		return 0;
	*x = *y = 0;
	if (surface == main_surface)
		return 1;
	for (int i = 0; i < popup_count; i++) {
		if (!popups[i].id || !popup_visible(&popups[i]))
			continue;
		if (popups[i].surface == surface) {
			*x = popups[i].x;
			*y = popups[i].y;
			return 2 + order;
		}
		order++;
	}
	return 0;
}

/* And how large it has drawn it, which says what a finger is on. */
void wl_surface_size(uint32_t surface, int width, int height)
{
	struct popup *p = popup_of(surface);

	if (p && !p->pixels) {
		p->width = width;
		p->height = height;
		if (width > 1 && height > 1)
			popup_unhide_ancestors(p);
	}
}

static void pointer_frame(void);

static void popup_gone(struct popup *p)
{
	uint32_t gone_surface;
	int idx, had_pixels;

	if (!p || !p->id)
		return;
	gone_surface = p->surface;
	if (pointer_id && pointer_inside && pointer_surface == gone_surface) {
		event(pointer_id, 1, "uu", serial++, pointer_surface);   /* leave */
		pointer_frame();
		pointer_inside = 0;
		pointer_surface = 0;
		pointer_dx = pointer_dy = 0;
	}
	if (keyboard_id && keyboard_inside && keyboard_surface == gone_surface) {
		event(keyboard_id, 2, "uu", serial++, keyboard_surface);   /* leave */
		keyboard_inside = 0;
		keyboard_surface = 0;
	}
	wl_shm_popup_lock(1);
	had_pixels = p->pixels != NULL;
	free(p->pixels);
	idx = (int)(p - popups);
	if (idx >= 0 && idx < popup_count) {
		if (idx + 1 < popup_count)
			memmove(&popups[idx], &popups[idx + 1],
				(size_t)(popup_count - idx - 1) * sizeof(popups[0]));
		popup_count--;
		memset(&popups[popup_count], 0, sizeof(popups[0]));
	} else {
		memset(p, 0, sizeof(*p));
	}
	if (had_pixels)
		__atomic_add_fetch(&shm_gen, 1, __ATOMIC_SEQ_CST);
	wl_shm_popup_lock(0);
	keyboard_focus();
	compose();
}

static void popup_destroy_children(uint32_t parent_surface)
{
	for (int i = 0; i < popup_count;) {
		if (popups[i].id && !popups[i].xdg && popups[i].parent == parent_surface) {
			uint32_t child = popups[i].surface;

			popup_gone(&popups[i]);
			popup_destroy_children(child);
			i = 0;
		} else {
			i++;
		}
	}
}

/* Where a popup goes: the point of its anchor the positioner names, then the
 * side of that point it is to be on, kept on the screen. (x, y) is where the
 * parent's own (0, 0) is on the screen. */
static void place_popup(const struct positioner *q, int32_t x, int32_t y, int32_t *px, int32_t *py)
{
	static const int8_t side[9][2] = {
		{ 0, 0 }, { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }, { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 },
	};
	const int8_t *a = side[q->anchor < 9 ? q->anchor : 0], *g = side[q->gravity < 9 ? q->gravity : 0];

	x += q->x + (a[0] < 0 ? 0 : a[0] > 0 ? q->w : q->w / 2) + q->dx;
	y += q->y + (a[1] < 0 ? 0 : a[1] > 0 ? q->h : q->h / 2) + q->dy;
	x -= g[0] < 0 ? q->width : g[0] > 0 ? 0 : q->width / 2;
	y -= g[1] < 0 ? q->height : g[1] > 0 ? 0 : q->height / 2;
	if (x + q->width > wl_width)
		x = wl_width - q->width;
	if (y + q->height > wl_height)
		y = wl_height - q->height;
	*px = x < 0 ? 0 : x;
	*py = y < 0 ? 0 : y;
}

/* The window is the screen, whatever it asks to be: maximized (1), which is
 * what makes a browser drop the margin it draws its shadow in, and active
 * (4); full-screen (2) when it asks for that, which is a page that wants the
 * whole screen for a video. */
static void configure_window(struct object *surface)
{
	static const uint32_t states[] = { 1, 4 }, full_states[] = { 2, 4 };

	if (surface->full_screen)
		event(surface->toplevel, 0, "iia", wl_width, wl_height, full_states, 2);
	else
		event(surface->toplevel, 0, "iia", wl_width, wl_height, states, 2);
	event(surface->xdg, 0, "u", serial++);   /* xdg_surface.configure */
}

static void commit(uint32_t id)
{
	struct object *surface = &objects[id];
	struct surf_input *si = surf_input_get(id, 0);

	if (si && si->has_pending) {
		si->active = si->pending;
		si->has_pending = 0;
	}
	if (surface->toplevel && !surface->configured) {
		surface->configured = 1;
		if (!main_surface) {
			main_surface = id;
		} else if (id != main_surface && !popup_of(id)) {
			struct popup *p = popup_insert(popup_count);

			if (p) {
				struct object *xo = surface->xdg < MAX_OBJECTS ? &objects[surface->xdg] : &objects[0];

				p->id = surface->toplevel;
				p->surface = id;
				p->xdg = surface->xdg;
				p->toplevel = 1;
				p->x = -xo->offset;
				p->y = -xo->stride;
				p->geo_x = xo->offset;
				p->geo_y = xo->stride;
				popup_reattach_children(id, p->x, p->y);
			}
		}
		configure_window(surface);
		if (output_id)
			event(id, 0, "u", output_id);    /* wl_surface.enter */
		keyboard_focus();
	}
	if (surface->attached) {
		struct popup *p = popup_of(id);

		surface->attached = 0;
		if (surface->pending) {
			if (p)
				p->unmapped = 0;
			show(surface, id);
		} else if (p) {
			int keep_mapped = p->xdg && !p->toplevel && popup_has_content(p);

			wl_shm_popup_lock(1);
			if (p->pixels) {
				free(p->pixels);
				p->pixels = NULL;
				__atomic_add_fetch(&shm_gen, 1, __ATOMIC_SEQ_CST);
			}
			p->width = p->height = 0;
			if (!keep_mapped)
				p->unmapped = 1;
			wl_shm_popup_lock(0);
			if (!keep_mapped && pointer_id && pointer_inside && pointer_surface == id) {
				event(pointer_id, 1, "uu", serial++, pointer_surface);   /* leave */
				pointer_frame();
				pointer_inside = 0;
				pointer_surface = 0;
				pointer_dx = pointer_dy = 0;
			}
			keyboard_focus();
			compose();
		}
		surface->pending = 0;
	}
}

/* Sends what is queued, the last event of which carries a file descriptor
 * (it is not in the event's words: it travels beside them). */
static void flush_with_fd(int fd)
{
	struct wl_iovec iov = { out, out_len };
	struct wl_cmsg control = { 16 + 4, 1 /* SOL_SOCKET */, 1 /* SCM_RIGHTS */, { fd } };
	struct wl_msghdr msg = { NULL, 0, &iov, 1, &control, 24, 0 };
	long params[6] = { client, (long)&msg, 0 };

	if (client >= 0 && out_len)
		lkl_syscall(__lkl__NR_sendmsg, params);
	out_len = 0;
}

/* Advertise cached clipboard text to the client via a server-side wl_data_offer.
 * Serving clip_buf directly from wl_thread on receive() avoids self-deadlocks
 * in single-process Gecko when pasting its own copied text. */
static void send_clip_offer(void)
{
	uint32_t oid;

	if (!data_device_id || !clip_len)
		return;
	oid = next_server_id++;
	if (next_server_id < SERVER_ID_BASE)
		next_server_id = SERVER_ID_BASE;
	clip_offer_id = oid;
	event(data_device_id, 0, "u", oid);                      /* wl_data_device.data_offer */
	event(oid, 0, "s", "text/plain;charset=utf-8");          /* wl_data_offer.offer */
	event(oid, 0, "s", "text/plain");
	event(oid, 0, "s", "UTF8_STRING");
	event(data_device_id, 5, "u", oid);                      /* wl_data_device.selection */
}

static void clip_start_read(void)
{
	int ends[2];

	if (clip_pipe >= 0) {
		lkl_sys_close(clip_pipe);
		clip_pipe = -1;
	}
	if (!selection || !selection_mime[0] || lkl_sys_pipe(ends))
		return;
	clip_len = 0;
	flush();
	event(selection, 1, "s", selection_mime);   /* wl_data_source.send */
	flush_with_fd(ends[1]);
	lkl_sys_close(ends[1]);
	clip_pipe = ends[0];
	clip_since = host_now_ns();
}

static void clip_step(uint64_t now)
{
	if (clip_pipe < 0)
		return;
	struct lkl_pollfd pfd = { .fd = clip_pipe, .events = LKL_POLLIN };

	while (lkl_sys_poll(&pfd, 1, 0) > 0) {
		long n = lkl_sys_read(clip_pipe, clip_buf + clip_len, sizeof(clip_buf) - 1 - clip_len);

		if (n <= 0 || clip_len + (size_t)n >= sizeof(clip_buf) - 1) {
			if (n > 0)
				clip_len += (size_t)n;
			clip_buf[clip_len] = 0;
			lkl_sys_close(clip_pipe);
			clip_pipe = -1;
			if (clip_len)
				send_clip_offer();
			return;
		}
		clip_len += (size_t)n;
	}
	if (now > clip_since && now - clip_since > 1000000000ULL) {
		clip_buf[clip_len] = 0;
		lkl_sys_close(clip_pipe);
		clip_pipe = -1;
		if (clip_len)
			send_clip_offer();
	}
}

static uint32_t text_input_id, ti_entered, ti_purpose;
static int ti_pending_enable, ti_enabled;
static uint64_t last_click_ns, ti_open_at, last_ti_popup_ns, enter_at, last_phys_key_ns;
static char ti_pending_surr[512], ti_surrounding[512];

/* The active top-level window has the keyboard as soon as there are both:
 * a visible secondary xdg_toplevel takes focus while open, returning to
 * main_surface when it closes. */
static void keyboard_focus(void)
{
	static const uint32_t none[1];
	uint32_t target = main_surface;

	if (!keyboard_id || !main_surface)
		return;
	for (int i = popup_count - 1; i >= 0; i--) {
		if (popups[i].id && popups[i].toplevel && popup_has_content(&popups[i])) {
			target = popups[i].surface;
			break;
		}
	}
	if (keyboard_inside && keyboard_surface == target)
		return;
	if (keyboard_inside && keyboard_surface)
		event(keyboard_id, 2, "uu", serial++, keyboard_surface);   /* leave */
	keyboard_inside = 1;
	keyboard_surface = target;
	/* enter, then "modifiers" as a real keyboard would send, unless there
	 * is no key map: Chromium then has no keyboard state to put them in,
	 * and crashes on it. */
	event(keyboard_id, 1, "uua", serial++, target, none, 0);
	if (has_keymap)
		event(keyboard_id, 4, "uuuuu", serial++, 0, 0, 0, 0);
	if (clip_len && !clip_offer_id)
		send_clip_offer();
	if (text_input_id && ti_entered != target) {
		if (ti_entered)
			event(text_input_id, 1, "u", ti_entered);   /* text_input.leave */
		ti_entered = target;
		event(text_input_id, 0, "u", target);               /* text_input.enter */
	}
}

/* Tells the client it may draw the next frame, at the pace of the screen. */
static void frame_tick(uint64_t now)
{
	if (!callback_count || now - last_frame < frame_ns)
		return;
	last_frame = now;
	for (int i = 0; i < callback_count; i++) {
		event(callbacks[i], 0, "u", (uint32_t)(now / 1000000));   /* wl_callback.done */
		event(1, 1, "u", callbacks[i]);
	}
	callback_count = 0;
}

/* Leaving: see wl_close(). A browser run as one process closes its window at
 * once and then takes seconds to write things down, without ever ending:
 * with 2.5 s after the window was gone its cookies were not on the disk yet,
 * with 8 s in all they were. */
#define CLOSE_NS 8000000000ULL

static uint64_t closing_since;

/* ---------- requests, from the client ---------- */

static int take_fd(void)
{
	int fd;

	if (!fd_count)
		return -1;
	fd = received_fds[fd_head];
	fd_head = (fd_head + 1) % 64;
	fd_count--;
	return fd;
}

static void bind_global(const uint32_t *w)
{
	uint32_t name = w[0], len = w[1];
	const uint32_t *rest = w + 2 + (len + 3) / 4;
	uint32_t version = rest[0], id = rest[1];
	struct object *o;

	if (!name || name > sizeof(globals) / sizeof(globals[0]))
		return;
	if (gx_trace)
		host_log("gx: wayland: bound %s version %u as %u\n", globals[name - 1].interface, version, id);
	o = create(id, globals[name - 1].type, version);
	switch (o->type) {
	case T_SHM:
		event(id, 0, "u", 0);   /* ARGB8888 */
		event(id, 0, "u", 1);   /* XRGB8888 */
		break;
	case T_SEAT:
		event(id, 0, "u", 1 | 2);   /* pointer and keyboard (touch is translated to wl_pointer) */
		if (version >= 2)
			event(id, 1, "s", "seat0");
		break;
	case T_OUTPUT:
		output_id = id;
		event(id, 0, "iiiiissi", 0, 0, 137, 77, 0, "gx", "screen", 0);
		/* In the window's units: the client has wl_scale from wp_fractional_scale_v1. */
		event(id, 1, "uiii", 3, wl_width, wl_height, 60000);
		if (version >= 2) {
			event(id, 3, "i", 1);   /* scale */
			event(id, 2, "");       /* done */
		}
		break;
	}
}

static void request(uint32_t id, uint16_t opcode, const uint32_t *w, uint32_t words)
{
	/* Server-allocated wl_data_offer objects (clipboard paste target). */
	if (id >= SERVER_ID_BASE) {
		if (opcode == 1) {            /* receive(mime_type, fd) */
			int fd = take_fd();

			if (fd >= 0) {
				size_t off = 0;

				while (off < clip_len) {
					long n = lkl_sys_write(fd, clip_buf + off, clip_len - off);

					if (n <= 0)
						break;
					off += (size_t)n;
				}
				lkl_sys_close(fd);
			}
		} else if (opcode == 2) {     /* destroy */
			if (id == clip_offer_id)
				clip_offer_id = 0;
		}
		return;
	}
	struct object *o = id < MAX_OBJECTS ? &objects[id] : &objects[0];

	if (gx_trace)
		host_log("gx: wayland: %s@%u request %u (%u words)\n",
			 type_names[o->type], id, opcode, words);
	switch (o->type) {
	case T_DISPLAY:
		if (opcode == 0) {            /* sync */
			event(w[0], 0, "u", serial++);
			event(1, 1, "u", w[0]);
		} else if (opcode == 1) {     /* get_registry */
			create(w[0], T_REGISTRY, 1);
			for (uint32_t i = 0; i < sizeof(globals) / sizeof(globals[0]); i++)
				if ((globals[i].type != T_VIEWPORTER && globals[i].type != T_FRACTION_MANAGER) ||
				    scalable)
					event(w[0], 0, "usu", i + 1, globals[i].interface, globals[i].version);
		}
		break;
	case T_REGISTRY:
		if (opcode == 0)
			bind_global(w);
		break;
	case T_COMPOSITOR:
		create(w[0], opcode == 0 ? T_SURFACE : T_REGION, o->version);
		if (opcode == 1)
			region_alloc(w[0]);
		break;
	case T_SUBCOMPOSITOR:
		if (opcode == 1) {            /* get_subsurface(new id, surface, parent) */
			/* A surface that goes with another, at a place the client
			 * gives outright: what a browser draws the list under its
			 * address in. It is laid over the window like a popup. */
			struct popup *p;

			create(w[0], T_SUBSURFACE, 1)->surface = w[1];
			p = popup_of(w[1]);
			if (!p)
				p = popup_insert_subsurface(w[2]);
			if (p) {
				struct popup *above = popup_of(w[2]);

				p->id = w[0];
				p->surface = w[1];
				p->xdg = 0;
				p->toplevel = 0;
				p->parent = w[2];
				p->from_x = above ? above->x : 0;
				p->from_y = above ? above->y : 0;
				p->rel_x = p->rel_y = 0;
				p->x = p->from_x;
				p->y = p->from_y;
			}
		}
		break;
	case T_SHM:
		if (opcode == 0) {            /* create_pool: an fd came with it */
			struct object *pool = create(w[0], T_POOL, 1);
			int fd = take_fd();

			pool->pool = MAX_POOLS;
			for (uint32_t i = 0; i < MAX_POOLS && fd >= 0; i++) {
				if (pools[i].refs)
					continue;
				pools[i].fd = fd;
				pools[i].refs = 1;
				pool->pool = i;
				fd = -1;
			}
			if (fd >= 0)
				lkl_sys_close(fd);
		}
		break;
	case T_POOL:
		if (opcode == 0) {            /* create_buffer */
			struct object *buffer = create(w[0], T_BUFFER, 1);

			buffer->pool = o->pool;
			buffer->offset = w[1];
			buffer->width = w[2];
			buffer->height = w[3];
			buffer->stride = w[4];
			if (o->pool < MAX_POOLS)
				pools[o->pool].refs++;
		} else if (opcode == 1) {     /* destroy: its buffers keep the memory */
			pool_unref(o->pool);
			delete_id(id);
		}
		break;
	case T_BUFFER:
		if (opcode == 0) {
			if (id == main_buffer)
				main_buffer = 0;
			pool_unref(o->pool);
			delete_id(id);
		}
		break;
	case T_SURFACE:
		if (opcode == 0) {            /* destroy */
			if (id == main_surface)
				main_surface = 0;
			popup_destroy_children(id);
			if (popup_of(id))
				popup_gone(popup_of(id));
			surf_input_free(id);
			delete_id(id);
		} else if (opcode == 1) {     /* attach */
			o->pending = w[0];
			o->attached = 1;
		} else if ((opcode == 2 || opcode == 9) && words >= 4) {   /* damage / damage_buffer */
			if (id == main_surface) {
				int32_t dy = (int32_t)w[1], dh = (int32_t)w[3];

				if (opcode == 2 && wl_scale > 1.01f) {
					dy = (int32_t)(dy * wl_scale);
					dh = (int32_t)(dh * wl_scale + 1.0f);
				}
				damage_add(dy, dh);
			}
		} else if (opcode == 3) {     /* frame */
			if (callback_count < MAX_CALLBACKS)
				callbacks[callback_count++] = w[0];
			else
				event(1, 1, "u", w[0]);
		} else if (opcode == 5) {     /* set_input_region */
			struct surf_input *si = surf_input_get(id, 1);

			if (si) {
				if (!w[0]) {
					si->pending.mode = INPUT_FULL;
					si->pending.count = 0;
				} else {
					struct region_data *r = region_of(w[0]);

					if (r && r->count > 0) {
						si->pending.mode = INPUT_RECTS;
						si->pending.count = r->count;
						memcpy(si->pending.rects, r->rects,
						       (size_t)r->count * sizeof(r->rects[0]));
					} else {
						si->pending.mode = INPUT_EMPTY;
						si->pending.count = 0;
					}
				}
				si->has_pending = 1;
			}
		} else if (opcode == 6) {
			commit(id);
		}
		break;
	case T_SEAT:
		if (opcode == 0) {
			create(w[0], T_POINTER, o->version);
			seat_add(pointer_ids, pointer_entered, w[0]);
			if (!pointer_id) {
				pointer_id = w[0];
				pointer_inside = 0;
			}
		} else if (opcode == 1) {
			/* The key map is a file of the guest's (a standard one,
			 * put there when its root was made); without it, a key
			 * map of format 0, "none", and no keys. */
			int map = lkl_sys_open(KEYMAP_PATH, LKL_O_RDONLY, 0);
			struct lkl_stat st;

			create(w[0], T_KEYBOARD, o->version);
			seat_add(keyboard_ids, keyboard_entered, w[0]);
			if (!keyboard_id) {
				keyboard_id = w[0];
				keyboard_inside = 0;
				keyboard_surface = 0;
			}
			has_keymap = map >= 0 && !lkl_sys_fstat(map, &st) && st.st_size > 0;
			if (!has_keymap) {
				if (map >= 0)
					lkl_sys_close(map);
				map = lkl_sys_open("/dev/null", LKL_O_RDONLY, 0);
			}
			if (map >= 0) {
				flush();
				event(w[0], 0, "uu", has_keymap ? 1 : 0, has_keymap ? (uint32_t)st.st_size : 0);
				flush_with_fd(map);
				lkl_sys_close(map);
			}
			if (has_keymap && o->version >= 4)
				event(w[0], 5, "ii", 25, 400);   /* repeat_info: 25/s after 400 ms */
			keyboard_focus();
		} else if (opcode == 2) {
			create(w[0], T_TOUCH, o->version);
			seat_add(touch_ids, NULL, w[0]);
			if (!touch_id)
				touch_id = w[0];
		}
		break;
	case T_WM_BASE:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {
			static int next;

			create(w[0], T_POSITIONER, 1);
			memset(&positioners[next], 0, sizeof(positioners[next]));
			positioners[next].id = w[0];
			next = (next + 1) % MAX_POSITIONERS;
		} else if (opcode == 2) {     /* get_xdg_surface */
			create(w[0], T_XDG_SURFACE, o->version)->surface = w[1];
			if (w[1] < MAX_OBJECTS)
				objects[w[1]].xdg = w[0];
		}
		break;
	case T_XDG_SURFACE:
		if (opcode == 0) {
			struct popup *p = popup_of(o->surface);

			if (o->surface < MAX_OBJECTS && objects[o->surface].xdg == id)
				objects[o->surface].xdg = 0;
			if (p && p->xdg == id)
				popup_gone(p);
			delete_id(id);
		} else if (opcode == 1) {     /* get_toplevel */
			create(w[0], T_TOPLEVEL, o->version)->surface = o->surface;
			if (o->surface < MAX_OBJECTS)
				objects[o->surface].toplevel = w[0];
			if (main_surface && o->surface != main_surface && !popup_of(o->surface)) {
				struct popup *p = popup_insert(popup_count);

				if (p) {
					p->id = w[0];
					p->surface = o->surface;
					p->xdg = id;
					p->toplevel = 1;
					p->x = -o->offset;
					p->y = -o->stride;
					p->geo_x = o->offset;
					p->geo_y = o->stride;
					popup_reattach_children(o->surface, p->x, p->y);
				}
			}
		} else if (opcode == 2) {     /* get_popup(new id, parent, positioner) */
			struct object *parent = &objects[w[1] < MAX_OBJECTS ? w[1] : 0];
			struct popup *above = popup_of(parent->surface), *p = NULL;
			const struct positioner *q = NULL;
			/* Where the parent's own (0, 0) is on the screen: a window's
			 * is where its frame starts in its picture. */
			int32_t x0 = above ? above->x + parent->offset : parent->offset;
			int32_t y0 = above ? above->y + parent->stride : parent->stride;
			int32_t x = 0, y = 0;

			create(w[0], T_POPUP, o->version)->surface = o->surface;
			for (int i = 0; i < MAX_POSITIONERS; i++)
				if (positioners[i].id == w[2])
					q = &positioners[i];
			if (q) {
				p = popup_of(o->surface);
				if (p)
					popup_gone(p);
				p = popup_insert(popup_count);
			}
			if (q && p) {
				place_popup(q, x0, y0, &x, &y);
				p->id = w[0];
				p->surface = o->surface;
				p->xdg = id;
				p->parent = parent->surface ? parent->surface : main_surface;
				/* Its picture has a frame of its own around what
				 * the positioner speaks of. */
				p->x = x - o->offset;
				p->y = y - o->stride;
				p->geo_x = o->offset;
				p->geo_y = o->stride;
				p->pos_w = q->width;
				p->pos_h = q->height;
				popup_reattach_children(o->surface, p->x, p->y);
			}
			if (output_id && o->surface)
				event(o->surface, 0, "u", output_id);    /* wl_surface.enter */
			event(w[0], 0, "iiii", x - x0, y - y0, q ? q->width : 1, q ? q->height : 1);
			event(id, 0, "u", serial++);
		} else if (opcode == 3) {     /* set_window_geometry: the frame in the picture */
			struct popup *p = popup_of(o->surface);
			int32_t dx = o->offset - (int32_t)w[0];
			int32_t dy = o->stride - (int32_t)w[1];

			o->offset = (int32_t)w[0];
			o->stride = (int32_t)w[1];
			if (p) {
				p->x += dx;
				p->y += dy;
				p->geo_x = (int32_t)w[0];
				p->geo_y = (int32_t)w[1];
				if (words >= 4) {
					p->geo_w = (int32_t)w[2];
					p->geo_h = (int32_t)w[3];
				}
				popup_shift_children(p->surface, dx, dy, 0);
			}
		}
		break;
	case T_TOUCH:
	case T_POINTER:
	case T_KEYBOARD:
		if ((o->type == T_POINTER && opcode == 1) || (o->type != T_POINTER && opcode == 0)) {
			seat_del(touch_ids, NULL, id);
			seat_del(pointer_ids, pointer_entered, id);
			seat_del(keyboard_ids, keyboard_entered, id);
			if (id == touch_id)
				touch_id = seat_first(touch_ids);
			if (id == pointer_id) {
				pointer_id = seat_first(pointer_ids);
				pointer_inside = 0;
				pointer_surface = 0;
				pointer_buttons = 0;
				pointer_dx = pointer_dy = 0;
			}
			if (id == keyboard_id) {
				keyboard_id = seat_first(keyboard_ids);
				keyboard_inside = 0;
				keyboard_surface = 0;
			}
			delete_id(id);
		}
		break;
	case T_POSITIONER:
		for (int i = 0; i < MAX_POSITIONERS; i++) {
			struct positioner *q = &positioners[i];

			if (q->id != id)
				continue;
			if (opcode == 0) {
				q->id = 0;
			} else if (opcode == 1) {
				q->width = w[0];
				q->height = w[1];
			} else if (opcode == 2) {
				q->x = w[0];
				q->y = w[1];
				q->w = w[2];
				q->h = w[3];
			} else if (opcode == 3) {
				q->anchor = w[0];
			} else if (opcode == 4) {
				q->gravity = w[0];
			} else if (opcode == 6) {
				q->dx = w[0];
				q->dy = w[1];
			}
		}
		if (opcode == 0)
			delete_id(id);
		break;
	case T_POPUP:
		if (opcode == 0) {
			struct popup *p = popup_of(o->surface);

			if (p && p->id == id)
				popup_gone(p);
			delete_id(id);
		} else if (opcode == 1) {     /* grab(seat, serial) */
			struct popup *p = popup_of(o->surface);

			if (p && p->id == id)
				p->grabbed = 1;
		}
		break;
	case T_TOPLEVEL:
		if (opcode == 0) {
			struct popup *p = popup_of(o->surface);

			if (o->surface < MAX_OBJECTS && objects[o->surface].toplevel == id) {
				objects[o->surface].toplevel = 0;
				objects[o->surface].configured = 0;
			}
			if (p && p->id == id)
				popup_gone(p);
			delete_id(id);
		} else if (opcode >= 9 && opcode <= 12 && o->surface < MAX_OBJECTS &&
			   objects[o->surface].configured) {
			/* set and unset maximized, set and unset full-screen: it
			 * is told what it is, which it waits for. Full-screen
			 * until it is undone: a browser going full-screen asks to
			 * be maximized no more, and was told it was not full-screen
			 * either, and gave up on it two seconds later. */
			static int said;
			static const char *const names[] = { "maximized", "not maximized",
							     "full-screen", "not full-screen" };

			if (said < 40 && ++said)
				host_log("gx: wayland: the window asks to be %s\n", names[opcode - 9]);
			if (opcode == 11 || opcode == 12)
				objects[o->surface].full_screen = opcode == 11;
			configure_window(&objects[o->surface]);
		}
		break;
	case T_SUBSURFACE:
		if (opcode <= 3) {
			struct popup *p = popup_of(o->surface);

			if (p && p->id == id && opcode == 0) {
				popup_gone(p);
			} else if (p && p->id == id && opcode == 1) {   /* set_position, in its parent */
				int32_t old_x = p->x, old_y = p->y;

				p->rel_x = (int32_t)w[0];
				p->rel_y = (int32_t)w[1];
				p->x = p->from_x + p->rel_x;
				p->y = p->from_y + p->rel_y;
				popup_shift_children(p->surface, p->x - old_x, p->y - old_y, 0);
			} else if (p && p->id == id && (opcode == 2 || opcode == 3)) {   /* place_above / place_below */
				int pi = (int)(p - popups);
				struct popup *sib = popup_of(w[0]);

				if (w[0] == main_surface && opcode == 2 && p->parent == main_surface) {
					popup_move(pi, 0);
					compose();
				} else if (sib && sib != p && !sib->xdg && sib->parent == p->parent) {
					int si = (int)(sib - popups);
					int target = opcode == 2 ? (pi < si ? si : si + 1) : (pi < si ? si - 1 : si);

					popup_move(pi, target);
					compose();
				}
			}
		}
		if (opcode == 0)
			delete_id(id);
		break;
	case T_REGION:
		if (opcode == 0) {
			region_free(id);
			delete_id(id);
		} else if (opcode == 1 && words >= 4) {     /* add(x, y, width, height) */
			region_add(region_of(id), (int32_t)w[0], (int32_t)w[1],
				   (int32_t)w[2], (int32_t)w[3]);
		} else if (opcode == 2 && words >= 4) {     /* subtract(x, y, width, height) */
			region_subtract(region_of(id), (int32_t)w[0], (int32_t)w[1],
					(int32_t)w[2], (int32_t)w[3]);
		}
		break;
	case T_OUTPUT:
		if (opcode == 0)
			delete_id(id);
		break;
	case T_DATA_MANAGER:
		create(w[0], opcode == 0 ? T_DATA_SOURCE : T_DATA_DEVICE, o->version);
		if (opcode == 1) {
			data_device_id = w[0];
			if (clip_len)
				send_clip_offer();
		}
		break;
	case T_DATA_SOURCE:
		if (opcode == 0) {            /* offer: a kind of data it can give */
			const char *mime = (const char *)&w[1];

			/* The first kind of plain text is the one we will ask for. */
			if (!o->attached && !strncmp(mime, "text/plain", 10) &&
			    w[0] <= sizeof(source_mime[0])) {
				o->attached = 1;
				memcpy(source_mime[id % 8], mime, w[0]);
				source_mime_id[id % 8] = id;
			}
		} else if (opcode == 1) {
			if (id == selection)
				selection = 0;
			delete_id(id);
		}
		break;
	case T_DATA_DEVICE:
		if (opcode == 0) {            /* start_drag(source, origin, icon, serial): unsupported, cancel cleanly */
			if (words >= 1 && w[0] && w[0] < MAX_OBJECTS &&
			    objects[w[0]].type == T_DATA_SOURCE)
				event(w[0], 2, "");   /* wl_data_source.cancelled */
		} else if (opcode == 1) {     /* set_selection: something was copied */
			if (selection && selection != w[0] && selection < MAX_OBJECTS &&
			    objects[selection].type == T_DATA_SOURCE)
				event(selection, 2, "");   /* cancelled */
			selection = w[0];
			selection_mime[0] = 0;
			if (selection && source_mime_id[selection % 8] == selection)
				strcpy(selection_mime, source_mime[selection % 8]);
			selection_changes++;
			if (edit_state == EDIT_IDLE) {
				if (selection && selection_mime[0])
					clip_start_read();
				else if (!selection)
					clip_len = 0;
			}
		} else if (opcode == 2) {
			if (id == data_device_id)
				data_device_id = 0;
			delete_id(id);
		}
		break;
	case T_DECORATION_MANAGER:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {     /* get_toplevel_decoration */
			struct object *toplevel = w[1] < MAX_OBJECTS ? &objects[w[1]] : &objects[0];

			create(w[0], T_DECORATION, 1)->surface = toplevel->surface;
			event(w[0], 0, "u", 2);   /* configure: the server's side */
			if (toplevel->surface < MAX_OBJECTS && objects[toplevel->surface].configured)
				event(objects[toplevel->surface].xdg, 0, "u", serial++);
		}
		break;
	case T_DECORATION:
		if (opcode == 0) {
			delete_id(id);
		} else {                      /* set_mode, unset_mode: ours all the same */
			event(id, 0, "u", 2);
			if (o->surface < MAX_OBJECTS && objects[o->surface].configured)
				event(objects[o->surface].xdg, 0, "u", serial++);
		}
		break;
	case T_VIEWPORTER:
		if (opcode == 0)
			delete_id(id);
		else if (opcode == 1)         /* get_viewport(new id, surface) */
			create(w[0], T_VIEWPORT, 1)->surface = w[1];
		break;
	case T_VIEWPORT:
		if (opcode == 0) {            /* destroy */
			if (o->surface < MAX_OBJECTS)
				objects[o->surface].vp_w = objects[o->surface].vp_h = 0;
			delete_id(id);
		} else if (opcode == 2 && words >= 2 && o->surface < MAX_OBJECTS) {   /* set_destination */
			int32_t vw = (int32_t)w[0], vh = (int32_t)w[1];

			objects[o->surface].vp_w = vw > 0 ? vw : 0;
			objects[o->surface].vp_h = vh > 0 ? vh : 0;
		}
		break;
	case T_FRACTION_MANAGER:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {     /* get_fractional_scale(new id, surface) */
			create(w[0], T_FRACTION, 1);
			event(w[0], 0, "u", (uint32_t)(wl_scale * 120 + 0.5f));   /* preferred_scale */
		}
		break;
	case T_FRACTION:
		if (opcode == 0)
			delete_id(id);
		break;
	case T_RELATIVE_MANAGER:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {     /* get_relative_pointer */
			create(w[0], T_RELATIVE_POINTER, 1);
			relative_id = w[0];
		}
		break;
	case T_RELATIVE_POINTER:
		if (opcode == 0) {
			if (id == relative_id)
				relative_id = 0;
			delete_id(id);
		}
		break;
	case T_CONSTRAINTS:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {     /* lock_pointer: granted at once */
			create(w[0], T_LOCKED, 1);
			locked_id = w[0];
			event(w[0], 0, "");       /* locked */
		} else if (opcode == 2) {     /* confine_pointer: it cannot leave the screen anyway */
			create(w[0], T_CONFINED, 1);
			event(w[0], 0, "");       /* confined */
		}
		break;
	case T_LOCKED:
	case T_CONFINED:
		if (opcode == 0) {
			if (id == locked_id)
				locked_id = 0;
			delete_id(id);
		}
		break;
	case T_TEXT_INPUT_MANAGER:
		if (opcode == 0) {
			delete_id(id);
		} else if (opcode == 1) {     /* get_text_input(new id, seat) */
			create(w[0], T_TEXT_INPUT, o->version);
			text_input_id = w[0];
			ti_entered = 0;
			ti_pending_enable = ti_enabled = 0;
			ti_pending_surr[0] = ti_surrounding[0] = 0;
			if (keyboard_surface) {
				ti_entered = keyboard_surface;
				event(text_input_id, 0, "u", keyboard_surface);   /* enter */
			}
		}
		break;
	case T_TEXT_INPUT:
		if (opcode == 0) {            /* destroy */
			if (id == text_input_id) {
				text_input_id = ti_entered = 0;
				ti_pending_enable = ti_enabled = 0;
				ti_pending_surr[0] = ti_surrounding[0] = 0;
				ti_open_at = 0;
			}
			delete_id(id);
		} else if (opcode == 1) {     /* enable */
			ti_pending_enable = 1;
		} else if (opcode == 2) {     /* disable */
			ti_pending_enable = 0;
			ti_enabled = 0;
			ti_pending_surr[0] = ti_surrounding[0] = 0;
			ti_open_at = 0;
		} else if (opcode == 3 && words >= 2) {   /* set_surrounding_text(text, cursor, anchor) */
			uint32_t slen = w[0];
			size_t avail = (size_t)(words - 1) * 4;

			if (slen > 0 && slen <= avail) {
				size_t copy = slen - 1;

				if (copy >= sizeof(ti_pending_surr))
					copy = sizeof(ti_pending_surr) - 1;
				memcpy(ti_pending_surr, &w[1], copy);
				ti_pending_surr[copy] = 0;
			} else {
				ti_pending_surr[0] = 0;
			}
		} else if (opcode == 5) {     /* set_content_type(hint, purpose) */
			if (words >= 2)
				ti_purpose = w[1];
		} else if (opcode == 7) {     /* commit */
			uint64_t now = host_now_ns();
			int became_enabled = ti_pending_enable && !ti_enabled;

			ti_enabled = ti_pending_enable;
			if (ti_enabled)
				memcpy(ti_surrounding, ti_pending_surr, sizeof(ti_surrounding));
			else
				ti_surrounding[0] = 0;
			if (ti_enabled && !pointer_buttons && last_click_ns && now - last_click_ns < 2500000000ULL &&
			    now - last_ti_popup_ns > 600000000ULL && !ti_open_at &&
			    (became_enabled || now - last_click_ns < 1500000000ULL))
				ti_open_at = now + 40000000ULL;
		}
		break;
	}
}

/* ---------- what the user does ---------- */

static void edit_start(void);

/*
 * Text reaches the client as the keys of a keyboard, because chromium-shell
 * takes it no other way: it replaces its input method with a dummy, so the
 * text-input protocols an on-screen keyboard would use go unanswered. The key
 * map we hand out is the standard US one, which is what turns these numbers
 * (Linux's own for each key) back into characters. Characters that keyboard
 * does not have are dropped.
 */
static void press_key(uint32_t key, int shift, uint32_t ms)
{
	if (!keyboard_id || !keyboard_inside || !has_keymap)
		return;
	if (shift) {
		event(keyboard_id, 3, "uuuu", serial++, ms, 42, 1);     /* left shift */
		event(keyboard_id, 4, "uuuuu", serial++, 1, 0, 0, 0);   /* modifiers */
	}
	event(keyboard_id, 3, "uuuu", serial++, ms, key, 1);
	event(keyboard_id, 3, "uuuu", serial++, ms, key, 0);
	if (shift) {
		event(keyboard_id, 3, "uuuu", serial++, ms, 42, 0);
		event(keyboard_id, 4, "uuuuu", serial++, 0, 0, 0, 0);
	}
}

static int popup_bounds_contains(const struct popup *p, int x, int y)
{
	const struct object *o = p->surface < MAX_OBJECTS ? &objects[p->surface] : &objects[0];
	int32_t lw = o->vp_w > 0 ? o->vp_w : p->width;
	int32_t lh = o->vp_h > 0 ? o->vp_h : p->height;

	if (p->geo_w > 0 && p->geo_h > 0 &&
	    x >= p->x + p->geo_x && x < p->x + p->geo_x + p->geo_w &&
	    y >= p->y + p->geo_y && y < p->y + p->geo_y + p->geo_h)
		return 1;
	if (p->pos_w > 0 && p->pos_h > 0) {
		int32_t gx = p->geo_w > 0 ? p->geo_x : (p->xdg < MAX_OBJECTS ? objects[p->xdg].offset : 0);
		int32_t gy = p->geo_h > 0 ? p->geo_y : (p->xdg < MAX_OBJECTS ? objects[p->xdg].stride : 0);

		if (x >= p->x + gx && x < p->x + gx + p->pos_w &&
		    y >= p->y + gy && y < p->y + gy + p->pos_h)
			return 1;
	}
	if (lw > 1 && lh > 1 && x >= p->x && x < p->x + lw && y >= p->y && y < p->y + lh)
		return 1;
	return 0;
}

static int popup_visual_contains(const struct popup *p, int x, int y)
{
	if (popup_bounds_contains(p, x, y))
		return 1;
	for (int i = 0; i < popup_count; i++)
		if (popup_is_descendant_subsurface(&popups[i], p->surface) &&
		    popup_visible(&popups[i]) && popup_bounds_contains(&popups[i], x, y))
			return 1;
	return 0;
}

/* Resolve the topmost interactive surface under screen coordinates (x, y).
 * Walks packed popups[] from top to bottom. Click-through subsurfaces
 * (INPUT_EMPTY, such as Firefox's MozContainerWayland rendering canvases)
 * route hits to their nearest interactive ancestor (xdg_popup, GDK subsurface
 * popup, visible secondary xdg_toplevel, or main_surface) in owner-local coords. */
static int surface_hit(int x, int y, uint32_t *out_surf, int *out_dx, int *out_dy)
{
	*out_surf = main_surface;
	*out_dx = 0;
	*out_dy = 0;
	if (!main_surface)
		return 0;
	for (int i = popup_count - 1; i >= 0; i--) {
		const struct popup *p = &popups[i];
		int mode;

		if (!p->id || !popup_visible(p))
			continue;
		mode = surface_input_mode(p->surface);
		if (mode != INPUT_EMPTY) {
			if (p->toplevel && !popup_has_content(p))
				continue;
			if (!popup_visual_contains(p, x, y))
				continue;
			if (mode == INPUT_RECTS && !surface_input_contains(p->surface, x - p->x, y - p->y))
				continue;
			*out_surf = p->surface;
			*out_dx = p->x;
			*out_dy = p->y;
			return 1;
		}
		/* Click-through subsurface: if its visible buffer covers (x, y),
		 * walk up to its owning interactive popup/window. */
		if (popup_bounds_contains(p, x, y)) {
			uint32_t cur = p->parent;

			for (int depth = 0; depth < MAX_POPUPS && cur; depth++) {
				const struct popup *owner;
				int om;

				if (cur == main_surface)
					break;
				owner = popup_of(cur);
				if (!owner || !popup_visible(owner))
					break;
				om = surface_input_mode(owner->surface);
				if (om == INPUT_EMPTY) {
					cur = owner->parent;
					continue;
				}
				if (owner->toplevel && !popup_has_content(owner))
					break;
				if (om == INPUT_FULL ||
				    surface_input_contains(owner->surface, x - owner->x, y - owner->y)) {
					*out_surf = owner->surface;
					*out_dx = owner->x;
					*out_dy = owner->y;
					return 1;
				}
				break;
			}
		}
	}
	return 1;
}

static int popup_is_ancestor_or_same(uint32_t ancestor, uint32_t surf)
{
	uint32_t cur = surf;

	for (int depth = 0; depth < MAX_POPUPS && cur; depth++) {
		const struct popup *p;

		if (cur == ancestor)
			return 1;
		if (cur == main_surface)
			return 0;
		p = popup_of(cur);
		if (!p)
			return 0;
		cur = p->parent;
	}
	return 0;
}

/* Dismiss grabbed xdg_popups when a pointer button is pressed outside them
 * (and outside their descendant popups), topmost child first. */
static void popup_dismiss_grabbed(uint32_t target_surf)
{
	for (int i = popup_count - 1; i >= 0; i--) {
		struct popup *p = &popups[i];

		if (p->id && p->xdg && !p->toplevel && p->grabbed &&
		    !popup_is_ancestor_or_same(p->surface, target_surf)) {
			event(p->id, 1, "");   /* xdg_popup.popup_done */
			p->grabbed = 0;
		}
	}
}

static int popup_dismiss_any_grabbed(void)
{
	int closed = 0;

	for (int i = popup_count - 1; i >= 0; i--) {
		struct popup *p = &popups[i];

		if (p->id && p->xdg && !p->toplevel && p->grabbed) {
			event(p->id, 1, "");   /* xdg_popup.popup_done */
			p->grabbed = 0;
			closed = 1;
		}
	}
	return closed;
}

static int close_top_secondary(void)
{
	for (int i = popup_count - 1; i >= 0; i--) {
		struct popup *p = &popups[i];

		if (p->id && p->toplevel && popup_has_content(p)) {
			event(p->id, 1, "");   /* xdg_toplevel.close */
			return 1;
		}
	}
	return 0;
}

/* Ensure the pointer is entered on whichever interactive surface lies under
 * (pointer_x, pointer_y), using surface-local coords. While a pointer button
 * is held, maintain an implicit grab on the current surface so a popup opening
 * under the cursor during button-down does not receive a stray button-up. */
static int pointer_enter(void)
{
	uint32_t surf = main_surface;
	int dx = 0, dy = 0;

	if (!pointer_id || !main_surface)
		return 0;
	if (pointer_buttons && pointer_inside && pointer_surface) {
		if (pointer_surface == main_surface) {
			pointer_dx = pointer_dy = 0;
			return 0;
		}
		struct popup *held = popup_of(pointer_surface);

		if (held && popup_visible(held)) {
			pointer_dx = held->x;
			pointer_dy = held->y;
			return 0;
		}
	}
	surface_hit(pointer_x, pointer_y, &surf, &dx, &dy);
	pointer_dx = dx;
	pointer_dy = dy;
	if (!pointer_inside || pointer_surface != surf) {
		if (pointer_inside && pointer_surface) {
			event(pointer_id, 1, "uu", serial++, pointer_surface);   /* leave */
			pointer_frame();
		}
		pointer_inside = 1;
		pointer_surface = surf;
		event(pointer_id, 0, "uuff", serial++, surf, pointer_x - dx, pointer_y - dy);
		return 1;
	}
	return 0;
}

static void pointer_frame(void)
{
	if (pointer_id && objects[pointer_id].version >= 5)
		event(pointer_id, 5, "");
}

int wl_full_screen(void)
{
	return main_surface < MAX_OBJECTS && objects[main_surface].full_screen;
}

/* A key with Control held. */
static void press_control(uint32_t key, uint32_t ms)
{
	if (!keyboard_id || !keyboard_inside || !has_keymap)
		return;
	event(keyboard_id, 3, "uuuu", serial++, ms, 29, 1);     /* left control */
	event(keyboard_id, 4, "uuuuu", serial++, 4, 0, 0, 0);
	event(keyboard_id, 3, "uuuu", serial++, ms, key, 1);
	event(keyboard_id, 3, "uuuu", serial++, ms, key, 0);
	event(keyboard_id, 3, "uuuu", serial++, ms, 29, 0);
	event(keyboard_id, 4, "uuuuu", serial++, 0, 0, 0, 0);
}

static void type_text(const char *text, uint32_t ms)
{
	/* The keys of a US keyboard, by the character each gives alone and
	 * with shift, in the order of their numbers from 2 on. */
	static const char plain[] = "1234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./";
	static const char shifted[] = "!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?";

	for (; *text; text++) {
		if (*text == ' ') {
			press_key(57, 0, ms);
			continue;
		}
		for (int i = 0; i < (int)sizeof(plain) - 1; i++) {
			if (plain[i] == *text || shifted[i] == *text) {
				press_key(2 + i, plain[i] != *text, ms);
				break;
			}
		}
	}
}

/* Where the window has its address: chromium-shell's, right of its buttons,
 * unless the host says otherwise (wl_address_bar()). */
#define ADDRESS_FOCUS_NS 200000000ULL

static int address_left = 296, address_top, address_right = WL_SCREEN_WIDTH, address_bottom = 42;

void wl_address_bar(int left, int top, int right, int bottom)
{
	address_left = left;
	address_top = top;
	address_right = right;
	address_bottom = bottom;
}

static uint64_t address_touched;
static int edit_is_address;

/* A finger on the right edge of the window, where a page has its scroll bar:
 * Chromium does not let a finger take the bar (the touch goes to the page
 * under it), so there it is the mouse, which can. */
#define SCROLL_BAR_EDGE 22
/* The mouse goes on the bar itself (15 pixels wide), wherever in the edge
 * the finger is: the panel says a finger at the very edge is a few pixels
 * in from it. */
#define SCROLL_BAR_X (wl_width - 7)
static int touch_is_mouse;

static int popup_at(int x, int y)
{
	uint32_t surf = main_surface;
	int dx = 0, dy = 0;

	return surface_hit(x, y, &surf, &dx, &dy) && surf != main_surface;
}

void wl_set_screen(int width, int height)
{
	int scale = height * 120 / WL_SCREEN_HEIGHT;

	(void)width;
	/* Before the client, at once; after, on wl.c's thread (rescale()). */
	if (!scalable)
		wl_scale = scale / 120.0f;
	scalable = 1;
	__atomic_store_n(&scale_wanted, scale, __ATOMIC_SEQ_CST);
}

/* The scale to draw at: the host's, but 1 in portrait. A turned screen is a
 * square as long as its long side (glwin.c), and one of 1920 x 1920 is more
 * than the GPU has room for beside a browser full screen at 1080 x 1920. */
static int scale_now(void)
{
#ifdef __SWITCH2__
	/* The Switch 2 has the room; and its screen is 1080 pixels high, which
	 * a picture made for 720 would fill only a part of (the system does not
	 * stretch it). */
	return __atomic_load_n(&scale_wanted, __ATOMIC_SEQ_CST);
#else
	return __atomic_load_n(&portrait_wanted, __ATOMIC_SEQ_CST) ? 120 :
	       __atomic_load_n(&scale_wanted, __ATOMIC_SEQ_CST);
#endif
}

/* The console went into its dock or out of it, or the screen turned: the
 * client is told the new scale, draws its pictures that large, and glwin.c,
 * seeing wl_scale change, makes the screen again at the new size
 * (gl_screen()). The window and all else keep their size in units. */
static void rescale(void)
{
	int scale = scale_now();

	wl_scale = scale / 120.0f;
	for (uint32_t id = 1; id < MAX_OBJECTS; id++)
		if (objects[id].type == T_FRACTION)
			event(id, 0, "u", (uint32_t)scale);   /* preferred_scale */
	/* What the window is asked to be is where the client takes it up. */
	if (main_surface < MAX_OBJECTS && objects[main_surface].configured)
		configure_window(&objects[main_surface]);
	host_log("gx: wayland: %d x %d pixels\n", (int)(wl_width * wl_scale + 0.5f),
		 (int)(wl_height * wl_scale + 0.5f));
}

void wl_set_portrait(int on)
{
	(void)on;
	__atomic_store_n(&portrait_wanted, 0, __ATOMIC_SEQ_CST);
}

int wl_portrait(void)
{
	return __atomic_load_n(&portrait, __ATOMIC_SEQ_CST);
}

/* The screen turned: the output and the window are told its new size, and
 * glwin.c, seeing it, turns the picture (host_nx.c's gl_screen()). The
 * address bar is as far from the right edge as it was. */
static void turn(void)
{
	int was_width = wl_width;

	__atomic_store_n(&portrait, portrait_wanted, __ATOMIC_SEQ_CST);
	wl_width = portrait ? base_height : base_width;
	wl_height = portrait ? base_width : base_height;
	address_right += wl_width - was_width;
	if (output_id && output_id < MAX_OBJECTS && objects[output_id].type == T_OUTPUT) {
		event(output_id, 1, "uiii", 3, wl_width, wl_height, 60000);
		if (objects[output_id].version >= 2)
			event(output_id, 2, "");   /* done */
	}
	if (main_surface < MAX_OBJECTS && objects[main_surface].configured)
		configure_window(&objects[main_surface]);
	pointer_x = wl_width / 2;
	pointer_y = wl_height / 2;
	host_log("gx: wayland: the screen is now %dx%d\n", wl_width, wl_height);
}

int wl_pointer_at(int *x, int *y)
{
	*x = pointer_x;
	*y = pointer_y;
	return pointer_inside;
}

static uint64_t pending_touch_release_ns, touch_down_ns;
static uint32_t pending_touch_btn = 0x110;
static int touch_down_active, touch_long_pressed, touch_hold_x, touch_hold_y;
#define TOUCH_LONG_PRESS_NS 450000000ULL

static void pointer_to(int x, int y, uint32_t ms)
{
	pointer_x = x;
	pointer_y = y;
	if (!pointer_enter())
		event(pointer_id, 2, "uff", ms, x - pointer_dx, y - pointer_dy);
}

static void flush_touch_release(uint32_t ms)
{
	uint32_t btn;

	if (!pending_touch_release_ns)
		return;
	pending_touch_release_ns = 0;
	btn = pending_touch_btn ? pending_touch_btn : 0x110;
	if (pointer_id) {
		event(pointer_id, 3, "uuuu", serial++, ms, btn, 0);
		pointer_frame();
	}
	pointer_buttons &= ~(1u << (btn & 31));
	if (pointer_id && !pointer_buttons && pointer_enter())
		pointer_frame();
}

static void trigger_touch_long_press(uint64_t now)
{
	uint32_t ms = (uint32_t)(now / 1000000);

	touch_long_pressed = 1;
	touch_down_active = 0;
	flush_touch_release(ms);
	pointer_to(touch_hold_x, touch_hold_y, ms);
	pointer_frame();
	popup_dismiss_grabbed(pointer_surface);
	pointer_buttons |= 1u << (0x111 & 31);
	event(pointer_id, 3, "uuuu", serial++, ms, 0x111, 1);   /* right-click: Copy/Paste menu */
	pointer_frame();
	pending_touch_btn = 0x111;
	pending_touch_release_ns = now + 25000000ULL;
}

static void input(const struct cdp_input *in, uint32_t ms)
{
	static int touch_start_x, touch_start_y, touch_prev_y, touch_is_scroll;
	/* Each finger is its own touch point: two make a pinch, which Chromium
	 * zooms the page with. */
	int f = in->finger >= 0 && in->finger < WL_FINGERS ? in->finger : 0;

	if (!main_surface)
		return;
	if (touch_is_mouse && pointer_id && f == 0 &&
	    (in->type == CDP_TOUCH_MOVE || in->type == CDP_TOUCH_UP)) {
		pointer_to(SCROLL_BAR_X, in->y, ms);
		if (in->type == CDP_TOUCH_UP) {
			event(pointer_id, 3, "uuuu", serial++, ms, 0x110, 0);   /* left button up */
			pointer_buttons &= ~(1u << (0x110 & 31));
			touch_is_mouse = 0;
		}
		pointer_frame();
		if (!touch_is_mouse && !pointer_buttons && pointer_enter())
			pointer_frame();
		return;
	}
	switch (in->type) {
	case CDP_TOUCH_DOWN:
		flush_touch_release(ms);
		if (pointer_id && f == 0 && in->x >= wl_width - SCROLL_BAR_EDGE && in->y >= address_bottom &&
		    !popup_at(in->x, in->y)) {
			touch_is_mouse = 1;
			touch_down_active = 0;
			pointer_to(SCROLL_BAR_X, in->y, ms);
			pointer_buttons |= 1u << (0x110 & 31);
			event(pointer_id, 3, "uuuu", serial++, ms, 0x110, 1);   /* left button down */
			pointer_frame();
			break;
		}
		/* On the popup that is there, the topmost one, or on the window. */
		surface_hit(in->x, in->y, &touch_surface[f], &touch_dx[f], &touch_dy[f]);
		if (pointer_id && f == 0) {
			touch_start_x = touch_hold_x = in->x;
			touch_start_y = touch_hold_y = touch_prev_y = in->y;
			touch_is_scroll = 0;
			touch_long_pressed = 0;
			touch_down_active = 1;
			touch_down_ns = host_now_ns();
			pointer_to(in->x, in->y, ms);
			pointer_frame();
			break;
		}
		if (touch_id) {
			event(touch_id, 0, "uuuiff", serial++, ms, touch_surface[f], f, in->x - touch_dx[f],
			      in->y - touch_dy[f]);
			event(touch_id, 3, "");   /* frame */
		}
		break;
	case CDP_TOUCH_MOVE:
		if (pointer_id && f == 0) {
			if (touch_long_pressed)
				break;
			int dx_tot = in->x - touch_start_x;
			int dy_tot = in->y - touch_start_y;
			if (touch_is_scroll || dx_tot > 22 || dx_tot < -22 || dy_tot > 22 || dy_tot < -22) {
				int dy = touch_prev_y - in->y;
				touch_is_scroll = 1;
				touch_down_active = 0;
				touch_prev_y = in->y;
				if (dy) {
					pointer_enter();
					event(pointer_id, 4, "uuf", ms, 0, dy * 2);
					pointer_frame();
				}
			}
			break;
		}
		if (touch_id) {
			event(touch_id, 2, "uiff", ms, f, in->x - touch_dx[f], in->y - touch_dy[f]);
			event(touch_id, 3, "");
		}
		break;
	case CDP_TOUCH_UP: {
		int was_scroll = touch_is_scroll;
		int was_long = touch_long_pressed;

		if (pointer_id && f == 0) {
			touch_down_active = 0;
			touch_long_pressed = 0;
			if (!was_scroll && !was_long) {
				if (in->x >= wl_width - 44 && in->y < 38 && close_top_secondary()) {
					touch_is_scroll = 0;
					break;
				}
				pointer_to(in->x, in->y, ms);
				pointer_frame();
				popup_dismiss_grabbed(pointer_surface);
				pointer_buttons |= 1u << (0x110 & 31);
				event(pointer_id, 3, "uuuu", serial++, ms, 0x110, 1);   /* left button down */
				pointer_frame();
				pending_touch_btn = 0x110;
				pending_touch_release_ns = host_now_ns() + 25000000ULL;
			}
			touch_is_scroll = 0;
		} else if (touch_id) {
			event(touch_id, 1, "uui", serial++, ms, f);
			event(touch_id, 3, "");
		}
		if (f || was_scroll || was_long)
			break;
		{
			uint64_t now_click = host_now_ns();

			last_click_ns = now_click;
			/* A finger on the address: the keyboard, once the window has
			 * made the address what keys go to. */
			if (touch_surface[0] == main_surface && in->y >= address_top && in->y < address_bottom &&
			    in->x >= address_left && in->x < address_right)
				address_touched = now_click;
			else if (ti_enabled && !ti_open_at && now_click - last_ti_popup_ns > 600000000ULL)
				ti_open_at = now_click + 140000000ULL;
		}
		break;
	}
	case CDP_BACK:
		if (popup_dismiss_any_grabbed() || close_top_secondary())
			break;
		/* Firefox Back: Alt + Left Arrow (evdev 56 + 105) */
		if (keyboard_id && keyboard_inside && has_keymap) {
			event(keyboard_id, 3, "uuuu", serial++, ms, 56, 1);     /* left alt down */
			event(keyboard_id, 4, "uuuuu", serial++, 8, 0, 0, 0);   /* alt modifier */
			event(keyboard_id, 3, "uuuu", serial++, ms, 105, 1);    /* left arrow down */
			event(keyboard_id, 3, "uuuu", serial++, ms, 105, 0);    /* left arrow up */
			event(keyboard_id, 3, "uuuu", serial++, ms, 56, 0);     /* left alt up */
			event(keyboard_id, 4, "uuuuu", serial++, 0, 0, 0, 0);
		}
		break;
	case CDP_RELOAD:
		/* Firefox Reload: Ctrl + R (evdev 19) */
		press_control(19, ms);
		break;
	case CDP_SCROLL:
		if (pointer_id) {
			pointer_enter();
			if (in->y)
				event(pointer_id, 4, "uuf", ms, 0, in->y);   /* axis: vertical */
			if (in->x)
				event(pointer_id, 4, "uuf", ms, 1, in->x);   /* horizontal */
			pointer_frame();
		}
		break;
	case CDP_SCROLL_FINE:
		if (pointer_id) {
			pointer_enter();
			if (in->y)
				event(pointer_id, 4, "uuF", ms, 0, in->y);
			if (in->x)
				event(pointer_id, 4, "uuF", ms, 1, in->x);
			pointer_frame();
		}
		break;
	case CDP_KEY_DOWN:
	case CDP_KEY_UP:
		if (in->type == CDP_KEY_DOWN) {
			last_phys_key_ns = host_now_ns();
			address_touched = 0;
			ti_open_at = 0;
		}
		if (keyboard_id && keyboard_inside && has_keymap) {
			/* Shift, Control, Alt and the logo key: the client is
			 * told which are held (the masks of the US key map). */
			static uint32_t held;
			uint32_t key = (uint32_t)in->x, mask = key == 42 || key == 54 ? 1 : key == 29 || key == 97 ? 4 :
				key == 56 || key == 100 ? 8 : key == 125 || key == 126 ? 64 : 0;

			event(keyboard_id, 3, "uuuu", serial++, ms, key, in->type == CDP_KEY_DOWN);
			if (mask) {
				held = in->type == CDP_KEY_DOWN ? held | mask : held & ~mask;
				event(keyboard_id, 4, "uuuuu", serial++, held, 0, 0, 0);
			}
		}
		break;
	case CDP_BUTTON:
		if (pointer_id) {
			static int btn_down_x, btn_down_y;
			uint32_t bit = 1u << ((uint32_t)in->x & 31);

			if (in->y) {
				flush_touch_release(ms);
				if (in->x == 0x110 && pointer_x >= wl_width - 44 && pointer_y < 38 &&
				    close_top_secondary())
					break;
				pointer_to(pointer_x, pointer_y, ms);
				pointer_frame();
				popup_dismiss_grabbed(pointer_surface);
				if (in->x == 0x110) {
					btn_down_x = pointer_x;
					btn_down_y = pointer_y;
				}
				pointer_buttons |= bit;
				event(pointer_id, 3, "uuuu", serial++, ms, in->x, 1);
				pointer_frame();
			} else {
				int dragged = in->x == 0x110 &&
					      (abs(pointer_x - btn_down_x) > 12 || abs(pointer_y - btn_down_y) > 12);

				pointer_to(pointer_x, pointer_y, ms);
				pointer_frame();
				event(pointer_id, 3, "uuuu", serial++, ms, in->x, 0);
				pointer_frame();
				pointer_buttons &= ~bit;
				if (!pointer_buttons && pointer_enter())
					pointer_frame();
				if (in->x == 0x110 && !dragged && !last_phys_key_ns) {
					uint64_t now_click = host_now_ns();

					last_click_ns = now_click;
					if (pointer_surface == main_surface &&
					    pointer_y >= address_top && pointer_y < address_bottom &&
					    pointer_x >= address_left && pointer_x < address_right)
						address_touched = now_click;
					else if (ti_enabled && !ti_open_at && now_click - last_ti_popup_ns > 600000000ULL)
						ti_open_at = now_click + 140000000ULL;
				}
			}
		}
		break;
	case CDP_MOTION:
		if (!pointer_id)
			break;
		if (locked_id && relative_id) {
			uint64_t us = host_now_ns() / 1000;

			pointer_enter();
			event(relative_id, 0, "uuffff", (uint32_t)(us >> 32), (uint32_t)us, in->x, in->y,
			      in->x, in->y);
			pointer_frame();
		} else {
			/* Update local cursor coords at 60fps for smooth GPU arrow,
			 * but throttle Wayland motion events to ~40Hz so Firefox
			 * does not freeze from excessive hover-recomputes. */
			static uint64_t last_motion_ns;
			uint64_t now_ns = host_now_ns();

			pointer_x += in->x;
			pointer_y += in->y;
			pointer_x = pointer_x < 0 ? 0 : pointer_x >= wl_width ? wl_width - 1 : pointer_x;
			pointer_y = pointer_y < 0 ? 0 : pointer_y >= wl_height ? wl_height - 1 : pointer_y;
			if (!last_motion_ns || now_ns - last_motion_ns >= 25000000ULL) {
				last_motion_ns = now_ns;
				pointer_to(pointer_x, pointer_y, ms);
				pointer_frame();
			}
		}
		break;
	case CDP_TEXT:
		type_text(in->text, ms);
		break;
	case CDP_KEY:
		press_key(in->x, 0, ms);
		break;
	case CDP_ACTIVATE:
		if (!cdp_activate())
			press_key(28, 0, ms);
		break;
	case CDP_KEYBOARD:
		/* Y button: open Switch keyboard with current field text prefilled for editing. */
		edit_is_address = (ti_purpose == 5);
		edit_start();
		break;
	case CDP_ENTER:
		press_key(28, 0, ms);
		break;
	case CDP_BACKSPACE:
		press_key(14, 0, ms);
		break;
	case CDP_CONTROL_KEY:
		press_control(in->x, ms);
		break;
	case CDP_QUIT:
		wl_close();
		break;
	}
}

/*
 * Leaving. The window is asked to close, as a click on its cross would: a
 * browser then writes what it had not got round to writing (its cookies, a
 * page's storage, where it was) and ends by itself. It is given a while, and
 * the program is ended without it if it does not.
 */
static int close_wanted, client_gone;

void wl_close(void)
{
	__atomic_store_n(&close_wanted, 1, __ATOMIC_SEQ_CST);
}

int wl_closed(void)
{
	return __atomic_load_n(&client_gone, __ATOMIC_SEQ_CST);
}

static void leave(void)
{
	if (gx_trace) {
		gmem_report();
		gx_report_kernel_memory();
	}
	host_exit(0);
}

/*
 * Editing the text of a field with the on-screen keyboard. The keyboard has
 * to start from what the field holds, and nothing tells us what that is; but
 * the client will say if asked the way a user would: select everything (so
 * that what is typed afterwards replaces it), copy, and the text is on the
 * clipboard, which is ours to read. A field that is empty, or that does not
 * let itself be copied (a password), simply gives nothing to start from.
 */
#define EDIT_COPY_NS 500000000ULL   /* allow heavy JS pages (YouTube) time to copy */

static int edit_pipe = -1;
static uint64_t edit_since;
static uint32_t edit_changes;
static struct cdp_input edited;
static size_t edited_len;

static void edit_finish(void);

static void edit_start(void)
{
	uint32_t ms = (uint32_t)(host_now_ns() / 1000000);

	if (edit_state != EDIT_IDLE)
		return;
	edited_len = 0;
	press_control(30, ms);   /* A: select all */
	/* Instant prefill from zwp_text_input_v3 surrounding text when available. */
	if (ti_enabled && ti_surrounding[0]) {
		size_t n = strlen(ti_surrounding);

		if (n >= sizeof(edited.text))
			n = sizeof(edited.text) - 1;
		memcpy(edited.text, ti_surrounding, n);
		edited_len = n;
		edit_finish();
		return;
	}
	edit_state = EDIT_COPYING;
	edit_since = host_now_ns();
	edit_changes = selection_changes;
	press_control(46, ms);   /* C: copy fallback */
}

/* The text is known (or there is none): over to the user. */
static void edit_finish(void)
{
	if (edit_pipe >= 0)
		lkl_sys_close(edit_pipe);
	edit_pipe = -1;
	edit_state = EDIT_IDLE;
	edited.text[edited_len] = 0;
	flush();
	if (host_ask_text(edited.text, sizeof(edited.text))) {
		uint32_t ms = (uint32_t)(host_now_ns() / 1000000);

		/* Re-select all before typing so edits always replace rather than append. */
		press_control(30, ms);
		type_text(edited.text, ms);
		flush();
		/* An address is typed to go there; wait briefly so Firefox processes the URL first. */
		if (edit_is_address)
			enter_at = host_now_ns() + 25000000ULL;
	}
	/* Restore the user's real clipboard after edit_start()'s internal Ctrl+C. */
	if (clip_len)
		send_clip_offer();
	edit_is_address = 0;
	last_ti_popup_ns = host_now_ns();
}

static void edit_step(uint64_t now)
{
	/* The caller's clock may be from just before the edit started. */
	if (now < edit_since)
		now = edit_since;
	if (edit_state == EDIT_COPYING) {
		int ends[2];

		if (selection_changes == edit_changes) {
			/* Nothing was copied, as far as we can wait to tell: an
			 * empty field gives no sign, and the user is waiting. */
			if (now - edit_since > EDIT_COPY_NS)
				edit_finish();
			return;
		}
		if (gx_trace)
			host_log("gx: wayland: copied after %lu ms\n",
				 (unsigned long)((now - edit_since) / 1000000));
		if (!selection || !selection_mime[0] || lkl_sys_pipe(ends)) {
			edit_finish();
			return;
		}
		/* wl_data_source.send: write it there, please. */
		flush();
		event(selection, 1, "s", selection_mime);
		flush_with_fd(ends[1]);
		lkl_sys_close(ends[1]);
		edit_pipe = ends[0];
		edit_state = EDIT_READING;
		edit_since = now;
	} else if (edit_state == EDIT_READING) {
		struct lkl_pollfd pfd = { .fd = edit_pipe, .events = LKL_POLLIN };

		while (lkl_sys_poll(&pfd, 1, 0) > 0) {
			long n = lkl_sys_read(edit_pipe, edited.text + edited_len,
					      sizeof(edited.text) - 1 - edited_len);

			if (n <= 0 || edited_len + n >= sizeof(edited.text) - 1) {
				edited_len += n > 0 ? n : 0;
				edit_finish();
				return;
			}
			edited_len += n;
		}
		if (now - edit_since > 1500000000ULL)
			edit_finish();
	}
}

/* ---------- the connection ---------- */

static uint8_t in_buf[1 << 16];
static size_t in_len;

/* Reads what the client sent, descriptors included. Returns 0 when it left. */
static int receive(void)
{
	struct wl_iovec iov = { in_buf + in_len, sizeof(in_buf) - in_len };
	struct wl_cmsg control;
	struct wl_msghdr msg = { NULL, 0, &iov, 1, &control, sizeof(control), 0 };
	long params[6] = { client, (long)&msg, 0x40000000 /* MSG_CMSG_CLOEXEC */ };
	long n = lkl_syscall(__lkl__NR_recvmsg, params);

	if (n <= 0)
		return 0;
	in_len += n;
	if (msg.control_len >= 16 && control.level == 1 /* SOL_SOCKET */ &&
	    control.type == 1 /* SCM_RIGHTS */) {
		int count = (control.len - 16) / 4;

		for (int i = 0; i < count && i < 28; i++) {
			if (fd_count == 64) {
				lkl_sys_close(control.fds[i]);
				continue;
			}
			received_fds[(fd_head + fd_count++) % 64] = control.fds[i];
		}
	}
	while (in_len >= 8) {
		uint32_t *msg_words = (uint32_t *)in_buf;
		uint32_t size = msg_words[1] >> 16;

		if (size < 8 || size > sizeof(in_buf)) {
			in_len = 0;   /* not Wayland: nothing to make of the rest */
			break;
		}
		if (size > in_len)
			break;
		request(msg_words[0], msg_words[1] & 0xffff, msg_words + 2, size / 4 - 2);
		memmove(in_buf, in_buf + size, in_len - size);
		in_len -= size;
	}
	return 1;
}

static int listener = -1;

static void wl_thread(void *arg)
{
	long params[6] = { listener, 0, 0 };

	client = lkl_syscall(__lkl__NR_accept, params);
	if (client < 0) {
		host_log("gx: wayland: no client (%d)\n", client);
		return;
	}
	host_log("gx: wayland: a client is here\n");
	create(1, T_DISPLAY, 1);
	for (;;) {
		struct lkl_pollfd pfd = { .fd = client, .events = LKL_POLLIN };
		struct cdp_input in;
		uint64_t now;

		/* Short waits: frames are paced and the user looked at in between. */
		if (lkl_sys_poll(&pfd, 1, 4) > 0 && !receive())
			break;
		now = host_now_ns();
		if (pending_touch_release_ns && now >= pending_touch_release_ns)
			flush_touch_release((uint32_t)(now / 1000000));
		while (host_input(&in))
			input(&in, (uint32_t)(now / 1000000));
		if (touch_down_active && !touch_long_pressed && pointer_id &&
		    now > touch_down_ns && now - touch_down_ns >= TOUCH_LONG_PRESS_NS)
			trigger_touch_long_press(now);
		/* Into portrait, smaller first; out of it, larger after: the
		 * screen is never a square of the larger scale. */
		if (__atomic_load_n(&portrait_wanted, __ATOMIC_SEQ_CST) && !portrait &&
		    scale_now() != (int)(wl_scale * 120 + 0.5f))
			rescale();
		if (__atomic_load_n(&portrait_wanted, __ATOMIC_SEQ_CST) != portrait)
			turn();
		if (scale_now() != (int)(wl_scale * 120 + 0.5f))
			rescale();
		if (enter_at && now >= enter_at) {
			enter_at = 0;
			press_key(28, 0, (uint32_t)(now / 1000000));
			flush();
			cdp_page(CDP_NAVIGATE);   /* and the keys are the page's again */
		}
		if (!pointer_buttons && address_touched && now - address_touched > ADDRESS_FOCUS_NS) {
			address_touched = 0;
			ti_open_at = 0;
			last_click_ns = 0;
			last_ti_popup_ns = now;
			edit_is_address = 1;
			edit_start();
		} else if (!pointer_buttons && ti_open_at && now >= ti_open_at) {
			ti_open_at = 0;
			last_click_ns = 0;
			last_ti_popup_ns = now;
			edit_is_address = (ti_purpose == 5) || (address_touched != 0);
			address_touched = 0;
			edit_start();
		}
		switch (cdp_wanted()) {
		case CDP_KEYBOARD:
			edit_start();
			break;
		case CDP_ENTER:
			press_key(28, 0, (uint32_t)(now / 1000000));
			break;
		}
		clip_step(now);
		edit_step(now);
		frame_tick(now);
		host_present(NULL, 0, 0, 0);
		if (__atomic_load_n(&close_wanted, __ATOMIC_SEQ_CST) && !closing_since) {
			struct object *window = &objects[main_surface < MAX_OBJECTS ? main_surface : 0];

			closing_since = now ? now : 1;
			if (window->toplevel)
				event(window->toplevel, 1, "");   /* xdg_toplevel.close */
		}
		if (closing_since && now - closing_since > CLOSE_NS) {
			host_log("gx: wayland: the client did not close by itself\n");
			leave();
		}
		flush();
	}
	host_log("gx: wayland: the client left after %d pictures\n", frames);
	__atomic_store_n(&client_gone, 1, __ATOMIC_SEQ_CST);
	if (closing_since)
		leave();
}

int wl_start(void)
{
	struct {
		uint16_t family;
		char path[108];
	} address = { 1 /* AF_UNIX */, SOCKET_PATH };
	long params[6] = { 1, 1 /* SOCK_STREAM */, 0 };

	listener = lkl_syscall(__lkl__NR_socket, params);
	if (listener < 0)
		return -1;
	params[0] = listener;
	params[1] = (long)&address;
	params[2] = sizeof(address.family) + sizeof(SOCKET_PATH);
	if (lkl_syscall(__lkl__NR_bind, params))
		return -1;
	params[1] = 1;
	if (lkl_syscall(__lkl__NR_listen, params))
		return -1;
	return host_thread_start(wl_thread, NULL);
}
