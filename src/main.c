#include <glad2/gl.h>

#include <sokol/sokol_app.h> 
#include <sokol/sokol_time.h>

#define NANOVG_GL3
#include <nanovg/nanovg.h>
#include <nanovg/nanovg_gl.h>
#undef NANOVG_GL3

#ifdef _WIN32
	#include <windows.h>
#endif

#include <perfect-freehand/pfh.h>

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdarg.h>

#include "types.h"
#include "canvas.c"

#define VELOCITY_MAX_IN 1200 /* will mult. by screen_dpi_scale (inch) */
#define STATUS_LINE_MAX 512
#define PEN_PT_INIT { .coord = { FLT_MAX, FLT_MAX }, .pressure = .5 }
#define FONT_SIZE_DEFAULT 64.0
#define DRAWIT_VER "v0.3.2"
#define LEADING_RATIO 1.2f
#define TAB_SPACE 4

#define COLOR_DEEP_CHARCOAL COLOR_INIT_HEX(0x121212FF)
#define COLOR_SKIN COLOR_INIT_HEX(0xF5E1D2FF)
#define COLOR_SCENE COLOR_INIT_HEX(0xCCFF00FF)
#define COLOR_MARIGOLD COLOR_INIT_HEX(0xD97706FF)
#define COLOR_HOTPINK COLOR_INIT_HEX(0xFF69B4FF)
#define COLOR_RASPBERRY COLOR_INIT_HEX(0xD81B60FF)
#define COLOR_TURQUOISE COLOR_INIT_HEX(0x40E0D0FF)
#define COLOR_TEAL COLOR_INIT_HEX(0x009688FF)

#define COLOR_SOFT_LAVENDER COLOR_INIT_HEX(0xC084FCFF)
#define COLOR_DEEP_VIOLET COLOR_INIT_HEX(0x7C3AEDFF)
#define COLOR_SKY_BLUE COLOR_INIT_HEX(0x38BDF8FF)
#define COLOR_DEEP_BLUE COLOR_INIT_HEX(0x2563EBFF)

/* ==============================
 * CORE DATA STRUCTURES 
 * ==============================
 */

#define T char
#define NAME da_char
#include "da.t.h"

struct camera {
	vec2 pos;
	float zoom;
	float zoom_frac;

	bool is_panning;
	vec2 pan_pivot_mouse;
	vec2 pan_pivot_self;
};

struct mouse {
	vec2 screen;
	vec2 world;
	bool is_outside_frame;
	bool hide;
};

struct graphic_ctx {
	float screen_dpi_scale; /* needs to be cached due to sokol wackyness */
	int screen_width, screen_height;

	NVGcontext *vg;
	int font_handle;

	struct camera cam;
	struct mouse mouse;
};


enum theme {
	THEME_DARK,
	THEME_LIGHT,
	THEME_MAX,
};

enum mode {
	MODE_NORMAL,
	MODE_SELECT,
	MODE_DRAW,
	MODE_COMMAND,
	MODE_TEXT,
	MODE_DRAG,
};

enum mode_text {
	MODE_TEXT_NORMAL,
	MODE_TEXT_INSERT,
	MODE_TEXT_VISUAL,
};

struct pen {
	struct pen_pt curr_pt, last_pt;
	const color *colors_primary;
	const color *colors_secondary;
	const color **active_colors;
};

struct status_line {
	int verbosity;
	char buf[STATUS_LINE_MAX];
	size_t len;
};

enum select_state {
	SELECT_HOVER_ONE,
	SELECT_MULTI_ONGOING,
	SELECT_MULTI_FINISH,
};

enum vim_optype {
	OPTYPE_NONE,
	OPTYPE_LINEWISE,
	OPTYPE_CHARWISE,
	OPTYPE_BLOCKWISE,
};

struct parse_ctx {
	char f_search;
	int f_dir;
};

enum parse_result {
	PARSE_DONE,
	PARSE_PENDING,
	PARSE_FAIL,
};

struct mode_text_ctx {
	struct parse_ctx         parse_ctx;
	int                      active_text_id, last_text_id;

	enum mode_text           mode;
	char                     pending[4];
	size_t                   pending_len;

	int                      visual_anchor;
	enum vim_optype          visual_type;

	struct da_char          *default_reg;
	enum vim_optype          default_reg_type;
};

struct drawit_ctx {
	struct graphic_ctx       gfx;

	enum theme               theme;
	enum mode                mode, exit_mode;

	struct mode_text_ctx     mode_text;

	struct status_line       status_line;

	struct pen               pen;

	enum select_state        select_state;
	struct da_object_handle *selection_da;
	vec2                     select_anchor;
	rect                     select_rect;

	bool                     hide_selection_outline;

	bool                     is_grouping;
	struct canvas_checkpoint group_checkpoint;

	vec2                     drag_start, drag_end;

	struct canvas            canvas;
	struct canvas_hist       hist;

	struct canvas            copy_buffer;
};

/* GLOBALS */
static const u8 APP_ICON_32x32[] = {
	#ifndef __INTELLISENSE__
		#include "gen/icon32x32.inc"
	#else
		0
	#endif
};
#include "gen/inconsolata_ttf.h"

static const color COLORS_BACKGROUND[THEME_MAX] = { COLOR_DEEP_CHARCOAL, COLOR_SKIN };
static const color COLORS_CONTRAST[THEME_MAX] = { COLOR_SKIN, COLOR_DEEP_CHARCOAL };
static const color COLORS_OUTLINE[THEME_MAX] = { COLOR_SOFT_LAVENDER, COLOR_DEEP_VIOLET };
static const color COLORS_SELECT[THEME_MAX] = { COLOR_SKY_BLUE, COLOR_DEEP_BLUE };
static const color COLORS_YELLOW[THEME_MAX] = { COLOR_SCENE, COLOR_MARIGOLD };
static const color COLORS_BLUE[THEME_MAX] = { COLOR_TURQUOISE, COLOR_TEAL };
static const color COLORS_RED[THEME_MAX] = { COLOR_HOTPINK, COLOR_RASPBERRY };

static struct drawit_ctx g_drawit = {
	.status_line = {
		.verbosity = 1
	},
	.gfx = {
		.cam = { .zoom = 1.0f, .zoom_frac = 0.1f }
	}
};

/* HELPERS */
static inline vec2 screen_to_world(const struct graphic_ctx *gfx, vec2 screen)
{
	return (vec2) {
		.x = ( (screen.x - gfx->screen_width/2) / gfx->cam.zoom) + gfx->cam.pos.x,
		.y = ( (screen.y - gfx->screen_height/2) / gfx->cam.zoom) + gfx->cam.pos.y,
	};
}

static inline void set_mouse_world_from_screen(const struct graphic_ctx *gfx, struct mouse *mouse)
{
	mouse->world = screen_to_world(gfx, mouse->screen);
}

static inline NVGcolor color_to_NVGcolor(color c)
{
	return nvgRGBA(c.r, c.g, c.b, c.a);
}

static inline void status_line_set(struct status_line *s, int level, const char *fmt, ...)
{
	va_list args;

	if (level > s->verbosity) return;

	va_start(args, fmt);
	s->len = vsnprintf(s->buf, ARRAY_SIZE(s->buf), fmt, args);
	va_end(args);

	s->len = min(s->len, ARRAY_SIZE(s->buf)-1);
}

/* ==============================
 * DRAWIT HELPERS
 * ==============================
 */
static void drawit_undo(struct drawit_ctx *drawit)
{
	if (canvas_hist_undo(&drawit->hist) == -1) {
		status_line_set(&drawit->status_line, 0, "Already at oldest history");
	}
}
static void drawit_redo(struct drawit_ctx *drawit)
{
	if (canvas_hist_redo(&drawit->hist) == -1) {
		status_line_set(&drawit->status_line, 0, "Already at newest change");
	}
}

static int drawit_select_mouse(struct drawit_ctx *drawit)
{
	struct da_object_handle **selection = &drawit->selection_da;
	struct canvas *canvas = &drawit->canvas;
	struct mouse *mouse = &drawit->gfx.mouse;

	(*selection)->count = 0;
	da_object_handle_append(selection, canvas_object_hit(canvas, mouse->world));

	if ((*selection)->elems[0].kind == OBJECT_KIND_NONE) {
		(*selection)->count = 0;
		return -1;
	}
	return 0;
}

static void drawit_select_rect(struct drawit_ctx *drawit)
{
	struct da_object_handle **selection = &drawit->selection_da;
	struct canvas *canvas = &drawit->canvas;

	(*selection)->count = 0;
	canvas_object_hit_rect(canvas, selection, drawit->select_rect);
}

static void drawit_drag_commit(struct drawit_ctx *drawit)
{
	struct canvas_hist *hist = &drawit->hist;
	struct object_handle *hndls;
	vec2 d;

	d = vec2_sub(drawit->drag_end, drawit->drag_start);
	hndls = da_object_handle_elemdup(drawit->selection_da);

	canvas_hist_record(hist, canvas_cmd_drag_make(hndls, drawit->selection_da->count, d));
}

