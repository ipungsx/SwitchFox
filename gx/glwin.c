/*
 * glwin - the windows a guest draws with the GPU, put together on the screen.
 *
 * A program with one window can be given the screen itself to draw on. A
 * browser has more: its menus and the list under its address are windows of
 * their own, each with its own EGL surface, and Wayland (wl.c) only says
 * where they go. A host may have nothing to draw on but the screen (Horizon's
 * EGL has no off-screen surfaces), so this is how they share it:
 *
 * every window surface the guest asks for is a name of ours for the one
 * surface there is. The guest draws a window there, in the bottom left corner
 * (a window believes it is as large as it says, not as the screen), and when
 * it presents it, what it drew is copied into a texture kept for that window;
 * then the screen is drawn again from the textures of all the windows, the
 * window first and the popups over it where wl.c has them, and shown. The
 * same when a window goes away.
 *
 * The copying and the drawing are done in a context of our own, on the
 * guest's thread that draws and inside the EGL calls it makes, so that
 * nothing of the guest's GL state is touched; what it had current is put back
 * before returning. This relies on a guest that draws a window whole and
 * presents it before it draws another, which is what a browser does.
 *
 * The host gives the functions of its EGL and GLES by name, and the surface
 * that is the screen; its own EGL functions for the guest call the ones here.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gx.h"
#include "wl.h"
#include "glwin.h"

#define EGL_NONE 0x3038
#define EGL_HEIGHT 0x3056
#define EGL_WIDTH 0x3057
#define EGL_DRAW 0x3059
#define EGL_READ 0x305A
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define GL_TRIANGLE_STRIP 0x0005
#define GL_ONE 1
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_BLEND 0x0BE2
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31

#define MAX_WINDOWS 16
/* The screen in pixels (wl.h). */
#define SCREEN_W ((int)(wl_width * wl_scale + 0.5f))
#define SCREEN_H ((int)(wl_height * wl_scale + 0.5f))

/* What libwayland-egl hands to eglCreateWindowSurface for a window, as the
 * guest has it in its memory: its size, and the wl_surface it is for, whose
 * number on the wire is what wl.c knows it by. */
struct guest_window {
	intptr_t version;
	int32_t width, height, dx, dy, attached_width, attached_height;
	void *driver_private;
	void *resize_callback, *destroy_callback;
	const struct guest_proxy {
		const void *interface, *implementation;
		uint32_t id;
	} *surface;
};

/* A window: the address of this is the surface the guest knows. */
struct window {
	int used;
	const struct guest_window *guest;
	uint32_t id;
	int32_t width, height;
	unsigned texture;              /* its picture, once it has presented one */
	int32_t tex_w, tex_h;
	int tex_opaque;
	int drawn;
};

static struct window windows[MAX_WINDOWS];
static struct window *current;       /* the one the guest has current to draw in */
static const struct glwin_host *host;
static void *screen, *context;
/* What the guest draws in: the screen, but for a screen that cannot be as
 * large as the window (the Switch 2 in portrait: its system shows a buffer
 * as wide as the screen whatever is asked, so the screen stays 1920 x 1080
 * and the window is 1080 x 1920); a buffer of ours then (make_canvas()). */
static void *canvas;
static void *screen_config;   /* what the screen was made with: to make it again, turned */
static int screen_portrait;   /* how the screen is made now (wl.h) */
static int screen_w, screen_h;   /* and its size in pixels */
static int ready, failed, opaque, prepare_fails;
static void *repaint_ctx;
static int repaint_set_up;