static void drawit_delete_selection(struct drawit_ctx *drawit)
{
	struct da_object_handle *selection_da = drawit->selection_da;
	struct canvas *canvas = &drawit->canvas;
	struct canvas_hist *hist = &drawit->hist;

	struct object_handle *hndls;
	size_t i;

	for (i = 0; i < selection_da->count; i++) {
		canvas_object_set_deleted(canvas, selection_da->elems[i], true);
	}
	hndls = da_object_handle_elemdup(selection_da);
	canvas_hist_record(hist, canvas_cmd_objs_make(CANVAS_CMD_OBJECT_DELETE, hndls, selection_da->count));
	selection_da->count = 0;
}

static struct object_handle drawit_group_owned(struct drawit_ctx *drawit, struct object_handle *hndls, size_t count)
{
	struct canvas *canvas = &drawit->canvas;
	struct canvas_hist *hist = &drawit->hist;
	int id;

	id = canvas_object_group_owned(canvas, hndls, count);
	if (id < 0) {
		free(hndls);
		return HANDLE_DEFAULT;
	}
	canvas_hist_record(hist, canvas_cmd_make(CANVAS_CMD_OBJECT_GROUP));

	return (struct object_handle) { .id = id, .kind = OBJECT_KIND_GROUP };
}

static void drawit_delete_group(struct drawit_ctx *drawit)
{
	struct da_object_handle *selection_da = drawit->selection_da;
	struct canvas *canvas = &drawit->canvas;
	struct canvas_hist *hist = &drawit->hist;

	if (!g_drawit.selection_da->count) return;
	if (selection_da->elems[0].kind != OBJECT_KIND_GROUP) return;

	canvas_group_set_deleted(canvas, selection_da->elems[0].id, true);
	canvas_hist_record(hist, canvas_cmd_obj_make(CANVAS_CMD_GROUP_DELETE, selection_da->elems[0]));
	selection_da->count = 0;
}

static void drawit_copy_selection(struct drawit_ctx *drawit)
{
	struct da_object_handle *selection_da = drawit->selection_da;
	struct canvas *canvas = &drawit->canvas;
	struct canvas *copy_buffer = &drawit->copy_buffer;

	if (!selection_da->count) return;

	canvas_reset(copy_buffer);
	canvas_objects_copy(copy_buffer, canvas,
	                     selection_da->elems, selection_da->count, NULL);

	g_drawit.selection_da->count = 0;
	status_line_set(&drawit->status_line, 1, "Copied %d objects.", canvas_object_count(copy_buffer));
}

static int drawit_paste(struct drawit_ctx *drawit)
{
	struct da_object_handle **selection_da = &drawit->selection_da;
	struct canvas_hist *hist = &drawit->hist;
	struct canvas *canvas = &drawit->canvas;
	struct canvas *copy_buffer = &drawit->copy_buffer;
	struct mouse *mouse = &drawit->gfx.mouse;
	struct canvas_cmd cmd;
	rect selection_bounds;
	vec2 d;

	if (!canvas_object_count(copy_buffer)) {
		status_line_set(&drawit->status_line, 1, "Copy buffer empty.");
		return -1;
	}

	cmd.kind = CANVAS_CMD_COPY_DST;
	cmd.v.copy_dst.chkpt_before = canvas_checkpoint_make(canvas);

	(*selection_da)->count = 0;
	canvas_object_copy_all(canvas, copy_buffer, selection_da);

	selection_bounds = canvas_objects_global_bounds(canvas, (*selection_da)->elems,
	                                                (*selection_da)->count);
	d = vec2_sub(mouse->world, (vec2) { .x = selection_bounds.x0,
	                                    .y = selection_bounds.y0 } );
	canvas_objects_transl(canvas, (*selection_da)->elems, (*selection_da)->count, d);

	cmd.v.copy_dst.chkpt_after = canvas_checkpoint_make(canvas);
	canvas_hist_record(hist, cmd);

	status_line_set(&drawit->status_line, 1, "Pasted %d objects.", canvas_object_count(copy_buffer));
	return 0;
}

/* ==============================
 * MODES
 * ==============================
 */
static void mode_enter_normal(void);
static void mode_enter_select(void);
static void mode_enter_draw(void);
static void mode_enter_command(void);
static void mode_enter_text(int edit_id);
static void mode_enter_drag(void);

static void mode_exit_set(void) { g_drawit.exit_mode = g_drawit.mode; }
static void mode_exit(void)
{
	switch(g_drawit.exit_mode) {
	case MODE_SELECT: mode_enter_select(); break;
	default: mode_enter_normal();
	}
	g_drawit.exit_mode = MODE_NORMAL;
}

/* MODE: NORMAL */
static void mode_normal_event_camera(struct graphic_ctx *gfx, const sapp_event *e)
{
	struct camera *cam = &gfx->cam;
	struct mouse *mouse = &gfx->mouse;
	float ratio;

	switch(e->type) {
	case SAPP_EVENTTYPE_MOUSE_MOVE:
		if (cam->is_panning) {
			cam->pos.x = cam->pan_pivot_self.x +
			             (cam->pan_pivot_mouse.x - mouse->screen.x)/cam->zoom;
			cam->pos.y = cam->pan_pivot_self.y +
			             (cam->pan_pivot_mouse.y - mouse->screen.y)/cam->zoom;
		}
		break;
	case SAPP_EVENTTYPE_MOUSE_UP:
		cam->is_panning = cam->is_panning && e->mouse_button != SAPP_MOUSEBUTTON_MIDDLE;
		break;
	case SAPP_EVENTTYPE_MOUSE_DOWN:
		if (e->mouse_button == SAPP_MOUSEBUTTON_MIDDLE) {
			cam->is_panning = true;
			cam->pan_pivot_mouse = mouse->screen;
			cam->pan_pivot_self = cam->pos;
		}
		break;
	case SAPP_EVENTTYPE_MOUSE_SCROLL:
		ratio = (1 + cam->zoom_frac * e->scroll_y);
		cam->zoom *= ratio;
		/* (World - OldCamera) * OldZoom = (World - NewCamera) * NewZoom */
		cam->pos.x = mouse->world.x - (mouse->world.x - cam->pos.x) / ratio;
		cam->pos.y = mouse->world.y - (mouse->world.y - cam->pos.y) / ratio;
		break;
	default: break;
	}
}

static int mode_normal_event_transitions(const sapp_event *e)
{
	switch (e->type) {
	case SAPP_EVENTTYPE_CHAR: 
		if (e->char_code == ':') {
			mode_enter_command();
			return 1;
		}
		if (e->char_code == 'i') {
			mode_enter_text(-1);
			return 1;
		}
		break;
	default: break;
	}
	return 0;
}

static void mode_normal_event(const sapp_event *e)
{
	struct canvas_checkpoint *checkpt = &g_drawit.group_checkpoint;
	struct canvas *canvas = &g_drawit.canvas;
	struct pen *pen = &g_drawit.pen;
	struct status_line *status = &g_drawit.status_line;
	struct graphic_ctx *gfx = &g_drawit.gfx;

	struct object_handle *hndls;
	size_t count;

	if (mode_normal_event_transitions(e) != 0)
		return;

	mode_normal_event_camera(gfx, e);

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_DOWN:
		if (e->mouse_button == SAPP_MOUSEBUTTON_LEFT)
			pen->active_colors = &pen->colors_primary;
		else if (e->mouse_button == SAPP_MOUSEBUTTON_RIGHT)
			pen->active_colors = &pen->colors_secondary;
		else break;
		mode_enter_draw();
		break;
	/* Keyboard */
	case SAPP_EVENTTYPE_KEY_DOWN:
		pen->active_colors = &pen->colors_primary;
		if (e->modifiers & SAPP_MODIFIER_ALT)
			pen->active_colors = &pen->colors_secondary;

		switch (e->key_code) {
		case SAPP_KEYCODE_1:
			*pen->active_colors = COLORS_YELLOW;
			break;
		case SAPP_KEYCODE_2:
			*pen->active_colors = COLORS_RED;
			break;
		case SAPP_KEYCODE_3:
			*pen->active_colors = COLORS_BLUE;
			break;
		case SAPP_KEYCODE_4:
			*pen->active_colors = COLORS_CONTRAST;
			break;
		case SAPP_KEYCODE_Z:
			if (e->modifiers & SAPP_MODIFIER_CTRL) {
				drawit_undo(&g_drawit);
			}
			break;
		case SAPP_KEYCODE_R:
			if (e->modifiers & SAPP_MODIFIER_CTRL) {
				drawit_redo(&g_drawit);
			}
			break;
		case SAPP_KEYCODE_W:
			if (e->key_repeat) break;

			if (drawit_select_mouse(&g_drawit) != 0) break;
			mode_exit_set();
			mode_enter_drag();
			break;
		case SAPP_KEYCODE_S:
			mode_enter_select();
			break;
		case SAPP_KEYCODE_X:
			if (e->key_repeat) break;

			if (drawit_select_mouse(&g_drawit) != 0) break;
			drawit_delete_selection(&g_drawit);
			break;
		case SAPP_KEYCODE_A:
			if (e->key_repeat) break;

			if (g_drawit.is_grouping) {
				g_drawit.is_grouping = false;

				if (canvas_objects_created_after(canvas, *checkpt,
				                                 &hndls, &count) != 0) {
					status_line_set(status, 1, "Invalid Grouping Checkpoint");
					break;
				}
				drawit_group_owned(&g_drawit, hndls, count);
				status_line_set(status, 1, "Commit Group");
			} else {
				g_drawit.is_grouping = true;

				*checkpt = canvas_checkpoint_make(canvas);
				status_line_set(status, 1, "Begin Group");
			}
			break;
		case SAPP_KEYCODE_C:
			if (!(e->modifiers & SAPP_MODIFIER_CTRL)) break;
			if (e->key_repeat) break;
			
			if (drawit_select_mouse(&g_drawit) != 0) break;
			drawit_copy_selection(&g_drawit);
			break;
		case SAPP_KEYCODE_V:
			if (!(e->modifiers & SAPP_MODIFIER_CTRL)) break;
			if (e->key_repeat) break;
			drawit_paste(&g_drawit);
			g_drawit.selection_da->count = 0;
			break;
		case SAPP_KEYCODE_M:
			/* g_drawit.save_idx = g_drawit.hist.cursor; */
			break;
		default: break;
		}

		pen->active_colors = &pen->colors_primary;
		break;
	case SAPP_EVENTTYPE_KEY_UP: break;
	default: break;
	}
}

static void mode_enter_normal(void)
{
	struct da_object_handle *selection = g_drawit.selection_da;

	g_drawit.mode = MODE_NORMAL;
	g_drawit.gfx.mouse.hide = false;
	sapp_show_mouse(false);

	selection->count = 0;
	g_drawit.select_state = SELECT_HOVER_ONE;
}

/* MODE: SELECT */
static void mode_select_event(const sapp_event *e)
{
	struct mouse *mouse = &g_drawit.gfx.mouse;
	struct object_handle hndl;
	struct object_handle *hndls;

	switch(g_drawit.select_state) {
	case SELECT_HOVER_ONE:
		drawit_select_mouse(&g_drawit);
		break;
	case SELECT_MULTI_ONGOING:
		drawit_select_rect(&g_drawit);
		break;
	default: break;
	}

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_DOWN:
		hndl = canvas_object_hit(&g_drawit.canvas, mouse->world);
		if (hndl.kind != OBJECT_KIND_NONE) {
			mode_exit_set();
			mode_enter_drag();
			break;
		}

		g_drawit.select_state  = SELECT_MULTI_ONGOING;
		g_drawit.select_anchor = mouse->world;
		g_drawit.select_rect   = rect_fit2(mouse->world, mouse->world);
		break;
	case SAPP_EVENTTYPE_MOUSE_MOVE:
		if (g_drawit.select_state == SELECT_MULTI_ONGOING) {
			g_drawit.select_rect = rect_fit2(g_drawit.select_anchor, mouse->world);
		}
		break;
	case SAPP_EVENTTYPE_MOUSE_UP:
		if (g_drawit.selection_da->count) {
			g_drawit.select_state = SELECT_MULTI_FINISH;
		} else {
			g_drawit.select_state = SELECT_HOVER_ONE;
		}
		break;
	default: break;
	}

	if (g_drawit.select_state == SELECT_MULTI_ONGOING) return;

	switch (e->type) {
	case SAPP_EVENTTYPE_CHAR:
		switch(e->char_code) {
		case 'i':
			if (!g_drawit.selection_da->count) break;
			if (g_drawit.selection_da->elems[0].kind != OBJECT_KIND_TEXT) break;

			mode_exit();
			mode_enter_text(g_drawit.selection_da->elems[0].id);
			break;
		default: break;
		}
		break;
	case SAPP_EVENTTYPE_KEY_DOWN:
		switch(e->key_code) {
		case SAPP_KEYCODE_Z:
			if (e->modifiers & SAPP_MODIFIER_CTRL) {
				drawit_undo(&g_drawit);
			}
			break;
		case SAPP_KEYCODE_R:
			if (e->modifiers & SAPP_MODIFIER_CTRL) {
				drawit_redo(&g_drawit);
			}
			break;
		case SAPP_KEYCODE_W:
			if (e->key_repeat) break;

			if (!g_drawit.selection_da->count) break;
			mode_exit_set();
			mode_enter_drag();
			break;
		case SAPP_KEYCODE_X:
			if (e->key_repeat) break;

			if (!g_drawit.selection_da->count) break;
			drawit_delete_selection(&g_drawit);
			break;
		case SAPP_KEYCODE_A:
			if (e->key_repeat) break;

			if (e->modifiers & SAPP_MODIFIER_SHIFT) {
				drawit_delete_group(&g_drawit);
				g_drawit.select_state = SELECT_HOVER_ONE;
			} else if (g_drawit.selection_da->count > 1) {
				hndls = da_object_handle_elemdup(g_drawit.selection_da);
				hndl = drawit_group_owned(&g_drawit, hndls, g_drawit.selection_da->count);
				g_drawit.selection_da->count = 0;
				da_object_handle_append(&g_drawit.selection_da, hndl);
			}
			break;
		case SAPP_KEYCODE_C:
			if (!(e->modifiers & SAPP_MODIFIER_CTRL)) break;
			if (e->key_repeat) break;
			drawit_copy_selection(&g_drawit);
			g_drawit.select_state = SELECT_HOVER_ONE;
			break;
		case SAPP_KEYCODE_V:
			if (!(e->modifiers & SAPP_MODIFIER_CTRL)) break;
			if (e->key_repeat) break;
			drawit_paste(&g_drawit);
			g_drawit.select_state = SELECT_MULTI_FINISH;
			break;
		case SAPP_KEYCODE_ESCAPE:
			g_drawit.select_state = SELECT_HOVER_ONE;
			mode_exit();
			break;
		default: break;
		}
		break;
	default:
		break;
	}
}

static void mode_enter_select(void)
{
	g_drawit.mode = MODE_SELECT;
	g_drawit.gfx.mouse.hide = true;
	sapp_show_mouse(true);
}

/* MODE: DRAG */
static void mode_drag_event(const sapp_event *e)
{
	struct da_object_handle *selection_da = g_drawit.selection_da;
	struct canvas *canvas = &g_drawit.canvas;
	struct mouse *mouse = &g_drawit.gfx.mouse;
	vec2 d;

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_UP:
		drawit_drag_commit(&g_drawit);
		mode_exit();
		break;
	case SAPP_EVENTTYPE_MOUSE_MOVE:
		d = vec2_sub(mouse->world, g_drawit.drag_end);
		canvas_objects_transl(canvas, selection_da->elems, selection_da->count, d);
		g_drawit.drag_end = mouse->world;
		break;

	case SAPP_EVENTTYPE_KEY_UP:
		if (e->key_repeat) break;

		switch (e->key_code) {
		case SAPP_KEYCODE_W:
			drawit_drag_commit(&g_drawit);
			mode_exit();
			break;
		default: break;
		}
		break;

	case SAPP_EVENTTYPE_KEY_DOWN:
		if (e->key_repeat) break;

		switch (e->key_code) {
		case SAPP_KEYCODE_ESCAPE:
			d = vec2_sub(g_drawit.drag_start, g_drawit.drag_end);
			canvas_objects_transl(canvas, selection_da->elems, selection_da->count, d);
			mode_exit();
		default: break;
		}
		break;
	default:
		break;
	}
}

static void mode_enter_drag(void)
{
	struct graphic_ctx *gfx = &g_drawit.gfx;

	g_drawit.mode = MODE_DRAG;
	gfx->mouse.hide = true;
	sapp_show_mouse(false);

	g_drawit.drag_start = gfx->mouse.world;
	g_drawit.drag_end = gfx->mouse.world;
}

/* MODE: DRAW */

static void mode_draw_stroke_try_append(struct stroke_store *store, struct pen_pt pt)
{
	const int MIN_PX = 2;
	static struct pen_pt last_valid_pt = PEN_PT_INIT;

	if (vec2_dist2(pt.coord, last_valid_pt.coord) < MIN_PX*MIN_PX)
		return;
	last_valid_pt = pt;

	stroke_store_append_point(store, pt);
}

static void mode_draw_event(const sapp_event *e)
{
	struct stroke_store *store = &g_drawit.canvas.stroke_store;
	struct pen *pen = &g_drawit.pen;

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_UP:
		mode_exit();
		break;
	case SAPP_EVENTTYPE_MOUSE_MOVE:
		mode_draw_stroke_try_append(store, pen->curr_pt);
		break;
	default: break;
	}
}

static void mode_enter_draw(void)
{
	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct status_line *status = &g_drawit.status_line;

	struct stroke_store *store = &g_drawit.canvas.stroke_store;
	struct canvas_hist *hist = &g_drawit.hist;
	struct pen *pen = &g_drawit.pen;
	const color *colors = *pen->active_colors;

	if (status->len) status->len = 0;

	g_drawit.mode = MODE_DRAW;
	gfx->mouse.hide = false;
	sapp_show_mouse(false);

	stroke_store_begin(store, colors);
	stroke_store_append_point(store, pen->curr_pt);
	/* What's recorded is only the 'act' of creating a stroke */
	canvas_hist_record(hist, canvas_cmd_make(CANVAS_CMD_STROKE_CREATE));
}


/* MODE: COMMAND */