/* The host's functions, found by name once. */
static void *(*CreateContext)(void *, void *, void *, const int32_t *);
static unsigned (*DestroyContext)(void *, void *);
static unsigned (*MakeCurrent)(void *, void *, void *, void *);
static void *(*GetCurrentContext)(void);
static void *(*GetCurrentSurface)(int32_t);
static unsigned (*SwapBuffers)(void *, void *);
static unsigned (*SwapInterval)(void *, int32_t);   /* may be missing */
static unsigned (*DestroySurface)(void *, void *);
static void *(*CreatePbufferSurface)(void *, void *, const int32_t *);
static unsigned (*QuerySurface)(void *, void *, int32_t, int32_t *);
static int32_t (*GetError)(void);
static unsigned (*GlError)(void);
static void (*Viewport)(int32_t, int32_t, int32_t, int32_t);
static void (*ClearColor)(float, float, float, float);
static void (*Clear)(unsigned);
static void (*Finish)(void);
static void (*GenTextures)(int32_t, unsigned *);
static void (*DeleteTextures)(int32_t, const unsigned *);
static void (*BindTexture)(unsigned, unsigned);
static void (*TexParameteri)(unsigned, unsigned, int32_t);
static void (*CopyTexImage2D)(unsigned, int32_t, unsigned, int32_t, int32_t, int32_t, int32_t, int32_t);
static void (*CopyTexSubImage2D)(unsigned, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t);
static void (*TexImage2D)(unsigned, int32_t, int32_t, int32_t, int32_t, int32_t, unsigned, unsigned, const void *);
static void (*Enable)(unsigned);
static void (*Disable)(unsigned);
static void (*BlendFunc)(unsigned, unsigned);
static unsigned (*CreateProgram)(void);
static unsigned (*CreateShader)(unsigned);
static void (*ShaderSource)(unsigned, int32_t, const char *const *, const int32_t *);
static void (*CompileShader)(unsigned);
static void (*AttachShader)(unsigned, unsigned);
static void (*BindAttribLocation)(unsigned, unsigned, const char *);
static void (*LinkProgram)(unsigned);
static void (*UseProgram)(unsigned);
static int32_t (*GetUniformLocation)(unsigned, const char *);
static void (*Uniform4f)(int32_t, float, float, float, float);
static void (*VertexAttribPointer)(unsigned, int32_t, unsigned, unsigned char, int32_t, const void *);
static void (*EnableVertexAttribArray)(unsigned);
static void (*DrawArrays)(unsigned, int32_t, int32_t);

static unsigned program;   /* what draws a picture in a rectangle (prepare()) */
static int32_t where;   /* the uniform: the rectangle a picture is drawn in */
static int32_t turn;    /* and how the whole is turned: a 2 x 2 matrix (present()) */

static int find_functions(void)
{
	static const struct {
		const char *name;
		void *slot;
	} wanted[] = {
		{ "eglCreateContext", &CreateContext }, { "eglDestroyContext", &DestroyContext },
		{ "eglMakeCurrent", &MakeCurrent }, { "eglGetCurrentContext", &GetCurrentContext },
		{ "eglGetCurrentSurface", &GetCurrentSurface }, { "eglSwapBuffers", &SwapBuffers },
		{ "eglDestroySurface", &DestroySurface }, { "eglCreatePbufferSurface", &CreatePbufferSurface },
		{ "eglQuerySurface", &QuerySurface }, { "eglGetError", &GetError }, { "glGetError", &GlError },
		{ "glViewport", &Viewport }, { "glClearColor", &ClearColor }, { "glClear", &Clear }, { "glFinish", &Finish },
		{ "glGenTextures", &GenTextures }, { "glDeleteTextures", &DeleteTextures },
		{ "glBindTexture", &BindTexture }, { "glTexParameteri", &TexParameteri },
		{ "glCopyTexImage2D", &CopyTexImage2D },
		{ "glTexImage2D", &TexImage2D }, { "glEnable", &Enable }, { "glDisable", &Disable },
		{ "glBlendFunc", &BlendFunc }, { "glCreateProgram", &CreateProgram },
		{ "glCreateShader", &CreateShader }, { "glShaderSource", &ShaderSource },
		{ "glCompileShader", &CompileShader }, { "glAttachShader", &AttachShader },
		{ "glBindAttribLocation", &BindAttribLocation }, { "glLinkProgram", &LinkProgram },
		{ "glUseProgram", &UseProgram }, { "glGetUniformLocation", &GetUniformLocation },
		{ "glUniform4f", &Uniform4f }, { "glVertexAttribPointer", &VertexAttribPointer },
		{ "glEnableVertexAttribArray", &EnableVertexAttribArray }, { "glDrawArrays", &DrawArrays },
	};

	if (DrawArrays)
		return 0;
	for (size_t i = 0; i < sizeof(wanted) / sizeof(wanted[0]); i++) {
		void *fn = host ? host->symbol(wanted[i].name) : NULL;

		if (!fn) {
			host_log("gx: gl: the host has no %s\n", wanted[i].name);
			return -1;
		}
		memcpy(wanted[i].slot, &fn, sizeof(fn));
	}
	if (host) {
		void *fn = host->symbol("eglSwapInterval");

		memcpy(&SwapInterval, &fn, sizeof(fn));
		fn = host->symbol("glCopyTexSubImage2D");
		memcpy(&CopyTexSubImage2D, &fn, sizeof(fn));
	}
	return 0;
}