static void command_exec(const char *str)
{
	struct gapbuf_caret caret;
	struct status_line *status = &g_drawit.status_line;
	int tmp;

	if (str[0] == ':') {
		str++;
		if (str[0] == 'l') {
			g_drawit.theme = THEME_LIGHT;
			status_line_set(status, 0, "theme=light");
		}
		else if (drawit_strcasecmp(str, "dark") == 0) {
			g_drawit.theme = THEME_DARK;
			status_line_set(status, 0, "theme=dark");
		}
		else if (drawit_strcasecmp(str, "nu") == 0 && g_drawit.mode_text.last_text_id >= 0) {
			caret = g_drawit.canvas.text_store.text_da->elems[g_drawit.mode_text.last_text_id].caret;
			status_line_set(status, 0, "Row: %d Col: %d", caret.row, caret.col);
		}
		else if (drawit_strcasecmp(str, "q") == 0 || drawit_strcasecmp(str, "quit") == 0) {
			sapp_request_quit();
		}
		else if (drawit_strcasecmp(str, "meta") == 0) {
			status_line_set(status, 0, "Drawit "DRAWIT_VER" - Compiled on " __DATE__ " for "OS_STR" "ARCH_STR);
		}
		else if (drawit_strcasecmp(str, "selout") == 0) {
			g_drawit.hide_selection_outline = !g_drawit.hide_selection_outline;
			status_line_set(status, 0, "toggle selection outline");
		}
		else if (sscanf(str, "verbosity %d", &tmp) == 1) {
			g_drawit.status_line.verbosity = tmp;
			status_line_set(status, 0, "verbosity=%d", tmp);
		}
		else {
			status_line_set(status, 0, "unknown command");
		}
	}
}

static void mode_command_event(const sapp_event *e)
{
	struct status_line *status = &g_drawit.status_line;

	if (e->type == SAPP_EVENTTYPE_CHAR && status->len < STATUS_LINE_MAX-1) {
		status->buf[status->len++] = e->char_code;
		return;
	}
	if (e->type != SAPP_EVENTTYPE_KEY_DOWN)
		return;

	switch (e->key_code) {
	case SAPP_KEYCODE_BACKSPACE:
		if (status->len <= 1)
			break;

		status->len--;
		break;
	case SAPP_KEYCODE_ENTER:
		status->buf[status->len] = '\0';
		command_exec(status->buf); /* status line is reused to write results. don't zero */

		mode_exit();
		break;
	case SAPP_KEYCODE_ESCAPE:
		mode_exit();
		status->len = 0;
		break;
	default: break;
	}
}

static void mode_enter_command(void)
{
	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct status_line *status = &g_drawit.status_line;

	g_drawit.mode = MODE_COMMAND;
	gfx->mouse.hide = true;
	status_line_set(status, 0, ":");
	sapp_show_mouse(true);
}


/* MODE: TEXT */

static void text_obj_update_bounds(struct text_obj *t, NVGcontext *ctx);

static enum parse_result parse_motion(struct parse_ctx *ctx, const struct text_obj *t,
                                      struct string_view motion, int *idx)
{
	int len;
	int search_dir;

	len = gapbuf_len(t->buf);

	*idx = t->buf->gap_start;

	switch(motion.data[0]) {
	case 'h':
		*idx = gapbuf_left(t->buf);
		break;
	case 'j':
		*idx = text_obj_down(t);
		break;
	case 'k':
		*idx = text_obj_up(t);
		break;
	case 'l':
		*idx = gapbuf_right(t->buf);
		break;
	case '0':
		*idx = gapbuf_line_start(t->buf, *idx);
		break;
	case '$':
		*idx = gapbuf_line_end(t->buf, *idx);
		break;
	case 'W':
		*idx = gapbuf_next_word_start(t->buf, *idx);
		break;
	case 'w':
		*idx = gapbuf_next_class_start(t->buf, *idx);
		break;
	case 'E':
		*idx = gapbuf_next_word_end(t->buf, *idx)-1;
		if (gapbuf_at(t->buf, *idx) == '\n') {
			(*idx)++; /* edge case /w empty \n at end of buf */
		}
		break;
	case 'e':
		*idx = gapbuf_next_class_end(t->buf, *idx)-1;
		if (gapbuf_at(t->buf, *idx) == '\n') {
			(*idx)++;
		}
		break;
	case 'B':
		*idx = gapbuf_prev_word_start(t->buf, (*idx)-1);
		break;
	case 'b':
		*idx = gapbuf_prev_class_start(t->buf, (*idx)-1);
		break;
	case 'G':
		*idx = gapbuf_line_start(t->buf, gapbuf_len(t->buf));
		break;
	case 'g':
		if (motion.len < 2) return PARSE_PENDING;
		if (motion.data[1] != motion.data[0]) return PARSE_FAIL;
		*idx = 0;
		break;

	case ';': case ',':
	case 'f': case 'F':
		search_dir = 1;
		switch(motion.data[0]) {
		case 'f':
			if (motion.len < 2) return PARSE_PENDING;
			ctx->f_search = motion.data[1];
			ctx->f_dir = 1;
			break;
		case 'F':
			if (motion.len < 2) return PARSE_PENDING;
			ctx->f_search = motion.data[1];
			ctx->f_dir = -1;
			break;
		case ';':
			search_dir = 1;
			break;
		case ',':
			search_dir = -1;
			break;
		}

		if (ctx->f_dir * search_dir == 1) {
			*idx = gapbuf_nextc(t->buf, min((*idx)+1, len), ctx->f_search);
		} else {
			*idx = gapbuf_prevc(t->buf, max((*idx)-1, 0), ctx->f_search);
		}
		if (*idx == -1) return PARSE_FAIL;

		if (ctx->f_dir * search_dir == 1) {
			if (*idx >= gapbuf_line_end(t->buf, *idx)) return PARSE_FAIL;
		} else {
			if (*idx < gapbuf_line_start(t->buf, *idx)) return PARSE_FAIL;
		}
		break;
	default: return PARSE_FAIL;
	}
	return PARSE_DONE;
}

static enum parse_result parse_motion_range(struct parse_ctx *ctx, const struct text_obj *t,
                                            struct string_view motion,
                                            struct range *out, enum vim_optype *optype)
{
	char openc, closec;
	int line_end, idx, len;

	if (optype) *optype = OPTYPE_CHARWISE;

	out->start = t->buf->gap_start;
	len = gapbuf_len(t->buf);

	switch(parse_motion(ctx, t, motion, &idx)) {
	case PARSE_PENDING: return PARSE_PENDING;
	case PARSE_DONE:
		if (idx > out->start) {
			out->end = idx;
		}
		else {
			out->end = out->start;
			out->start = idx;
		}
		switch(motion.data[0]) {
		case 'e':
		case 'E':
			(out->end)++;
			break;
		case 'j': case 'k':
			out->start = gapbuf_line_start(t->buf, out->start);
			out->end = gapbuf_line_end(t->buf, out->end);
			if (optype) *optype = OPTYPE_LINEWISE;
			break;
		case 'w':
			line_end = gapbuf_line_end(t->buf, out->start);
			out->end = min(idx, line_end);
			break;
		default:
			break;
		}
		return PARSE_DONE;
	default: break;
	}

	if (motion.data[0] != 'i' && motion.data[0] != 'a') return PARSE_FAIL;
	if (motion.len < 2) return PARSE_PENDING;

	switch(motion.data[1]) {
	case 'w':
		out->start = gapbuf_class_start(t->buf, out->start);
		out->end = gapbuf_class_end(t->buf, out->start);
		if (motion.data[0] == 'a') {
			out->end = gapbuf_incr_while(t->buf, out->end, H_SPACES, ARRAY_SIZE(H_SPACES)-1);
			out->start = gapbuf_decr_while(t->buf, (out->start)-1, H_SPACES, ARRAY_SIZE(H_SPACES)-1)+1;
		}
		return PARSE_DONE;
	case '(': case '{': case 'b':
	case '\'': case '\"':
		switch(motion.data[1]) {
		case '(':
		case 'b':
			openc = '(';
			closec = ')';
			break;
		case '{':
			openc = '{';
			closec = '}';
			break;
		default:
			openc = closec = motion.data[1];
			break;
		}

		out->start = gapbuf_prevc(t->buf, out->start, openc);
		if (out->start == -1) {
			out->start = t->buf->gap_start;
			out->start = gapbuf_nextc(t->buf, out->start, openc);
			if (out->start == -1) return PARSE_FAIL;
		}

		if ((out->start)+1 > len) return PARSE_FAIL;
		out->end = gapbuf_nextc(t->buf, (out->start)+1, closec);
		if (out->end == -1) return PARSE_FAIL;
		(out->end)++;

		if (motion.data[0] == 'i') {
			out->start += 1;
			out->end -= 1;
		}
		out->start = max(out->start, 0);
		out->end = min(out->end, len);
		return PARSE_DONE;
	default: return PARSE_FAIL;
	}
	/* unreachable */
}

void get_line_range(struct gapbuf *buf, struct range *out)
{
	out->start = gapbuf_line_start(buf, buf->gap_start);
	out->end = gapbuf_line_end(buf, buf->gap_start);
}

static void mode_text_yank_range(struct mode_text_ctx *ctx, struct gapbuf *buf,
                                 struct range r, enum vim_optype reg_type)
{
	DA_RESET(ctx->default_reg);
	da_char_append_empty(&ctx->default_reg, r.end - r.start);
	gapbuf_copy_range(ctx->default_reg->elems, buf, r.start, r.end - r.start);
	ctx->default_reg_type = reg_type;
}