void glwin_init(const struct glwin_host *h)
{
	host = h;
}

static struct window *window_of(void *surface)
{
	struct window *w = surface;

	return w >= windows && w < windows + MAX_WINDOWS && w->used ? w : NULL;
}

/* What the guest says of its window now, while the window is surely there. */
static void measure(struct window *w)
{
	/* A program that has no window to speak of has the screen. */
	/* In pixels: on a TV, the client's window is wl_scale times its size in
	 * Wayland's units (wp_viewporter in wl.c). */
	w->width = w->guest ? w->guest->width : SCREEN_W;
	w->height = w->guest ? w->guest->height : SCREEN_H;
	if (w->guest && w->guest->surface)
		w->id = w->guest->surface->id;
	if (w->width < 1 || w->width > SCREEN_W)
		w->width = SCREEN_W;
	if (w->height < 1 || w->height > SCREEN_H)
		w->height = SCREEN_H;
}

/* Recreate only the NWindow EGLSurface (never Firefox's Pbuffer canvas) after
 * Switch 1 NWindow invalidation (0x300d/0x300b). Capped to 1 attempt so a dead
 * Mesa channel fails cleanly to Firefox's SW-WR fallback instead of hitting 0x3003. */
static int recreate_screen(void *dpy)
{
	static uint64_t last_try_ns;
	static unsigned recreates;
	uint64_t now = host_now_ns();
	void *old = screen, *fresh;

	if (!screen_config || !canvas || canvas == screen)
		return -1;
	if (recreates >= 1) {
		if (old) {
			MakeCurrent(dpy, NULL, NULL, NULL);
			DestroySurface(dpy, old);
			screen = NULL;
		}
		failed = 1;
		return -1;
	}
	if (last_try_ns && now - last_try_ns < 500000000ULL)
		return -1;
	last_try_ns = now;
	recreates++;
	MakeCurrent(dpy, NULL, NULL, NULL);
	if (repaint_ctx) {
		DestroyContext(dpy, repaint_ctx);
		repaint_ctx = NULL;
		repaint_set_up = 0;
	}
	if (old)
		DestroySurface(dpy, old);
	screen = NULL;
	fresh = host->screen(dpy, screen_config);
	if (!fresh) {
		failed = 1;
		return -1;
	}
	if (!MakeCurrent(dpy, fresh, fresh, context)) {
		MakeCurrent(dpy, NULL, NULL, NULL);
		DestroySurface(dpy, fresh);
		failed = 1;
		return -1;
	}
	screen = fresh;
	return 0;
}

/* Our context, current on the screen: made the first time, with the little
 * it takes to draw a picture in a rectangle. */