static void mode_text_delete_range(struct gapbuf *buf, struct range r, enum vim_optype optype)
{
	int len = gapbuf_len(buf);

	switch(optype) {
	case OPTYPE_LINEWISE: /* delete \n */
		if (r.end < len) {
			r.end++;
		} else {
			r.start = max(r.start-1, 0);
		}
		/* fall through */
	case OPTYPE_CHARWISE:
	default:
		gapbuf_delete_range(buf, r.start, r.end - r.start);
		gapbuf_open(buf, r.start);
		break;
	}
}

static void mode_text_paste(struct mode_text_ctx *ctx, struct gapbuf **buf, int idx)
{
	int len = gapbuf_len(*buf);

	switch(ctx->default_reg_type) {
	case OPTYPE_LINEWISE:
		gapbuf_open(*buf, gapbuf_line_end(*buf, idx));
		gapbuf_insert(buf, '\n');
		gapbuf_insert_n(buf, ctx->default_reg->elems, ctx->default_reg->count);
		break;
	case OPTYPE_CHARWISE:
	default:
		gapbuf_open(*buf, min(idx+1, len));
		gapbuf_insert_n(buf, ctx->default_reg->elems, ctx->default_reg->count);
		break;
	}
}

static void mode_text_paste_backwards(struct mode_text_ctx *ctx, struct gapbuf **buf, int idx)
{
	switch(ctx->default_reg_type) {
	case OPTYPE_LINEWISE:
		gapbuf_open(*buf, gapbuf_line_start(*buf, idx));
		gapbuf_insert_n(buf, ctx->default_reg->elems, ctx->default_reg->count);
		gapbuf_insert(buf, '\n');
		break;
	case OPTYPE_CHARWISE:
	default:
		gapbuf_open(*buf, idx);
		gapbuf_insert_n(buf, ctx->default_reg->elems, ctx->default_reg->count);
		break;
	}
}

static void text_obj_ensure_inclusive_caret(struct text_obj *t)
{
	const bool valid_caret_pos = t->buf->gap_start < (size_t)gapbuf_len(t->buf)
		       && gapbuf_at(t->buf, t->buf->gap_start) != '\n';
	if (!valid_caret_pos) {
		gapbuf_open(t->buf, gapbuf_left(t->buf));
	}
}

static void mode_text_normal_event(const sapp_event *e)
{
	const bool ctrl = e->modifiers & SAPP_MODIFIER_CTRL;
	const bool alt  = e->modifiers & SAPP_MODIFIER_ALT;
	const bool super  = e->modifiers & SAPP_MODIFIER_SUPER;

	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct status_line *status = &g_drawit.status_line;

	struct mode_text_ctx *ctx = &g_drawit.mode_text;

	struct text_store *store = &g_drawit.canvas.text_store;
	struct text_obj *t = store->text_da->elems + ctx->active_text_id;

	enum vim_optype reg_type, del_type;

	struct string_view sv;
	struct range range;
	int len, line_end;
	int idx;

	assert(t);

	len = gapbuf_len(t->buf);

	if (e->type == SAPP_EVENTTYPE_KEY_DOWN && e->key_code == SAPP_KEYCODE_ESCAPE) {
		if (ctx->pending_len > 0) {
			goto reset;
		}
		ctx->last_text_id = ctx->active_text_id;
		ctx->active_text_id = -1;
		mode_exit();
		return;
	}
	if (ctrl || alt || super || e->type != SAPP_EVENTTYPE_CHAR) return;

	ctx->pending[(ctx->pending_len)++] = e->char_code;
	status_line_set(status, 1, "%.*s", ctx->pending_len, ctx->pending);
	sv = (struct string_view) { .data = ctx->pending, .len = ctx->pending_len };

	switch (parse_motion(&ctx->parse_ctx, t, sv, &idx)) {
	case PARSE_PENDING: return;
	case PARSE_DONE:
		if (ctx->pending[0] == 'j' || ctx->pending[0] == 'k') {
			text_obj_set_cursor_no_override_max(t, idx);
		}
		else {
			text_obj_set_cursor(t, idx);
		}
		goto reset;
	default: break;
	}

	switch(ctx->pending[0]) {
	case 'a':
		/* can go to len, unlike gapbuf_right */
		if (gapbuf_at(t->buf, t->buf->gap_start) != '\n') {
			gapbuf_open(t->buf, t->buf->gap_start+1);
		}
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'A':
		gapbuf_open(t->buf, gapbuf_line_end(t->buf, t->buf->gap_start));
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'i':
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'I':
		gapbuf_open(t->buf, gapbuf_line_start(t->buf, t->buf->gap_start));
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'o':
		line_end = gapbuf_line_end(t->buf, t->buf->gap_start);
		gapbuf_open(t->buf, line_end);
		gapbuf_insert(&t->buf, '\n');
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'O':
		gapbuf_open(t->buf, gapbuf_line_start(t->buf, t->buf->gap_start));
		gapbuf_insert(&t->buf, '\n');
		gapbuf_open(t->buf, text_obj_up(t));
		ctx->mode = MODE_TEXT_INSERT;
		goto reset;
	case 'v':
		ctx->visual_anchor = t->buf->gap_start;
		ctx->mode = MODE_TEXT_VISUAL;
		ctx->visual_type = OPTYPE_CHARWISE;
		goto reset;
	case 'V':
		ctx->visual_anchor = t->buf->gap_start;
		ctx->mode = MODE_TEXT_VISUAL;
		ctx->visual_type = OPTYPE_LINEWISE;
		goto reset;

	case '.':
		goto reset;

	case 'r':
		if (ctx->pending_len < 2) return;
		if (t->buf->gap_start >= (size_t)len) goto reset;
		t->buf->data[t->buf->gap_end] = ctx->pending[1];
		goto reset;

	case 's':
		ctx->mode = MODE_TEXT_INSERT;
		/* fall through */
	case 'x':
		if (t->buf->gap_start >= (size_t)len) goto reset;

		range.start = t->buf->gap_start;
		range.end = range.start+1;
		mode_text_yank_range(ctx, t->buf, range, OPTYPE_CHARWISE);
		mode_text_delete_range(t->buf, range, OPTYPE_CHARWISE);
		goto reset;

	case 'y':
		if (ctx->pending_len < 2) return;
		if (ctx->pending[1] == ctx->pending[0]) {
			get_line_range(t->buf, &range);
			reg_type = OPTYPE_LINEWISE;
		}
		else {
			switch(parse_motion_range(&ctx->parse_ctx, t, string_view_chop_left(sv),
			                          &range, &reg_type)) {
			case PARSE_PENDING: return;
			case PARSE_DONE: break;
			case PARSE_FAIL: goto reset;
			}
		}
		mode_text_yank_range(ctx, t->buf, range, reg_type);
		break;

	case 'C':
		ctx->mode = MODE_TEXT_INSERT;
		/* fall through */
	case 'D':
		range.start = t->buf->gap_start;
		range.end = gapbuf_line_end(t->buf, range.start);
		mode_text_yank_range(ctx, t->buf, range, OPTYPE_CHARWISE);
		mode_text_delete_range(t->buf, range, OPTYPE_CHARWISE);
		goto reset;

	case 'd': case 'c':
		if (ctx->pending_len < 2) return;
		if (ctx->pending[1] == ctx->pending[0]) {
			get_line_range(t->buf, &range);
			reg_type = OPTYPE_LINEWISE;
			del_type = ctx->pending[1] == 'c' ? OPTYPE_CHARWISE : OPTYPE_LINEWISE;
		}
		else {
			switch(parse_motion_range(&ctx->parse_ctx, t, string_view_chop_left(sv),
			                          &range, &reg_type)) {
			case PARSE_PENDING: return;
			case PARSE_DONE: break;
			case PARSE_FAIL: goto reset;
			}
			del_type = reg_type;
		}
		mode_text_yank_range(ctx, t->buf, range, reg_type);
		mode_text_delete_range(t->buf, range, del_type);

		if (ctx->pending[0] == 'c') {
		       	ctx->mode = MODE_TEXT_INSERT;
		}
		goto reset;

	case 'p':
		mode_text_paste(ctx, &t->buf, t->buf->gap_start);
		goto reset;
	case 'P':
		mode_text_paste_backwards(ctx, &t->buf, t->buf->gap_start);
		goto reset;

	default: goto reset;
	}
reset:
	ctx->pending_len = 0;
	status_line_set(status, 1, "");

	if (ctx->mode == MODE_TEXT_NORMAL) {
		text_obj_ensure_inclusive_caret(t);
	}

	text_obj_update_bounds(t, gfx->vg);
	text_obj_gapbuf_modified(t);
}

static void text_obj_anchor_to_range(struct text_obj *t, int anchor, enum vim_optype anchor_type, int *start, int *end)
{
	int len;

	len = gapbuf_len(t->buf);

	*start = min(anchor, (int)t->buf->gap_start);
	*end = max(anchor, (int)t->buf->gap_start);

	switch(anchor_type) {
	case OPTYPE_LINEWISE:
		*start = gapbuf_line_start(t->buf, *start);
		*end = gapbuf_line_end(t->buf, *end);
		break;
	case OPTYPE_CHARWISE:
	default:
		*end = min(*end + 1, len); /* +1 end included */
		break;
	}
	return;
}

static void mode_text_visual_event(const sapp_event *e)
{
	const bool ctrl = e->modifiers & SAPP_MODIFIER_CTRL;
	const bool alt  = e->modifiers & SAPP_MODIFIER_ALT;
	const bool super  = e->modifiers & SAPP_MODIFIER_SUPER;

	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct status_line *status = &g_drawit.status_line;

	struct mode_text_ctx *ctx = &g_drawit.mode_text;

	struct text_store *store = &g_drawit.canvas.text_store;
	struct text_obj *t = store->text_da->elems + ctx->active_text_id;

	enum mode_text exit_mode = MODE_TEXT_NORMAL;
	struct string_view sv;

	struct range range;
	int idx;

	assert(t);

	if (e->type == SAPP_EVENTTYPE_KEY_DOWN && e->key_code == SAPP_KEYCODE_ESCAPE) {
		goto finish;
	}
	if (ctrl || alt || super || e->type != SAPP_EVENTTYPE_CHAR) return;

	ctx->pending[(ctx->pending_len)++] = e->char_code;
	status_line_set(status, 1, "%.*s", ctx->pending_len, ctx->pending);
	sv = (struct string_view) { .data = ctx->pending, .len = ctx->pending_len };

	switch (parse_motion(&ctx->parse_ctx, t, sv, &idx)) {
	case PARSE_PENDING: return;
	case PARSE_DONE:
		if (ctx->pending[0] == 'j' || ctx->pending[0] == 'k') {
			text_obj_set_cursor_no_override_max(t, idx);
		}
		else {
			text_obj_set_cursor(t, idx);
		}
		goto reset;
	default: break;
	}

	switch(parse_motion_range(&ctx->parse_ctx, t, sv, &range, NULL)) {
	case PARSE_PENDING: return;
	case PARSE_DONE:
		ctx->visual_anchor = range.start;
		gapbuf_open(t->buf, range.end-1);
		goto reset;
	case PARSE_FAIL: break;
	}

	switch(ctx->pending[0]) {
	case 'v':
		if (ctx->visual_type == OPTYPE_CHARWISE) goto finish;
		ctx->visual_type = OPTYPE_CHARWISE;
		goto reset;
	case 'V':
		if (ctx->visual_type == OPTYPE_LINEWISE) goto finish;
		ctx->visual_type = OPTYPE_LINEWISE;
		goto reset;

	case 'r':
		/* memset the range */
		goto finish;

	case 'y':
		text_obj_anchor_to_range(t, ctx->visual_anchor, ctx->visual_type, &range.start, &range.end);
		mode_text_yank_range(ctx, t->buf, range, ctx->visual_type);
		goto finish;

	case 's':
	case 'C': case 'c':
		exit_mode = MODE_TEXT_INSERT;
		/* fall through */
	case 'x':
	case 'D': case 'd':
		text_obj_anchor_to_range(t, ctx->visual_anchor, ctx->visual_type, &range.start, &range.end);
		mode_text_yank_range(ctx, t->buf, range, ctx->visual_type);
		mode_text_delete_range(t->buf, range, ctx->visual_type);
		goto finish;

	case 'p': case 'P':
		text_obj_anchor_to_range(t, ctx->visual_anchor, ctx->visual_type, &range.start, &range.end);
		mode_text_paste(ctx, &t->buf, range.end);
		mode_text_yank_range(ctx, t->buf, range, ctx->visual_type);
		mode_text_delete_range(t->buf, range, ctx->visual_type);
		goto finish;

	default: goto finish;
	}

finish:
	ctx->mode = exit_mode;
reset:
	ctx->pending_len = 0;
	status_line_set(status, 1, "");

	text_obj_ensure_inclusive_caret(t);

	text_obj_update_bounds(t, gfx->vg);
	text_obj_gapbuf_modified(t);
	
}

static void mode_text_insert_event(const sapp_event *e)
{
	const bool ctrl = e->modifiers & SAPP_MODIFIER_CTRL;
	const bool alt  = e->modifiers & SAPP_MODIFIER_ALT;
	const bool super  = e->modifiers & SAPP_MODIFIER_SUPER;

	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct mode_text_ctx *ctx = &g_drawit.mode_text;

	struct text_store *store = &g_drawit.canvas.text_store;
	struct text_obj *t = store->text_da->elems + ctx->active_text_id;

	const char *str;
	int buf_cursor_idx = t->buf->gap_start;
	int idx;

	assert(t);

	switch(e->type) {
	case SAPP_EVENTTYPE_CHAR:
		if (ctrl || super) return;
		gapbuf_insert(&t->buf, (unsigned char)e->char_code);
		break;
	case SAPP_EVENTTYPE_CLIPBOARD_PASTED:
		str = sapp_get_clipboard_string();
		gapbuf_insert_n(&t->buf, str, strlen(str));
		break;
	case SAPP_EVENTTYPE_KEY_DOWN: break;
	default: return;
	}

	switch (e->key_code) {
	case SAPP_KEYCODE_LEFT:
		if (ctrl) {
			text_obj_set_cursor(t, gapbuf_prev_word_start(t->buf, buf_cursor_idx-1));
		}
		else if (alt) {
			text_obj_set_cursor(t, gapbuf_prev_class_start(t->buf, buf_cursor_idx-1));
		}
		else {
			text_obj_set_cursor(t, gapbuf_left(t->buf));
		}
		return;
	case SAPP_KEYCODE_RIGHT:
		if (ctrl) {
			text_obj_set_cursor(t, gapbuf_next_word_end(t->buf, buf_cursor_idx));
		}
		else if (alt) {
			text_obj_set_cursor(t, gapbuf_next_class_end(t->buf, buf_cursor_idx));
		}
		else {
			text_obj_set_cursor(t, gapbuf_right(t->buf));
		}
		return;
	case SAPP_KEYCODE_UP:
		text_obj_set_cursor_no_override_max(t, text_obj_up(t));
		return;
	case SAPP_KEYCODE_DOWN:
		text_obj_set_cursor_no_override_max(t, text_obj_down(t));
		return;
	case SAPP_KEYCODE_HOME:
		text_obj_set_cursor(t, gapbuf_line_start(t->buf, buf_cursor_idx));
		return;
	case SAPP_KEYCODE_END:
		text_obj_set_cursor(t, gapbuf_line_end(t->buf, buf_cursor_idx));
		return;
	case SAPP_KEYCODE_PAGE_UP:
		text_obj_set_cursor(t, 0);
		return;
	case SAPP_KEYCODE_PAGE_DOWN:
		text_obj_set_cursor(t, gapbuf_line_start(t->buf, gapbuf_len(t->buf)));
		return;

	case SAPP_KEYCODE_BACKSPACE:
		gapbuf_backspace(t->buf);
		break;
	case SAPP_KEYCODE_DELETE:
		gapbuf_delete(t->buf);
		break;
	case SAPP_KEYCODE_ENTER:
		gapbuf_insert(&t->buf, '\n');
		break;
	case SAPP_KEYCODE_TAB:
		gapbuf_insert(&t->buf, '\t');
		break;
	case SAPP_KEYCODE_W:
		if (!ctrl) break;
		idx = gapbuf_prev_word_start(t->buf, buf_cursor_idx-1);
		gapbuf_delete_range(t->buf, idx, buf_cursor_idx - idx);
		break;
	case SAPP_KEYCODE_ESCAPE:
		text_obj_set_cursor(t, gapbuf_left(t->buf));
		ctx->mode = MODE_TEXT_NORMAL;
		break;
	default: break;
	}

	text_obj_update_bounds(t, gfx->vg);
	text_obj_gapbuf_modified(t);
}

static void mode_text_event(const sapp_event *e)
{
	struct mode_text_ctx *ctx = &g_drawit.mode_text;

	switch (ctx->mode) {
	case MODE_TEXT_NORMAL:
		mode_text_normal_event(e);
		break;
	case MODE_TEXT_INSERT:
		mode_text_insert_event(e);
		break;
	case MODE_TEXT_VISUAL:
		mode_text_visual_event(e);
		break;
	default: break;
	}
}

static void mode_enter_text(int edit_id)
{
	struct text_store *store = &g_drawit.canvas.text_store;
	struct canvas_hist *hist = &g_drawit.hist;
	const color *colors = *g_drawit.pen.active_colors;
	struct graphic_ctx *gfx = &g_drawit.gfx;

	if (edit_id >= 0) {
		g_drawit.mode_text.active_text_id = edit_id;
	} else {
		text_store_append(store, colors, gfx->font_handle, FONT_SIZE_DEFAULT, gfx->mouse.world);
		canvas_hist_record(hist, canvas_cmd_make(CANVAS_CMD_TEXT_CREATE));

		g_drawit.mode_text.active_text_id = store->text_da->count-1;
	}

	g_drawit.gfx.mouse.hide = true;
	g_drawit.mode = MODE_TEXT;
	g_drawit.mode_text.mode = MODE_TEXT_INSERT;
	sapp_show_mouse(true);
}

/* ==============================
 * NVG DRAW FUNCS
 * ==============================
 */