static int prepare(void *dpy, void *config)
{
	static const int32_t version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	static const char *const vertex =
		"attribute vec2 p; uniform vec4 r, m; varying vec2 t;\n"
		"void main() { vec2 q = mix(r.xy, r.zw, p); t = p;\n"
		"  gl_Position = vec4(q.x * m.x + q.y * m.y, q.x * m.z + q.y * m.w, 0.0, 1.0); }\n";
	static const char *const fragment =
		"precision mediump float; uniform sampler2D s; varying vec2 t;\n"
		"void main() { gl_FragColor = texture2D(s, t); }\n";
	static const float corners[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	unsigned shader;

	if (failed)
		return -1;
	if (!screen) {
		if (!ready || recreate_screen(dpy) != 0)
			return -1;
		prepare_fails = 0;
		return 0;
	}
	if (!context && config)
		context = CreateContext(dpy, config, NULL, version);
	if (!context || !MakeCurrent(dpy, screen, screen, context)) {
		int err = GetError();

		if (context && ready && (err == 0x300b || err == 0x300d)) {
			if (recreate_screen(dpy) == 0) {
				prepare_fails = 0;
				return 0;
			}
			if (screen && screen != canvas) {
				MakeCurrent(dpy, NULL, NULL, NULL);
				DestroySurface(dpy, screen);
				screen = NULL;
			}
			host_log("gx: gl: screen lost (%#x), handing off to software fallback\n", err);
			failed = 1;
			return -1;
		}
		if (prepare_fails < 3)
			host_log("gx: gl: cannot draw on the screen (%#x)\n", err);
		if (!ready || (err != 0x300b && err != 0x300d) || ++prepare_fails >= 30)
			failed = 1;
		return -1;
	}
	prepare_fails = 0;
	if (ready)
		return 0;
	ready = 1;
	program = CreateProgram();
	shader = CreateShader(GL_VERTEX_SHADER);
	ShaderSource(shader, 1, &vertex, NULL);
	CompileShader(shader);
	AttachShader(program, shader);
	shader = CreateShader(GL_FRAGMENT_SHADER);
	ShaderSource(shader, 1, &fragment, NULL);
	CompileShader(shader);
	AttachShader(program, shader);
	BindAttribLocation(program, 0, "p");
	LinkProgram(program);
	UseProgram(program);
	where = GetUniformLocation(program, "r");
	turn = GetUniformLocation(program, "m");
	VertexAttribPointer(0, 2, GL_FLOAT, 0, 0, corners);
	EnableVertexAttribArray(0);
	BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	return 0;
}

/* Keeps what the guest just drew for a window: the bottom left corner of the
 * screen's buffer, of the window's size, into the window's texture. With its
 * opacity if the screen has one to give (popups have round corners and a
 * shadow), without if it has not. */
static void keep(struct window *w)
{
	int need_alloc = !w->texture || !w->drawn || w->tex_w != w->width ||
			 w->tex_h != w->height || w->tex_opaque != opaque;

	if (!w->texture) {
		GenTextures(1, &w->texture);
		BindTexture(GL_TEXTURE_2D, w->texture);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	BindTexture(GL_TEXTURE_2D, w->texture);
	if (!need_alloc && CopyTexSubImage2D) {
		CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w->width, w->height);
		w->drawn = 1;
		return;
	}
	while (GlError())
		;
	if (!opaque) {
		CopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, w->width, w->height, 0);
		if (GlError()) {
			host_log("gx: gl: the screen has no opacity to copy: popups will be plain rectangles\n");
			opaque = 1;
		}
	}
	if (opaque)
		CopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, w->width, w->height, 0);
	w->tex_w = w->width;
	w->tex_h = w->height;
	w->tex_opaque = opaque;
	w->drawn = 1;
}

/* Draws one window where it goes; (x, y) is its top left corner. */
static void draw(const struct window *w, int32_t x, int32_t y, int blend)
{
	/* (x, y) in the window's units, the picture in pixels. */
	float left = 2.0f * x * wl_scale / SCREEN_W - 1.0f;
	float right = 2.0f * (x * wl_scale + w->width) / SCREEN_W - 1.0f;
	float top = 1.0f - 2.0f * y * wl_scale / SCREEN_H;
	float bottom = 1.0f - 2.0f * (y * wl_scale + w->height) / SCREEN_H;

	BindTexture(GL_TEXTURE_2D, w->texture);
	if (blend && !opaque)
		Enable(GL_BLEND);
	else
		Disable(GL_BLEND);
	Uniform4f(where, left, bottom, right, top);
	DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_picture(unsigned *texture, unsigned *serial, unsigned now, const uint32_t *picture, int x,
			 int y, int width, int height, int draw_width, int draw_height);

/* What the host lays over the windows (its overlay, the mouse pointer), if
 * anything: a picture goes into a texture of ours when it has changed. */
static void draw_overlay(void)
{
	static unsigned texture, serial = ~0u, cursor_texture, cursor_serial = ~0u;
	const uint32_t *picture;
	int x, y, width, height;
	unsigned now;

	/* Both are made for the console's 1280 x 720: larger on a larger
	 * screen (wl_scale). The pointer's tip is where the pointer is. */
	/* The pointer's picture is at the screen's scale already, shown pixel
	 * for pixel (sharp); made again when the scale changes. */
	if (host->cursor && (picture = host->cursor(&x, &y, &width, &height)))
		draw_picture(&cursor_texture, &cursor_serial, (unsigned)(width * 1000 + height), picture,
			     (int)(x * wl_scale + 0.5f), (int)(y * wl_scale + 0.5f), width, height, width, height);
	/* The overlay is drawn at the screen's size already (overlay.c): its
	 * pixels are the screen's. */
	if (host->overlay && (picture = host->overlay(&x, &y, &width, &height, &now)))
		draw_picture(&texture, &serial, now, picture, (int)(x * wl_scale), (int)(y * wl_scale), width, height,
			     width, height);
}

static void draw_picture(unsigned *texture_slot, unsigned *serial_slot, unsigned now, const uint32_t *picture,
			 int x, int y, int width, int height, int draw_width, int draw_height)
{
	unsigned texture = *texture_slot, serial = *serial_slot;
	float left, right, top, bottom;

	if (!texture) {
		GenTextures(1, &texture);
		BindTexture(GL_TEXTURE_2D, texture);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	BindTexture(GL_TEXTURE_2D, texture);
	if (now != serial) {
		TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, picture);
		serial = now;
	}
	*texture_slot = texture;
	*serial_slot = serial;
	/* Its rows go from the top, where the windows' go from the bottom. */
	left = 2.0f * x / SCREEN_W - 1.0f;
	right = 2.0f * (x + draw_width) / SCREEN_W - 1.0f;
	top = 1.0f - 2.0f * y / SCREEN_H;
	bottom = 1.0f - 2.0f * (y + draw_height) / SCREEN_H;
	Enable(GL_BLEND);
	Uniform4f(where, left, top, right, bottom);
	DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* The screen turned (wl.c, turn()): it is made again, at the new size, the
 * host turning what is shown of it. On the guest's thread that draws, in
 * the middle of its eglSwapBuffers(): what the guest had current on the old
 * screen is to be the new one. */
/* Separate off-screen canvas lets pointer_painter() repaint the cursor and
 * overlay at 60 FPS independently of page frames (falls back to screen if
 * the driver refuses Pbuffer surfaces). */
#define CANVAS_APART 1

static void make_canvas(void *dpy, void *config)
{
	if (canvas && canvas != screen)
		DestroySurface(dpy, canvas);
	canvas = screen;
	/* Landscape too: with the screen only ours, glwin_repaint() can show
	 * it again (the pointer moving) while the guest is drawing. */
	if (CANVAS_APART) {
		const int32_t size[] = { 0x3057 /* EGL_WIDTH */, screen_w, 0x3056 /* EGL_HEIGHT */, screen_h,
					 0x3038 /* EGL_NONE */ };
		void *made = CreatePbufferSurface(dpy, config, size);

		if (made)
			canvas = made;
		else
			host_log("gx: gl: no %dx%d buffer to draw the window in (%#x)\n", screen_w, screen_h,
				 GetError());
	}
}

static int turn_screen(void *dpy, void **was_draw, void **was_read)
{
	void *old = screen, *old_canvas = canvas, *fresh;

	/* All it was asked done first: the old screen's buffers are the
	 * window's until then, and a new screen on the same window was
	 * refused while they were (Zink: VK_ERROR_NATIVE_WINDOW_IN_USE_KHR). */
	if (context && MakeCurrent(dpy, screen, screen, context))
		Finish();
	MakeCurrent(dpy, NULL, NULL, NULL);
	if (repaint_ctx) {
		DestroyContext(dpy, repaint_ctx);
		repaint_ctx = NULL;
		repaint_set_up = 0;
	}
	if (canvas && canvas != screen)
		DestroySurface(dpy, canvas);
	canvas = NULL;
	DestroySurface(dpy, old);
	screen_portrait = wl_height > wl_width;
	screen_w = SCREEN_W;
	screen_h = SCREEN_H;
	fresh = host->screen(dpy, screen_config);
	if (!fresh) {
		host_log("gx: gl: the screen could not be made again\n");
		failed = 1;
		return -1;
	}
	screen = fresh;
	make_canvas(dpy, screen_config);
	if (*was_draw == old || *was_draw == old_canvas)
		*was_draw = canvas;
	if (*was_read == old || *was_read == old_canvas)
		*was_read = canvas;
	host_log("gx: gl: the screen is %s, %dx%d\n", screen_portrait ? "portrait" : "landscape",
		 screen_w, screen_h);
	return MakeCurrent(dpy, screen, screen, context) ? 0 : -1;
}

/* Composite visible wl_shm popups (Firefox XUL panels/menus rendered via shm
 * even when Hardware WebRender is active) over the EGL windows. */
static void draw_shm_popups(void)
{
	static unsigned tex[8];
	static uint32_t ser[8];
	static uint8_t *rgba;
	static size_t rgba_cap;

	wl_shm_popup_lock(1);
	for (int i = 0; i < 8; i++) {
		const uint8_t *px = NULL;
		int x = 0, y = 0, w = 0, h = 0;
		uint32_t s = 0;
		float left, right, top, bottom;

		if (!wl_shm_popup_get(i, &px, &x, &y, &w, &h, &s))
			break;
		if (!px || w <= 0 || h <= 0)
			continue;
		if (!tex[i]) {
			GenTextures(1, &tex[i]);
			BindTexture(GL_TEXTURE_2D, tex[i]);
			TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		}
		BindTexture(GL_TEXTURE_2D, tex[i]);
		if (s != ser[i]) {
			size_t bytes = (size_t)w * h * 4;

			if (bytes > rgba_cap) {
				uint8_t *nb = malloc(bytes);

				if (nb) {
					free(rgba);
					rgba = nb;
					rgba_cap = bytes;
				}
			}
			if (rgba && bytes <= rgba_cap) {
				for (size_t k = 0; k < bytes; k += 4) {
					rgba[k + 0] = px[k + 2];
					rgba[k + 1] = px[k + 1];
					rgba[k + 2] = px[k + 0];
					rgba[k + 3] = px[k + 3];
				}
				TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
				ser[i] = s;
			}
		}
		left = 2.0f * x * wl_scale / SCREEN_W - 1.0f;
		right = 2.0f * (x + w) * wl_scale / SCREEN_W - 1.0f;
		top = 1.0f - 2.0f * y * wl_scale / SCREEN_H;
		bottom = 1.0f - 2.0f * (y + h) * wl_scale / SCREEN_H;
		Enable(GL_BLEND);
		Uniform4f(where, left, top, right, bottom);
		DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	}
	wl_shm_popup_lock(0);
}

/* The screen drawn from the windows' pictures, the host's over them: in the
 * context current on the screen. */
static void compose(void)
{
	int32_t x, y;

	/* Portrait: the screen is a square, as long as its long side (the
	 * client draws its tall window in it), of which the console shows the
	 * top as it is held flat (gl_screen()); the picture is turned there,
	 * its top to the left. A TV shows no picture the console turns
	 * itself, and one taller than it. */
	if (screen_portrait) {
		/* The screen stays flat (landscape), and the tall Pbuffer canvas is
		 * rotated a quarter-turn onto it. */
		Viewport(0, 0, screen_h, screen_w);
		Uniform4f(turn, 0, -1, 1, 0);
	} else {
		Viewport(0, 0, screen_w, screen_h);
		Uniform4f(turn, 1, 0, 0, 1);
	}
	ClearColor(0, 0, 0, 1);
	Clear(GL_COLOR_BUFFER_BIT);
	/* The window, then the popups in the order wl.c has them, which is the
	 * order they came in. */
	for (int i = 0; i < MAX_WINDOWS; i++)
		if (windows[i].used && windows[i].drawn &&
		    (!windows[i].guest || wl_surface_place(windows[i].id, &x, &y) == 1))
			draw(&windows[i], 0, 0, 0);
	for (int order = 0; order < 32; order++)
		for (int i = 0; i < MAX_WINDOWS; i++)
			if (windows[i].used && windows[i].drawn && windows[i].guest &&
			    wl_surface_place(windows[i].id, &x, &y) == 2 + order)
				draw(&windows[i], x, y, 1);
	draw_shm_popups();
	draw_overlay();
}

static void lock(int on)
{
	if (host && host->lock)
		host->lock(on);
}

static void *last_dpy;   /* for glwin_repaint() */

/* The screen, from all the windows there are; keeping first what was just
 * drawn for one of them, if any. In our context, and what the guest had
 * current is put back. */
static void present(void *dpy, struct window *presented, unsigned gone)
{
	void *was_context = GetCurrentContext();
	void *was_draw = GetCurrentSurface(EGL_DRAW), *was_read = GetCurrentSurface(EGL_READ);

	lock(1);
	if (host_screen_paused()) {
		lock(0);
		return;
	}
	last_dpy = dpy;
	if (!prepare(dpy, NULL)) {
		int direct = 0;

		if (presented) {
			/* What it drew is in the canvas, which may not be the screen. */
			if (canvas && canvas != screen)
				MakeCurrent(dpy, screen, canvas, context);
			keep(presented);
			if (canvas && canvas != screen)
				MakeCurrent(dpy, screen, screen, context);
		}
		if (gone)
			DeleteTextures(1, &gone);
		/* Turned (portrait), or made larger or smaller (the dock). */
		if (((wl_height > wl_width) != screen_portrait || SCREEN_W != screen_w ||
		     SCREEN_H != screen_h) && screen_config &&
		    turn_screen(dpy, &was_draw, &was_read)) {
			MakeCurrent(dpy, was_draw, was_read, was_context);
			lock(0);
			return;
		}
		/* Fast path: when landscape and canvas == screen and the full-screen main
		 * window just rendered with no visible popups, screen already holds it;
		 * only composite cursor/overlay on top without clearing & re-blitting. */
		if (!screen_portrait && canvas == screen && presented &&
		    presented->width == screen_w && presented->height == screen_h &&
		    !wl_shm_popup_count()) {
			int32_t px = 0, py = 0;

			if (!presented->guest || wl_surface_place(presented->id, &px, &py) == 1) {
				direct = 1;
				for (int i = 0; i < MAX_WINDOWS; i++)
					if (windows[i].used && windows[i].drawn && windows[i].guest &&
					    wl_surface_place(windows[i].id, &px, &py) >= 2) {
						direct = 0;
						break;
					}
			}
		}
		if (direct) {
			Viewport(0, 0, screen_w, screen_h);
			Uniform4f(turn, 1, 0, 0, 1);
			draw_overlay();
		} else {
			compose();
		}
		{
			/* On Switch 1 Hardware WebRender, VSync pacing (SwapInterval 1) prevents
			 * overflowing NWindow buffer slots (0x300d/0x300b) on heavy pages. */
			static void *interval_of;

			if (SwapInterval && interval_of != screen) {
				int iv =
#ifdef __SWITCH2__
					0;
#else
					1;
#endif
				interval_of = screen;
				host_log("gx: gl: swap interval %d: %s\n", iv,
					 SwapInterval(dpy, iv) ? "yes" : "refused");
			}
		}
		if (host->presented)
			host->presented(dpy, screen);
		{
			static unsigned swap_fails;

			if (!SwapBuffers(dpy, screen)) {
#ifdef __SWITCH2__
				/* The screen is gone from under us: on the Switch 2, while
				 * a page loads, Zink at times makes its swapchain again,
				 * OunceVK refuses it (VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
				 * the window did not change size, with the boost or
				 * without) and Zink kills it: every picture after was
				 * lost, the screen black for good (after a search, it was
				 * seen first). Made again, as for a turn. */
				static unsigned remade;

				host_log("gx: gl: the screen is lost (%#x): made again (%u)\n", GetError(), ++remade);
				if (screen_config && turn_screen(dpy, &was_draw, &was_read))
					host_log("gx: gl: the lost screen could not be made again\n");
#else
				/* On Switch 1, invalidate only the NWindow screen surface (never
				 * Firefox's Pbuffer canvas) so prepare() does not hammer MakeCurrent
				 * with 0x300b on a dead surface. */
				int err = GetError();

				if (!swap_fails++)
					host_log("gx: gl: swap failed (%#x), recreating screen\n", err);
				recreate_screen(dpy);
#endif
			} else if (swap_fails) {
				host_log("gx: gl: screen resumed after %u skipped swap(s)\n", swap_fails);
				swap_fails = 0;
			}
		}
	}
	MakeCurrent(dpy, was_draw, was_read, was_context);
	lock(0);
}

/* The screen shown again as it is, for what is ours over the page (the
 * pointer moving, the overlay) when the guest has not drawn for a while: a
 * page that is busy did not move the pointer either. On a thread of the
 * host's, in a context of its own that shares the windows' pictures, while
 * the guest draws in its canvas: only when that is not the screen. */
int glwin_repaint(void)
{
	static const int32_t version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	static const float corners[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	static int broken;
	int done = 0;

	if (broken || !ready || failed || !last_dpy || !screen_config)
		return 0;
	lock(1);
	if (host_screen_paused()) {
		lock(0);
		return 0;
	}
	if (canvas && canvas != screen && screen && context) {
		if (!repaint_ctx && !(repaint_ctx = CreateContext(last_dpy, screen_config, context, version))) {
			host_log("gx: gl: no context to show the pointer apart (%#x)\n", GetError());
			broken = 1;
		} else if (!MakeCurrent(last_dpy, screen, screen, repaint_ctx)) {
			host_log("gx: gl: the pointer cannot be shown apart (%#x)\n", GetError());
			broken = 1;
		} else {
			if (!repaint_set_up) {
				/* What prepare() set in our other context: the
				 * program is shared, the rest is the context's. */
				UseProgram(program);
				VertexAttribPointer(0, 2, GL_FLOAT, 0, 0, corners);
				EnableVertexAttribArray(0);
				BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
				repaint_set_up = 1;
			}
			compose();
			/* A screen lost here is the guest's to make again: its
			 * next picture finds it so (present()). */
			done = SwapBuffers(last_dpy, screen) ? 1 : 0;
			MakeCurrent(last_dpy, NULL, NULL, NULL);
		}
	}
	lock(0);
	return done;
}

int glwin_active(void)
{
	if (failed || !screen)
		return 0;
	for (int i = 0; i < MAX_WINDOWS; i++)
		if (windows[i].used)
			return 1;
	return 0;
}

void *glwin_create(void *dpy, void *config, void *guest_window)
{
	struct window *w = NULL;

	if (find_functions())
		return NULL;
	for (int i = 0; i < MAX_WINDOWS && !w; i++)
		if (!windows[i].used)
			w = &windows[i];
	if (!w)
		return NULL;
	if (!screen) {
		void *was_context = GetCurrentContext();
		void *was_draw = GetCurrentSurface(EGL_DRAW), *was_read = GetCurrentSurface(EGL_READ);

		screen_portrait = wl_height > wl_width;
		screen_w = SCREEN_W;
		screen_h = SCREEN_H;
		screen = host->screen(dpy, config);
		if (!screen)
			return NULL;
		screen_config = config;
		make_canvas(dpy, config);
		prepare(dpy, config);
		MakeCurrent(dpy, was_draw, was_read, was_context);
	}
	memset(w, 0, sizeof(*w));
	w->used = 1;
	w->guest = guest_window;
	measure(w);
	host_log("gx: gl: a window surface for wl_surface %u, %dx%d\n", w->id, w->width, w->height);
	return w;
}

int glwin_swap(void *dpy, void *surface)
{
	struct window *w = window_of(surface);
	int32_t x = 0, y = 0;
	int place;

	if (!w)
		return -1;
	measure(w);
	place = w->guest ? wl_surface_place(w->id, &x, &y) : 1;
	if (gx_trace) {
		host_log("gx: gl: wl_surface %u presents %dx%d, place %d at %d,%d\n", w->id, w->width,
			 w->height, place, x, y);
	}
	/* Skip hidden/unmapped probe surfaces (e.g. 16x16 WebGL dummy wl_surfaces). */
	if (place == 0)
		return 1;
	/* A popup that is drawn this way has no picture of the other kind to
	 * give wl.c its size, which it needs to tell what a finger is on. */
	wl_surface_size(w->id, (int)(w->width / wl_scale + 0.5f), (int)(w->height / wl_scale + 0.5f));
	if (failed)
		return 0;
	present(dpy, w, 0);
	return failed ? 0 : 1;
}

int glwin_destroy(void *dpy, void *surface)
{
	struct window *w = window_of(surface);
	unsigned texture;
	int was_drawn;

	if (!w)
		return -1;
	/* What it showed is taken off the screen by drawing the rest again. */
	host_log("gx: gl: the window surface for wl_surface %u is gone\n", w->id);
	texture = w->texture;
	was_drawn = w->drawn;
	if (current == w)
		current = NULL;
	memset(w, 0, sizeof(*w));
	if (ready && (was_drawn || texture))
		present(dpy, NULL, texture);
	return 1;
}

int glwin_query(void *dpy, void *surface, int32_t attribute, int32_t *value)
{
	struct window *w = window_of(surface);

	if (!w)
		return -1;
	if (value && (attribute == EGL_WIDTH || attribute == EGL_HEIGHT)) {
		measure(w);
		*value = attribute == EGL_WIDTH ? w->width : w->height;
		return 1;
	}
	return QuerySurface(dpy, screen, attribute, value) ? 1 : 0;
}

void *glwin_surface(void *surface)
{
	return window_of(surface) ? canvas : surface;
}

int glwin_make_current(void *dpy, void *draw, void *read, void *ctx)
{
	struct window *w = window_of(draw);

	if (find_functions())
		return -1;
	if (!MakeCurrent(dpy, glwin_surface(draw), glwin_surface(read), ctx))
		return 0;
	/* Which of the windows it is now drawing in: they are all the same
	 * surface underneath. */
	if (w || !draw || glwin_surface(draw) != canvas)
		current = w;
	return 1;
}

void *glwin_current_surface(int32_t which)
{
	void *real;

	if (find_functions())
		return NULL;
	real = GetCurrentSurface(which);
	return real && real == canvas && current ? (void *)current : real;
}