static inline void text_obj_set_nvg_ctx(const struct text_obj *t, NVGcontext *ctx, float *line_height, float *tab_width)
{
	nvgFontSize(ctx, t->font_size);
	nvgFontFaceId(ctx, t->font_handle);
	nvgTextAlign(ctx, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

	if (line_height) *line_height = t->font_size * LEADING_RATIO;
	if (tab_width) *tab_width = nvgTextBounds(ctx, 0, 0, " ", NULL, NULL) * TAB_SPACE;
}

void draw_bounds(struct graphic_ctx *gfx, rect bounds, const color c)
{
	nvgBeginPath(gfx->vg);
	nvgRect(gfx->vg,
		bounds.x0,
		bounds.y0,
		bounds.x1 - bounds.x0,
		bounds.y1 - bounds.y0
	);
	nvgStrokeColor(gfx->vg, nvgRGBA(c.r, c.g, c.b, c.a));
	nvgStrokeWidth(gfx->vg, 2.0f);
	nvgStroke(gfx->vg);
}

void draw_obj_bounds(struct graphic_ctx *gfx, const struct object_data *obj, enum theme theme)
{
	rect global_bounds = rect_transl(obj->bounds, obj->transl);
	draw_bounds(gfx, global_bounds, COLORS_OUTLINE[theme]);
}

static inline vec2 get_char_size(struct graphic_ctx *gfx, char c)
{
	float ascender, descender;
	float advance;

	nvgTextMetrics(gfx->vg, &ascender, &descender, NULL);
	advance = nvgTextBounds(gfx->vg, 0, 0, &c, &c + 1, NULL);

	return (vec2) { advance, ascender - descender };
}

static float get_next_tab_stop(float tab_width, float x)
{
	return (floorf(x / tab_width) + 1.0f) * tab_width;
}

void draw_text(struct graphic_ctx *gfx, const struct text_obj *t, enum theme theme)
{
	float line_height, tab_width;

	float x, y;
	struct text_buf_seg seg = {0};

	text_obj_set_nvg_ctx(t, gfx->vg, &line_height, &tab_width);

	nvgSave(gfx->vg);
	nvgFillColor(gfx->vg, color_to_NVGcolor(t->colors[theme]));
	nvgTranslate(gfx->vg, t->obj.transl.x, t->obj.transl.y);
		x = 0;
		y = line_height/2;
		while (text_obj_next_seg(t, &seg)) {
			if (seg.len) {
				x = nvgText(gfx->vg, x, y, seg.str, seg.str + seg.len);
			}

			switch(seg.delim) {
			case '\n':
				y += line_height;
				x = 0;
				break;
			case '\t':
				x = get_next_tab_stop(tab_width, x);
				break;
			default: break;
			}
		}
	nvgRestore(gfx->vg);
}

struct text_draw_seg {
	struct text_buf_seg base;

	bool ignore_visual;
	int visual_start, visual_end;

	int idx;
	size_t len;
	const char *str;

	bool is_visual;
	bool is_gap_delim;
	char delim;

};

static bool text_draw_next_seg(const struct text_obj *t, struct text_draw_seg *seg)
{
	bool overlaps;

	if (seg->idx + seg->len < seg->base.idx + seg->base.len) {
		seg->idx += seg->len;
		seg->str += seg->len;
		seg->len = seg->base.len - (seg->idx - seg->base.idx);
	} else {
		if (!text_obj_next_seg(t, &seg->base)) return false;

		seg->idx = seg->base.idx;
		seg->len = seg->base.len;
		seg->str = seg->base.str;
	}

	seg->delim = seg->base.delim;
	seg->is_gap_delim = seg->base.is_gap_delim;
	seg->is_visual = false;

	if (seg->ignore_visual) return true;

	overlaps = seg->idx < seg->visual_end
		   && seg->idx + seg->len > (size_t)seg->visual_start;
	if (!overlaps) return true;

	if (seg->idx < seg->visual_start) {
		seg->len = seg->visual_start - seg->idx;

		seg->delim = '\0';
		seg->is_gap_delim = false;
	} else if (seg->idx + seg->len <= (size_t)seg->visual_end) {
		seg->is_visual = true;
	} else {
		seg->len = seg->visual_end - seg->idx;

		seg->delim = '\0';
		seg->is_gap_delim = false;
		seg->is_visual = true;
	}
	return true;
}

void draw_text_caret(struct graphic_ctx *gfx, vec2 pos, char c, enum theme theme)
{
	vec2 size = get_char_size(gfx, c);

	if (size.x <= 0.01f) {
		get_char_size(gfx, ' ');
	}

	nvgFillColor(gfx->vg, color_to_NVGcolor(COLORS_CONTRAST[theme]));
	nvgBeginPath(gfx->vg);
	nvgRect(gfx->vg, pos.x, pos.y - size.y/2, size.x, size.y);
	nvgFill(gfx->vg);

	nvgFillColor(gfx->vg, color_to_NVGcolor(COLORS_BACKGROUND[theme]));
	nvgText(gfx->vg, pos.x, pos.y, &c, &c + 1);
}

void draw_active_text(struct graphic_ctx *gfx, const struct text_obj *t,
                      bool ignore_visual, int visual_start, int visual_end, enum theme theme)
{
	float line_height, tab_width;
	float x, y, advance;
	struct text_draw_seg seg = {
		.ignore_visual = ignore_visual,
		.visual_start = visual_start,
		.visual_end = visual_end,
	};
	color semitransparent = COLORS_CONTRAST[theme];
	semitransparent.a = 0.6 * 255;

	float select_height;
	vec2 caret_pos = {0};
	char caret = 0;

	text_obj_set_nvg_ctx(t, gfx->vg, &line_height, &tab_width);
	select_height = get_char_size(gfx, ' ').y; /* it is what it is */

	nvgSave(gfx->vg);
	nvgTranslate(gfx->vg, t->obj.transl.x, t->obj.transl.y);
		x = 0;
		y = line_height/2;
		while (text_draw_next_seg(t, &seg)) {
			if (seg.len) {
				if (seg.is_visual) {
					advance = nvgTextBounds(gfx->vg, x, y, seg.str, seg.str + seg.len, NULL);

					nvgBeginPath(gfx->vg);
					nvgFillColor(gfx->vg, color_to_NVGcolor(semitransparent));
					nvgRect(gfx->vg, x, y - select_height/2, advance, select_height);
					nvgFill(gfx->vg);

					nvgFillColor(gfx->vg, color_to_NVGcolor(COLORS_BACKGROUND[theme]));
				} else {
					nvgFillColor(gfx->vg, color_to_NVGcolor(t->colors[theme]));
				}
				x = nvgText(gfx->vg, x, y, seg.str, seg.str + seg.len);
			}

			if (seg.is_gap_delim) {
				caret_pos.x = x;
				caret_pos.y = y;
				caret = seg.delim;
			}

			switch(seg.delim) {
			case '\n':
				y += line_height;
				x = 0;
				break;
			case '\t':
				x = get_next_tab_stop(tab_width, x);
				break;
			default: break;
			}
		}
		draw_text_caret(gfx, caret_pos, caret, theme);
	nvgRestore(gfx->vg);
}

static void text_obj_update_bounds(struct text_obj *t, NVGcontext *ctx)
{
	float line_height, tab_width;

	struct text_buf_seg seg = {0};
	float x, y, max_w;

	text_obj_set_nvg_ctx(t, ctx, &line_height, &tab_width);

	x = max_w = 0.0f;
	y = line_height;
	while (text_obj_next_seg(t, &seg)) {
		if (seg.len) {
			x += nvgTextBounds(ctx, x, y, seg.str, seg.str + seg.len, NULL);
		}

		switch(seg.delim) {
		case '\n':
			if (x > max_w) max_w = x;
			y += line_height;
			x = 0;
			break;
		case '\t':
			x = get_next_tab_stop(tab_width, x);
			break;
		default: break;
		}
		if (x > max_w) max_w = x;
	}

	t->obj.bounds = (rect) {
		.x0 = 0,     .y0 = 0,
		.x1 = max_w, .y1 = y,
	};
	t->bounds_dirty = 0;
}


void draw_text_store(struct graphic_ctx *gfx, const struct text_store *store,
		     const struct mode_text_ctx *ctx, enum theme theme)
{
	size_t i;
	int start, end;
	bool ignore_visual;
	struct text_obj *t;

	for (i = 0; i < store->text_da->count; i++) {
		t = store->text_da->elems + i;
		if (t->obj.deleted) continue;

		if (i == (size_t)ctx->active_text_id) {
			ignore_visual = ctx->mode != MODE_TEXT_VISUAL;
			if (!ignore_visual) {
				text_obj_anchor_to_range(t, ctx->visual_anchor, ctx->visual_type, &start, &end);
			}
			draw_active_text(gfx, t, ignore_visual, start, end, theme);
		} else {
			draw_text(gfx, t, theme);
		}
	}
}

void draw_selected_bounds(struct graphic_ctx *gfx,
                          const struct canvas *canvas,
                          const struct da_object_handle *selects,
                          enum theme theme)
{
	struct object_data *obj;
	size_t i;

	for (i = 0; i < selects->count; i++) { 
		obj = canvas_object_get(canvas, selects->elems[i]);
		draw_obj_bounds(gfx, obj, theme);
	}
}

void draw_rect(struct graphic_ctx *gfx, rect r)
{
	nvgBeginPath(gfx->vg);
		nvgRect(gfx->vg, r.x0, r.y0, r.x1-r.x0, r.y1-r.y0);
	nvgStrokeColor(gfx->vg, nvgRGBA(0, 255, 0, 255));
	nvgStrokeWidth(gfx->vg, 2.0f);
	nvgStroke(gfx->vg);
}

void draw_stroke_store(struct graphic_ctx *gfx, struct stroke_store *store, enum theme theme)
{
	size_t i, j;
	struct stroke_desc *s;
	pfh_vec2 *s_vertices;
	pfh_vec2 p0, p1;

	for (i = 0; i < store->desc_da->count; i++) {
		s = store->desc_da->elems + i;
		if (s->obj.deleted)
			continue;
		if (s->vertex_count < 3) /* shouldn't happen, a dot is 13 segs */
			continue;

		s_vertices = store->pfh_vertex_buf.elems + s->vertex_idx;

		nvgSave(gfx->vg);
		nvgTranslate(gfx->vg, s->obj.transl.x, s->obj.transl.y);
			nvgBeginPath(gfx->vg);
			nvgFillColor(gfx->vg, color_to_NVGcolor(s->colors[theme]));

			p0 = s_vertices[s->vertex_count-1];
			p1 = s_vertices[0];
			nvgMoveTo(gfx->vg, (p0.x + p1.x) / 2, (p0.y + p1.y) / 2);

			for (j = 0; j < s->vertex_count; j++) {
				p0 = s_vertices[j];
				p1 = (j+1) == s->vertex_count
					? s_vertices[0]
					: s_vertices[j + 1];
				nvgQuadTo(gfx->vg, p0.x, p0.y, (p0.x + p1.x) / 2, (p0.y + p1.y) / 2);
			}
			nvgFill(gfx->vg);
		nvgRestore(gfx->vg);
	}
}
/*
void draw_selection(struct da_object_handle *objs)
{
	tmp = stroke_store_nearest(store, gfx->mouse.world);
	if (tmp == -1)
		return;
	draw_rect(gfx, store->desc_da->elems[tmp].obj.bounds);
}
*/

void draw_status_line(struct graphic_ctx *gfx, const struct status_line *status, enum theme theme)
{
	const float FONT_SIZE = 26.0;
	const vec2 coord = { 0 + FONT_SIZE, gfx->screen_height - FONT_SIZE };

	if (!status->len)
		return;

	nvgFontSize(gfx->vg, FONT_SIZE);
	nvgFontFaceId(gfx->vg, gfx->font_handle);
	nvgFillColor(gfx->vg, color_to_NVGcolor(COLORS_CONTRAST[theme]));
	nvgTextAlign(gfx->vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	nvgText(gfx->vg, coord.x, coord.y, status->buf, status->buf + status->len);
}


/* ==============================
 * SOKOL APP
 * ==============================
 */

void init(void) 
{
	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct pen *pen = &g_drawit.pen;

	stm_setup();

	g_drawit.canvas = canvas_create_empty();
	g_drawit.hist.canvas = &g_drawit.canvas;
	g_drawit.copy_buffer = canvas_create_empty();

	da_object_handle_create(&g_drawit.selection_da, DA_INITIAL_CAPACITY);
	
	da_char_create(&g_drawit.mode_text.default_reg, DA_INITIAL_CAPACITY);

	pen->colors_primary = COLORS_YELLOW;
	pen->colors_secondary = COLORS_RED;
	pen->active_colors = &pen->colors_primary;

	gfx->screen_width = sapp_width();
	gfx->screen_height = sapp_height();
	gladLoaderLoadGL();
	gfx->vg = nvgCreateGL3(NVG_ANTIALIAS | NVG_STENCIL_STROKES);

	gfx->font_handle = nvgCreateFontMem(gfx->vg,
	                                    "Inconsolata-Regular-Sub",
	                                    (u8 *)inconsolata_ttf,
	                                    inconsolata_ttf_len, 0);

	mode_exit();

#ifdef _WIN32
	HWND hwnd = (HWND)sapp_win32_get_hwnd();
	ShowWindow(hwnd, SW_MAXIMIZE);
#endif
}

void cleanup(void)
{
	gladLoaderUnloadGL();
	nvgDeleteGL3(g_drawit.gfx.vg);
}

void event_pen(const sapp_event *e)
{
	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct pen *pen = &g_drawit.pen;
	static u64 last_move = 0;
	double delta, vel;

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_MOVE:
		gfx->mouse.screen.x = e->mouse_x;
		gfx->mouse.screen.y = e->mouse_y;
		gfx->mouse.world = screen_to_world(gfx, gfx->mouse.screen);
		/* fall through */
	case SAPP_EVENTTYPE_MOUSE_DOWN:
	case SAPP_EVENTTYPE_MOUSE_UP:
		delta = stm_sec(stm_laptime(&last_move));

		pen->curr_pt.coord = gfx->mouse.world;
		vel = ( sqrtf(vec2_dist2(pen->curr_pt.coord, pen->last_pt.coord)) / delta );

		pen->curr_pt.pressure = 1 - min(vel / (VELOCITY_MAX_IN * gfx->screen_dpi_scale), 1);
		pen->curr_pt.pressure = pen->last_pt.pressure * .75 + pen->curr_pt.pressure * .25;
		/* ^ blend */

		pen->last_pt = pen->curr_pt;
		break;
	default: break;
	}
}

void event(const sapp_event *e)
{
	struct graphic_ctx *gfx = &g_drawit.gfx;

	switch (e->type) {
	case SAPP_EVENTTYPE_MOUSE_ENTER:
		gfx->mouse.is_outside_frame = false;
		break;
	case SAPP_EVENTTYPE_MOUSE_LEAVE:
		gfx->mouse.is_outside_frame = true;
		break;
	case SAPP_EVENTTYPE_RESIZED:
		gfx->screen_width = sapp_width();
		gfx->screen_height = sapp_height();
		break;
	default: break;
	}

	event_pen(e);

	switch (g_drawit.mode) {
	case MODE_NORMAL:
		mode_normal_event(e);
		break;
	case MODE_SELECT:
		mode_select_event(e);
		break;
	case MODE_DRAW:
		mode_draw_event(e);
		break;
	case MODE_COMMAND:
		mode_command_event(e);
		break;
	case MODE_TEXT:
		mode_text_event(e);
		break;
	case MODE_DRAG:
		mode_drag_event(e);
		break;
	default: break;
	}
}

void frame(void) 
{
	struct mode_text_ctx *mode_text_ctx = &g_drawit.mode_text;
	struct graphic_ctx *gfx = &g_drawit.gfx;
	struct pen *pen = &g_drawit.pen;
	struct camera *cam = &gfx->cam;
	struct mouse *mouse = &gfx->mouse;
	struct canvas *canvas = &g_drawit.canvas;

	color c;
	gfx->screen_dpi_scale = sapp_dpi_scale();

	glViewport(0, 0, gfx->screen_width, gfx->screen_height);
	glClearColor(COLORS_BACKGROUND[g_drawit.theme].r/255.0f,
	             COLORS_BACKGROUND[g_drawit.theme].g/255.0f,
	             COLORS_BACKGROUND[g_drawit.theme].b/255.0f,
	             COLORS_BACKGROUND[g_drawit.theme].a/255.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	nvgBeginFrame(gfx->vg,
	              gfx->screen_width/gfx->screen_dpi_scale, gfx->screen_height/gfx->screen_dpi_scale,
	              gfx->screen_dpi_scale);
		nvgSave(gfx->vg);
			nvgTranslate(gfx->vg, gfx->screen_width/2, gfx->screen_height/2);
			nvgScale(gfx->vg, cam->zoom, cam->zoom);
			nvgTranslate(gfx->vg, -cam->pos.x, -cam->pos.y);

			draw_stroke_store(gfx, &canvas->stroke_store, g_drawit.theme);
			draw_text_store(gfx, &canvas->text_store, mode_text_ctx, g_drawit.theme);
			if (!g_drawit.hide_selection_outline)
				draw_selected_bounds(gfx, canvas, g_drawit.selection_da, g_drawit.theme);
			if (g_drawit.select_state == SELECT_MULTI_ONGOING)
				draw_bounds(gfx, g_drawit.select_rect, COLORS_SELECT[g_drawit.theme]);

		nvgRestore(gfx->vg);

		if (!gfx->mouse.hide && !gfx->mouse.is_outside_frame) {
			nvgBeginPath(gfx->vg);
				nvgCircle(gfx->vg,
				          roundf(mouse->screen.x),
				          round(mouse->screen.y),
				          cam->zoom*STROKE_OPTS.size/1.5);
			c = (*pen->active_colors)[g_drawit.theme];
			c.a /= 1.5;
			nvgFillColor(gfx->vg, color_to_NVGcolor(c));
			nvgFill(gfx->vg);
		}
		draw_status_line(gfx, &g_drawit.status_line, g_drawit.theme);
	nvgEndFrame(gfx->vg);
}

sapp_desc sokol_main(int argc, char* argv[]) {
	(void)argc;
	(void)argv;

	return (sapp_desc){
		.init_cb          = init,
		.frame_cb         = frame,
		.event_cb         = event,
		.cleanup_cb       = cleanup,
		.window_title     = "Drawit",
		.enable_clipboard = true,
		.clipboard_size = 16384,
		.icon = {
			.sokol_default = false,
			.images = {{
				.width  = 32,
				.height = 32,
				.pixels = SAPP_RANGE(APP_ICON_32x32),
			}}
		},
		.swap_interval    = 1,
	};
}

