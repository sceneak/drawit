#include <perfect-freehand/pfh.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <float.h>
#include "types.h"

#define CANVAS_HIST_MAX 256
#define STROKE_BOUNDS_MARGIN 5

struct object_data {
	int    group_id;
	vec2   transl;
	rect   bounds;
	bool   deleted;
/* deleted elements are skipped during 'detection' (e.g. _hit
 * or _get_group) but may still be copied over */
};

enum object_kind {
	OBJECT_KIND_NONE,
	OBJECT_KIND_GROUP,
	OBJECT_KIND_STROKE,
	OBJECT_KIND_TEXT,
};

struct object_handle {
	enum object_kind kind;
	int              id;
	/* int           gen; */
};

#define T struct object_handle
#define NAME da_object_handle
#include "da.t.h"

struct group {
	struct object_data       obj;
	struct object_handle    *members;
	size_t                   member_count;
};

#define T struct group
#define NAME da_group
#include "da.t.h"

struct group_store {
	struct da_group *group_da;
	size_t           group_max_count;
};

struct stroke_desc {
	struct object_data obj;

	size_t        input_idx,
	              input_count;
	size_t        vertex_idx,
	              vertex_count;
	const color  *colors;
};

#define T struct stroke_desc
#define NAME da_stroke_desc
#include "da.t.h"

struct pen_pt {
	vec2 coord;
	float pressure;
};

#define T struct pen_pt
#define NAME da_pen_pt
#include "da.t.h"

struct stroke_store {
	struct da_pen_pt      *input_da;
	pfh_vec2_buf           pfh_vertex_buf;
	struct da_stroke_desc *desc_da;
	size_t                 desc_max_count;
};

struct text_obj {
	struct object_data obj;

	int                 font_handle;
	float               font_size;
	const color        *colors;
	struct gapbuf      *buf;
	struct gapbuf_caret caret;
	int                 caret_maxcol;
	char                bounds_dirty;
};

struct text_buf_seg {
	const char *str;
	int         idx, next_idx;
	size_t      len;

	char        delim;
	bool        is_gap_delim;
	bool        after_gap;
};

#define T struct text_obj
#define NAME da_text_obj
#include "da.t.h"

struct text_store {
	struct da_text_obj *text_da;
	size_t text_max_count;
};

struct canvas {
	struct stroke_store stroke_store;
	struct text_store   text_store;
	struct group_store  group_store;
};

struct canvas_checkpoint {
	size_t text_count,
	       stroke_count,
	       group_count;
};

enum canvas_cmd_kind {
	CANVAS_CMD_NONE,
	CANVAS_CMD_COPY_DST,
	CANVAS_CMD_OBJECT_DELETE,
	CANVAS_CMD_OBJECT_DRAG,
	CANVAS_CMD_OBJECT_GROUP,
	CANVAS_CMD_GROUP_DELETE,

	CANVAS_CMD_STROKE_CREATE,
	CANVAS_CMD_TEXT_CREATE,
};

struct canvas_cmd {
	enum canvas_cmd_kind kind;
	union ctx {
		struct { 
			struct canvas_checkpoint chkpt_before,
			                         chkpt_after;
		} copy_dst;
		struct object_handle obj;
		struct {
			struct object_handle *hndls;
			size_t count;
		} objs;
		struct {
			struct object_handle *hndls;
			size_t count;
			/* flt driftnya tb, daripada track start-end for each obj */
			vec2 delta;
		} drag;
	} v;
};

struct canvas_hist {
	struct canvas *canvas;

	long before_first;
	long last;
	long cursor;
	struct canvas_cmd cmds[CANVAS_HIST_MAX];
};

/* GLOBALS */
static const pfh_stroke_opts STROKE_OPTS = {
	.size = 16,
	.thinning = .55,
	.streamline = .45,
	.smoothing = .55,
	.easing = NULL,
	.simulate_pressure = false,
	.is_complete = false,
	.start = { .cap = true, .taper = PFH_TAPER_NONE, .easing = NULL, },
	.end = { .cap = true, .taper = PFH_TAPER_NONE, .easing = NULL, },
	.last = false,
};
static const struct object_data OBJ_DEFAULT = {
	.group_id = -1,
	.bounds = {
		.x0 = INFINITY,
		.y0 = INFINITY,
		.x1 = -INFINITY,
		.y1 = -INFINITY
	}
};
static const struct object_handle HANDLE_DEFAULT = { .id = -1, .kind = OBJECT_KIND_NONE };
static const char H_SPACES[] = " \t\r";
static const char SPACES[] = " \n\t\r";
static const char PUNCTS[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~";
static const char KEYWORDS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234567890_";


static struct canvas canvas_create_empty()
{
	struct stroke_store stroke_store = { 0 };
	struct text_store text_store = { 0 };
	struct group_store group_store = { 0 };

	da_stroke_desc_create(&stroke_store.desc_da, DA_INITIAL_CAPACITY);
	da_pen_pt_create(&stroke_store.input_da, DA_INITIAL_CAPACITY);

	da_text_obj_create(&text_store.text_da, DA_INITIAL_CAPACITY);

	da_group_create(&group_store.group_da, DA_INITIAL_CAPACITY);

	pfh_vec2_buf_init(&stroke_store.pfh_vertex_buf, DA_INITIAL_CAPACITY);

	return (struct canvas) { stroke_store, text_store, group_store };
}

static struct canvas_checkpoint canvas_checkpoint_make(const struct canvas *canvas)
{
	struct canvas_checkpoint chk;
	chk.stroke_count = canvas->stroke_store.desc_da->count;
	chk.text_count = canvas->text_store.text_da->count;
	chk.group_count = canvas->group_store.group_da->count;
	return chk;
}

static struct canvas_checkpoint canvas_checkpoint_make_blank()
{
	return (struct canvas_checkpoint) {0};
}

/* CANVAS: STROKES */
static void stroke_store_begin(struct stroke_store *store, const color *colors)
{
	da_stroke_desc_append(&store->desc_da, (struct stroke_desc) { 
		.obj          = OBJ_DEFAULT,
		.input_idx    = store->input_da->count, 
		.input_count  = 0,
		.vertex_idx   = store->pfh_vertex_buf.count, 
		.vertex_count = 0,
		.colors       = colors,
	});
	store->desc_max_count = store->desc_da->count;
}

static void stroke_store_render_last(struct stroke_store *store)
{
	struct stroke_desc *s = DA_LAST(store->desc_da);

	store->pfh_vertex_buf.count = s->vertex_idx;
	pfh_get_stroke(
		&store->pfh_vertex_buf,
		(pfh_point*)store->input_da->elems + s->input_idx,
		s->input_count,
		&STROKE_OPTS
	);
	s->vertex_count = store->pfh_vertex_buf.count - s->vertex_idx;
}

static void stroke_store_append_point(struct stroke_store *store, struct pen_pt pt)
{
	struct stroke_desc *s = DA_LAST(store->desc_da);
	const vec2 PT_EXTENTS = vec2_all(STROKE_OPTS.size/2 + STROKE_BOUNDS_MARGIN);

	da_pen_pt_append(&store->input_da, pt);
	s->input_count++;
	s->obj.bounds = rect_fit_rect(s->obj.bounds, rect_create(pt.coord, PT_EXTENTS));

	stroke_store_render_last(store);
}
/*
static void stroke_store_append_points(struct stroke_store *store,
                                       const struct pen_pt pts[], int count)
{
	const vec2 PT_EXTENTS = vec2_all(STROKE_OPTS.size/2 + STROKE_BOUNDS_MARGIN);

	struct stroke_desc *s = DA_LAST(store->desc_da);
	int i;

	da_pen_pt_append_n(&store->input_da, pts, count);
	s->input_count += count;
	for (i = 0; i < count; i++) {
		s->obj.bounds = rect_fit_rect(s->obj.bounds, rect_create(pts[i].coord, PT_EXTENTS));
	}

	stroke_store_render_last(store);
}
*/

static struct object_handle stroke_store_copy_elem(struct stroke_store *dst,
                                                   const struct stroke_store *src, int id)
{
		const struct stroke_desc *s = src->desc_da->elems + id;
		struct stroke_desc copy = *s;

		copy.obj.group_id = -1;
		copy.input_idx    = dst->input_da->count;
		copy.vertex_idx   = dst->pfh_vertex_buf.count;

		da_pen_pt_append_n(&dst->input_da,
		                   src->input_da->elems + s->input_idx,
		                   s->input_count);
		pfh_vec2_buf_push_n(&dst->pfh_vertex_buf,
		                    src->pfh_vertex_buf.elems + s->vertex_idx,
		                    s->vertex_count);
		da_stroke_desc_append(&dst->desc_da, copy);
		dst->desc_max_count = dst->desc_da->count;
		return (struct object_handle){ .kind = OBJECT_KIND_STROKE,
		                               .id   = dst->desc_da->count-1 };
}

static void stroke_store_get_group(const struct stroke_store *store, int group_id, struct da_object_handle **hndl_da)
{
	size_t i;
	for (i = 0; i < store->desc_da->count; i++) {
		if (store->desc_da->elems[i].obj.deleted) continue;
		if (store->desc_da->elems[i].obj.group_id != group_id) continue;

		da_object_handle_append(hndl_da, (struct object_handle) { .id   = i,
		                                                  .kind = OBJECT_KIND_STROKE } );
	}
}

static void stroke_store_delete_by(struct stroke_store *store, int amount)
{
	struct stroke_desc *s = store->desc_da->elems + store->desc_da->count - amount;
	assert((size_t)amount <= store->desc_da->count);

	store->input_da->count = s->input_idx;
	store->pfh_vertex_buf.count = s->vertex_idx;
	store->desc_da->count -= amount;
}

static void stroke_store_restore_by(struct stroke_store *store, int amount)
{
	struct stroke_desc *s;

	assert(store->desc_da->count + amount <= store->desc_max_count);

	store->desc_da->count += amount;
	s = DA_LAST(store->desc_da);

	store->input_da->count = s->input_idx + s->input_count;
	store->pfh_vertex_buf.count = s->vertex_idx + s->vertex_count;
}

static float stroke_store_dist(const struct stroke_store *store, int id, vec2 v)
{
	const struct stroke_desc *s = store->desc_da->elems + id;
	const struct pen_pt *s_inputs = store->input_da->elems + s->input_idx;
	float nearest_dist2 = FLT_MAX;
	float dist2;

	vec2 global_coords;
	size_t i;

	for (i = 0; i < s->input_count; i++) {
		global_coords = vec2_add(s_inputs[i].coord, s->obj.transl);
		dist2 = vec2_dist2(v, global_coords);
		if (dist2 < nearest_dist2)
			nearest_dist2 = dist2;
	}
	return nearest_dist2;
}

static struct object_handle stroke_store_hit_nearest(const struct stroke_store *store,
                                                     vec2 v, float *dist2_out,
                                                     int group_id)
{
	struct stroke_desc *desc;
	rect global_bounds;

	long nearest_stroke_idx = -1;
	float nearest_dist2 = FLT_MAX;
	float dist2;
	size_t i;

	for (i = 0; i < store->desc_da->count; i++) {
		desc = store->desc_da->elems + i;
		if (desc->obj.deleted) continue;
		if (desc->obj.group_id != group_id) continue;

		global_bounds = rect_transl(desc->obj.bounds, desc->obj.transl);
		if (!rect_contains(global_bounds, v))
			continue;

		dist2 = stroke_store_dist(store, i, v);
		if (dist2 >= nearest_dist2)
			continue;

		nearest_dist2 = dist2;
		nearest_stroke_idx = i;
	}
	if (dist2_out) *dist2_out = nearest_dist2;

	if (nearest_stroke_idx == -1) return HANDLE_DEFAULT;
	return (struct object_handle) { .id = nearest_stroke_idx, .kind = OBJECT_KIND_STROKE };
}

static void stroke_store_hit_rect(const struct stroke_store *store,
                                  struct da_object_handle **hndls,
                                  rect r, int group_id)
{
	struct stroke_desc *desc;
	rect global_bounds;
	size_t i;

	for (i = 0; i < store->desc_da->count; i++) {
		desc = store->desc_da->elems + i;
		if (desc->obj.deleted) continue;
		if (desc->obj.group_id != group_id) continue;

		global_bounds = rect_transl(desc->obj.bounds, desc->obj.transl);
		if (!rect_overlaps(global_bounds, r)) continue;

		da_object_handle_append(hndls, (struct object_handle) { .id = i,
		                                                        .kind = OBJECT_KIND_STROKE });
	}
}

/* CANVAS: TEXT */
static struct text_obj text_obj_create(const color *colors, int font_handle,
                                       float font_size, vec2 transl)
{
	struct text_obj txt = {
		.obj         = OBJ_DEFAULT,
		.font_handle = font_handle,
		.font_size   = font_size,
		.colors      = colors,
		.buf         = gapbuf_create(GAPBUF_INITIAL_ALLOC),
	};

	txt.obj.transl = transl;
	return txt;
}

/* Stops at either seg delims or gap_start. On gap_start delim is the first chr
 * after gap and won't be skipped on the next call for easier cursor rendering.
 * Seg delims get skipped. */
static bool text_obj_next_seg(const struct text_obj *txt, struct text_buf_seg *seg)
{
	static const char SEG_DELIMS[] = "\n\t";
	int start_idx, delim_idx;

	int len = gapbuf_len(txt->buf);
	bool should_skip = true;

	start_idx = seg->next_idx;

	if (start_idx < len) {
		delim_idx = gapbuf_next(txt->buf, min(start_idx, len-1), SEG_DELIMS, ARRAY_SIZE(SEG_DELIMS)-1);
		if (delim_idx < 0) delim_idx = len;
	} else {
		if (seg->after_gap) return false;
		delim_idx = len;
	}

	seg->is_gap_delim = false;
	if (!seg->after_gap && (size_t)delim_idx >= txt->buf->gap_start) {
		should_skip = (size_t)delim_idx == txt->buf->gap_start;

		delim_idx = txt->buf->gap_start;
		seg->is_gap_delim = true;
		seg->after_gap = true;
	}

	seg->str      = txt->buf->data + gapbuf_to_actual(txt->buf, start_idx);
	seg->len      = delim_idx - start_idx;
	seg->delim    = delim_idx >= len ? 0 : gapbuf_at(txt->buf, delim_idx);
	seg->idx      = start_idx;
	seg->next_idx = delim_idx + (should_skip ? 1 : 0);
	return true;
}

static void text_obj_gapbuf_modified(struct text_obj *txt)
{
	txt->caret = gapbuf_get_caret(txt->buf);
}

static int gapbuf_line_start(const struct gapbuf *buf, int idx)
{
	if (idx < 1) return 0;
	return gapbuf_prevc(buf, idx-1, '\n') + 1;
}

static int gapbuf_line_end(const struct gapbuf *buf, int idx) /* open ended */
{
	int next = gapbuf_nextc(buf, idx, '\n');
	return next >= 0 ? next : gapbuf_len(buf);
}

static const char *get_class_charset(char c)
{
	if (c == '\n') {
		return SPACES;
	}
	else if (memchr(KEYWORDS, c, ARRAY_SIZE(KEYWORDS)-1)) {
		return KEYWORDS;
	}
	else if (memchr(PUNCTS, c, ARRAY_SIZE(PUNCTS)-1)) {
		return PUNCTS;
	}
	else if (memchr(PUNCTS, c, ARRAY_SIZE(H_SPACES)-1)) {
		return H_SPACES;
	}
	return NULL;
}

static int gapbuf_skip_space_fw(const struct gapbuf *buf, int idx)
{
	int len = gapbuf_len(buf);

	idx = gapbuf_incr_while(buf, idx, H_SPACES, ARRAY_SIZE(H_SPACES) - 1);

	while (idx < len && gapbuf_at(buf, idx) == '\n') {
		idx++;
		if (idx >= len) return len;

		/* consecutive \n == empty line */
		if (gapbuf_at(buf, idx) == '\n') break;

		idx = gapbuf_incr_while(buf, idx, H_SPACES, ARRAY_SIZE(H_SPACES) - 1);
	}
	return idx;
}

static int gapbuf_next_class_start(const struct gapbuf *buf, int idx)
{
	char c;
	int len = gapbuf_len(buf);

	if (!len) return 0;
	if (idx >= len) return idx;

	c = gapbuf_at(buf, idx);

	if (memchr(KEYWORDS, c, ARRAY_SIZE(KEYWORDS)-1)) {
		idx = gapbuf_incr_while(buf, idx, KEYWORDS, ARRAY_SIZE(KEYWORDS)-1);
	}
	else if (memchr(PUNCTS, c, ARRAY_SIZE(PUNCTS)-1)) {
		idx = gapbuf_incr_while(buf, idx, PUNCTS, ARRAY_SIZE(PUNCTS)-1);
	}
	else if (c == '\n') { /* do nothing */ }
	else {
		idx++;
	}
	if (idx >= len) return len;

	return gapbuf_skip_space_fw(buf, idx);
}

static int gapbuf_next_word_start(const struct gapbuf *buf, int idx)
{
	int len = gapbuf_len(buf);

	if (!len) return 0;
	if (idx >= len) return idx;

	idx = gapbuf_next(buf, idx, SPACES, ARRAY_SIZE(SPACES)-1);
	if (idx < 0) return len;

	return gapbuf_skip_space_fw(buf, idx);
}

static int gapbuf_next_class_end(const struct gapbuf *buf, int idx)
{
	char c;
	int len = gapbuf_len(buf);

	if (!len) return 0;
	if (++idx >= len) return len;

	idx = gapbuf_incr_while(buf, idx, SPACES, ARRAY_SIZE(SPACES) - 1);
	if (idx >= len) return len;

	c = gapbuf_at(buf, idx);
	if (memchr(KEYWORDS, c, ARRAY_SIZE(KEYWORDS)-1)) {
		idx = gapbuf_incr_while(buf, idx, KEYWORDS, ARRAY_SIZE(KEYWORDS)-1);
	}
	else if (memchr(PUNCTS, c, ARRAY_SIZE(PUNCTS)-1)) {
		idx = gapbuf_incr_while(buf, idx, PUNCTS, ARRAY_SIZE(PUNCTS)-1);
	}
	return idx;
}

static int gapbuf_next_word_end(const struct gapbuf *buf, int idx)
{
	int len = gapbuf_len(buf);

	if (!len) return 0;
	if (++idx >= len) return len;

	idx = gapbuf_incr_while(buf, idx, SPACES, ARRAY_SIZE(SPACES)-1);
	idx = gapbuf_next(buf, idx, SPACES, ARRAY_SIZE(SPACES)-1);
	if (idx < 0) return len;
	return idx;
}

static int gapbuf_skip_space_bw(const struct gapbuf *buf, int idx)
{
	idx = gapbuf_decr_while(buf, idx, H_SPACES, ARRAY_SIZE(H_SPACES) - 1);

	while (idx > 0 && gapbuf_at(buf, idx) == '\n') {
		idx--;
		if (gapbuf_at(buf, idx) == '\n') break;

		idx = gapbuf_decr_while(buf, idx, H_SPACES, ARRAY_SIZE(H_SPACES) - 1);
	}
	return idx;
}

static int gapbuf_prev_class_start(const struct gapbuf *buf, int idx)
{
	char c;

	idx = gapbuf_skip_space_bw(buf, idx);
	if (idx <= 0) return 0;

	c = gapbuf_at(buf, idx);
	if (memchr(KEYWORDS, c, ARRAY_SIZE(KEYWORDS)-1)) {
		idx = gapbuf_decr_while(buf, idx, KEYWORDS, ARRAY_SIZE(KEYWORDS)-1) + 1;
	}
	else if (memchr(PUNCTS, c, ARRAY_SIZE(PUNCTS)-1)) {
		idx = gapbuf_decr_while(buf, idx, PUNCTS, ARRAY_SIZE(PUNCTS)-1) + 1;
	}
	else if (c == '\n') {
		/* Needs to land on SECOND \n. */
		idx++;
	}
	else {
		idx--;
	}
	return idx;
}

static int gapbuf_prev_word_start(const struct gapbuf *buf, int idx)
{
	idx = gapbuf_skip_space_bw(buf, idx);
	if (idx <= 0) return 0;

	idx = gapbuf_prev(buf, idx, SPACES, ARRAY_SIZE(SPACES)-1) + 1;
	return idx; /* prev returns at least -1 */
}

static int gapbuf_class_start(const struct gapbuf *buf, int idx)
{
	const char *curr_class;
	int len = gapbuf_len(buf);
	
	if (!len || idx == 0) return 0;

	curr_class = get_class_charset(gapbuf_at(buf, idx));
	return gapbuf_decr_while(buf, idx, curr_class, strlen(curr_class)) + 1;
}

static int gapbuf_class_end(const struct gapbuf *buf, int idx)
{
	const char *curr_class;
	int len = gapbuf_len(buf);
	
	if (!len) return 0;

	curr_class = get_class_charset(gapbuf_at(buf, idx));
	return gapbuf_incr_while(buf, idx, curr_class, strlen(curr_class));
}

static void text_obj_set_cursor_no_override_max(struct text_obj *txt, int idx)
{
	gapbuf_open(txt->buf, idx);
	txt->caret = gapbuf_get_caret(txt->buf);
}

static void text_obj_set_cursor(struct text_obj *txt, int idx)
{
	text_obj_set_cursor_no_override_max(txt, idx);
	txt->caret_maxcol = txt->caret.col;
}

static int gapbuf_left(const struct gapbuf *buf)
{
	size_t line_start = (size_t)gapbuf_line_start(buf, buf->gap_start);
	if (buf->gap_start == line_start) return buf->gap_start;
	return buf->gap_start-1;
}

static int gapbuf_right(const struct gapbuf *buf)
{
	size_t line_end = (size_t)gapbuf_line_end(buf, buf->gap_start);
	if (buf->gap_start == line_end) return buf->gap_start;
	return buf->gap_start+1;
}

static int text_obj_up(const struct text_obj *txt)
{
	struct gapbuf *buf = txt->buf;
	size_t line_start, line_end;
	int idx;

	if (!buf->gap_start) return buf->gap_start;

	idx = gapbuf_prevc(buf, buf->gap_start-1, '\n');
	if (idx == -1) return buf->gap_start;

	line_start = (size_t)gapbuf_line_start(buf, idx);
	line_end = idx;
	if (line_end - line_start < (size_t)txt->caret_maxcol) {
		return line_end;
	} else {
		return line_start + txt->caret_maxcol;
	}
}

static int text_obj_down(const struct text_obj *txt)
{
	struct gapbuf *buf = txt->buf;
	size_t line_start, line_end;
	int idx;

	idx = gapbuf_nextc(buf, buf->gap_start, '\n');
	if (idx == -1) return buf->gap_start;

	line_start = idx+1;
	line_end = gapbuf_line_end(buf, line_start);
	if (line_end - line_start < (size_t)txt->caret_maxcol) {
		return line_end;
	} else {
		return line_start + txt->caret_maxcol;
	}
}

static void text_store__cleanup_last_deleted(struct text_store *store)
{
	size_t i;

	for (i = store->text_da->count; i < store->text_max_count; i++) {
		gapbuf_destroy(&store->text_da->elems[i].buf);
	}
}

static void text_store_append(struct text_store *store, const color *colors,
                                     int font_handle, float font_size, vec2 pos)
{
	text_store__cleanup_last_deleted(store);

	da_text_obj_append(&store->text_da, text_obj_create(colors, font_handle, font_size, pos));
	store->text_max_count = store->text_da->count;
}

static struct object_handle text_store_copy_elem(struct text_store *dst,
                                                 const struct text_store *src, int id)
{
	const struct text_obj *txt = src->text_da->elems + id;
	struct text_obj copy;

	if (txt->bounds_dirty) puts("something ain't right");
	copy = *txt;

	copy.obj.group_id = -1;
	copy.buf = gapbuf_copy(txt->buf);

	text_store__cleanup_last_deleted(dst);

	da_text_obj_append(&dst->text_da, copy);
	dst->text_max_count = dst->text_da->count;
	return (struct object_handle){ .kind = OBJECT_KIND_TEXT,
	                               .id   = dst->text_da->count-1 };
}

static void text_store_get_group(const struct text_store *store, int group_id, struct da_object_handle **hndl_da)
{
	size_t i;
	for (i = 0; i < store->text_da->count; i++) {
		if (store->text_da->elems[i].obj.deleted) continue;
		if (store->text_da->elems[i].obj.group_id != group_id) continue;

		da_object_handle_append(hndl_da, (struct object_handle) { .id   = i,
		                                                  .kind = OBJECT_KIND_TEXT } );
	}
}

static struct object_handle text_store_hit(const struct text_store *store,
                                           vec2 v, int group_id)
{
	struct text_obj *txt;
	rect global_bounds;
	size_t i;

	for (i = store->text_da->count; i --> 0;) {
		txt = store->text_da->elems + i;
		if (txt->obj.deleted) continue;
		if (txt->obj.group_id != group_id) continue;

		global_bounds = rect_transl(txt->obj.bounds, txt->obj.transl);
		if (!rect_contains(global_bounds, v)) continue;

		return (struct object_handle) { .id = i, .kind = OBJECT_KIND_TEXT };
	}
	return HANDLE_DEFAULT;
}

static void text_store_hit_rect(const struct text_store *store,
                                struct da_object_handle **hndl_da,
                                rect r, int group_id)
{
	struct text_obj *txt;
	rect global_bounds;
	size_t i;

	for (i = store->text_da->count; i --> 0;) {
		txt = store->text_da->elems + i;
		if (txt->obj.deleted) continue;
		if (txt->obj.group_id != group_id) continue;

		global_bounds = rect_transl(txt->obj.bounds, txt->obj.transl);
		if (!rect_overlaps(global_bounds, r)) continue;

		da_object_handle_append(hndl_da, (struct object_handle){ .id = i,
		                                                          .kind = OBJECT_KIND_TEXT });
	}
}

static void text_store_delete_by(const struct text_store *store, int amount)
{
	assert((size_t)amount <= store->text_da->count);
	store->text_da->count -= amount;
}

static void text_store_restore_by(const struct text_store *store, int amount)
{
	assert(store->text_da->count + amount <= store->text_max_count);
	store->text_da->count += amount;
}

/* CANVAS: GROUPS */
static int group_store_next_id(struct group_store *store)
{
	return store->group_da->count;
}

static void group_store_append_owned(struct group_store *store,
                                     struct object_handle *hndls,
                                     size_t count, rect bounds)
{
	struct group grp = {
		.obj          = OBJ_DEFAULT,
		.members      = hndls,
		.member_count = count
	};
	size_t i;

	grp.obj.bounds = bounds;

	for (i = store->group_da->count; i < store->group_max_count; i++) {
		free(store->group_da->elems[i].members);
	}
	da_group_append(&store->group_da, grp);
	store->group_max_count = store->group_da->count;
}

static void group_store_get_group(const struct group_store *store, int group_id, struct da_object_handle **hndl_da)
{
	size_t i;
	for (i = 0; i < store->group_da->count; i++) {
		if (store->group_da->elems[i].obj.deleted) continue;
		if (store->group_da->elems[i].obj.group_id != group_id) continue;

		da_object_handle_append(hndl_da, (struct object_handle) { .id   = i,
		                                                  .kind = OBJECT_KIND_GROUP } );
	}
}

static struct object_handle group_store_hit(const struct group_store *store,
                                            vec2 v, int group_id)
{
	struct group *grp;
	rect global_bounds;
	size_t i;

	for (i = store->group_da->count; i --> 0;) {
		grp = store->group_da->elems + i;
		if (grp->obj.deleted) continue;
		if (grp->obj.group_id != group_id) continue;

		global_bounds = rect_transl(grp->obj.bounds, grp->obj.transl);
		if (!rect_contains(global_bounds, v)) continue;

		return (struct object_handle) { .id = i, .kind = OBJECT_KIND_GROUP };
	}
	return HANDLE_DEFAULT;
}

static void group_store_hit_rect(const struct group_store *store,
                                 struct da_object_handle **hndl_da,
                                 rect r, int group_id)
{
	struct group *grp;
	rect global_bounds;
	size_t i;

	for (i = store->group_da->count; i --> 0;) {
		grp = store->group_da->elems + i;
		if (grp->obj.deleted) continue;
		if (grp->obj.group_id != group_id) continue;

		global_bounds = rect_transl(grp->obj.bounds, grp->obj.transl);
		if (!rect_overlaps(global_bounds, r)) continue;

		da_object_handle_append(hndl_da, (struct object_handle) { .id = i,
		                                                           .kind = OBJECT_KIND_GROUP });
	}
}

/* CANVAS: GENERAL OBJ FUNC */

/* Most of these directly access/modify store internals
 * instead of making store specific methods for them. */

static struct object_data *canvas_object_get(const struct canvas *canvas,
                                             struct object_handle hndl)
{
	switch (hndl.kind) {
	case OBJECT_KIND_STROKE: return &canvas->stroke_store.desc_da->elems[hndl.id].obj;
	case OBJECT_KIND_TEXT: return &canvas->text_store.text_da->elems[hndl.id].obj;
	case OBJECT_KIND_GROUP: return &canvas->group_store.group_da->elems[hndl.id].obj;
	default: return NULL;
	}
}

/* TODO: delegate to specific stores + use da_object_handles */
static int canvas_objects_created_after(const struct canvas *canvas, struct canvas_checkpoint chk,
                                        struct object_handle **out_handles, size_t *out_count)
{
	const struct da_stroke_desc *stroke_desc_da = canvas->stroke_store.desc_da;
	const struct da_text_obj *text_da = canvas->text_store.text_da;
	const struct da_group *group_da = canvas->group_store.group_da;

	int dstroke = stroke_desc_da->count - chk.stroke_count;
	int dtext = text_da->count - chk.text_count;
	int dgroup = group_da->count - chk.group_count;
	long total = dstroke + dtext + dgroup;

	int id;

	if (!dstroke && !dtext && !dgroup) return -1;
	if (dstroke < 0 || dtext < 0 || dgroup < 0) return -2;

	*out_handles = (struct object_handle *)malloc(total * sizeof(struct object_handle));
	assert(*out_handles);

	*out_count = 0;
	for (id = (int)chk.stroke_count; (size_t)id < stroke_desc_da->count; id++) {
		if (stroke_desc_da->elems[id].obj.deleted) continue;
		(*out_handles)[(*out_count)++] = (struct object_handle){ .kind = OBJECT_KIND_STROKE,
		                                                         .id = id };
	}
	for (id = (int)chk.text_count; (size_t)id < text_da->count; id++) {
		if (text_da->elems[id].obj.deleted) continue;
		(*out_handles)[(*out_count)++] = (struct object_handle){ .kind = OBJECT_KIND_TEXT,
		                                                         .id = id };
	}
	for (id = (int)chk.group_count; (size_t)id < group_da->count; id++) {
		if (group_da->elems[id].obj.deleted) continue;
		(*out_handles)[(*out_count)++] = (struct object_handle){ .kind = OBJECT_KIND_GROUP,
		                                                         .id = id };
	}
	
	return 0;
}

static void canvas_object__set_deleted(struct canvas *canvas,
                                       struct object_handle hndl, bool deleted)
{
	struct object_data *obj = canvas_object_get(canvas, hndl);
	struct group *group;
	size_t i;

	obj->deleted = deleted;

	if (hndl.kind != OBJECT_KIND_GROUP) return;

	group = canvas->group_store.group_da->elems + hndl.id;
	for (i = 0; i < group->member_count; i++) {
		canvas_object__set_deleted(canvas, group->members[i], deleted);
	}
}

/* non-root objects can't be deleted,
   selection wouldn't allow for this anyways */
static int canvas_object_set_deleted(struct canvas *canvas,
                                      struct object_handle hndl, bool deleted)
{
	struct object_data *obj = canvas_object_get(canvas, hndl);
	if (obj->group_id != -1) return -1;
	canvas_object__set_deleted(canvas, hndl, deleted);
	return 0;
}

static void canvas_object_transl(struct canvas *canvas, struct object_handle hndl, vec2 d)
{
	struct object_data *obj = canvas_object_get(canvas, hndl);
	struct group *group;
	size_t i;

	obj->transl = vec2_add(obj->transl, d);

	if (hndl.kind != OBJECT_KIND_GROUP) return;

	group = canvas->group_store.group_da->elems + hndl.id;
	for (i = 0; i < group->member_count; i++) {
		canvas_object_transl(canvas, group->members[i], d);
	}
}

static void canvas_objects_transl(struct canvas *canvas,
                                   struct object_handle *hndls, size_t count, vec2 d)
{
	size_t i;
	for (i = 0; i < count; i++) {
		canvas_object_transl(canvas, hndls[i], d);
	}
}

static struct object_handle canvas_object_hit(struct canvas *canvas, vec2 v)
{
	struct object_handle hndl;

	hndl = stroke_store_hit_nearest(&canvas->stroke_store, v, NULL, -1);
	if (hndl.kind == OBJECT_KIND_NONE) {
		hndl = text_store_hit(&canvas->text_store, v, -1);
	}
	if (hndl.kind == OBJECT_KIND_NONE) {
		hndl = group_store_hit(&canvas->group_store, v, -1);
	}
	return hndl;
}

static void canvas_object_hit_rect(struct canvas *canvas,
                                   struct da_object_handle **hndl_da, rect r)
{
	stroke_store_hit_rect(&canvas->stroke_store, hndl_da, r, -1);
	text_store_hit_rect(&canvas->text_store, hndl_da, r, -1);
	group_store_hit_rect(&canvas->group_store, hndl_da, r, -1);
}

/* CANVAS OBJ GROUPING */
static rect canvas_objects_global_bounds(struct canvas *canvas,
                                         struct object_handle *hndls, size_t count)
{
	struct object_data *obj;
	rect global_bounds;
	size_t i;

	obj = canvas_object_get(canvas, hndls[0]);
	global_bounds = rect_transl(obj->bounds, obj->transl);

	for (i = 1; i < count; i++) {
		obj = canvas_object_get(canvas, hndls[i]);
		global_bounds = rect_fit_rect(global_bounds,
		                              rect_transl(obj->bounds, obj->transl));
	}
	return global_bounds;
}

static void canvas_group__set_members_group(struct canvas *canvas, int group_id)
{
	struct group *grp;
	size_t i;

	grp = canvas->group_store.group_da->elems + group_id;
	for (i = 0; i < grp->member_count; i++) {
		canvas_object_get(canvas, grp->members[i])->group_id = group_id;
	}
}

static void canvas_group__unset_members_group(struct canvas *canvas, int group_id)
{
	struct group *grp;
	size_t i;

	grp = canvas->group_store.group_da->elems + group_id;
	for (i = 0; i < grp->member_count; i++) {
		canvas_object_get(canvas, grp->members[i])->group_id = -1;
	}
}

static int canvas_object_group_owned(struct canvas *canvas,
                                     struct object_handle *hndls, size_t count)
{
	rect bounds;
	int id;

	if (count < 2) return -1;

	bounds = canvas_objects_global_bounds(canvas, hndls, count);
	id = group_store_next_id(&canvas->group_store);

	group_store_append_owned(&canvas->group_store, hndls, count, bounds);
	canvas_group__set_members_group(canvas, id);
	return id;
}

static void canvas_group_delete_last(struct canvas *canvas)
{
	struct da_group *group_da = canvas->group_store.group_da;
	group_da->count--;
	canvas_group__unset_members_group(canvas, group_da->count);
}

static void canvas_group_restore_last(struct canvas *canvas)
{
	struct da_group *group_da = canvas->group_store.group_da;
	assert(group_da->count < canvas->group_store.group_max_count);
	group_da->count++;

	canvas_group__set_members_group(canvas, group_da->count-1);
}

static void canvas_group_set_deleted(struct canvas *canvas, int id, bool deleted)
{
	struct da_group *group_da = canvas->group_store.group_da;
	group_da->elems[id].obj.deleted = deleted;
	if (deleted)
		canvas_group__unset_members_group(canvas, id);
	else
		canvas_group__set_members_group(canvas, id);
}

/* CANVAS COPY */
static struct object_handle canvas_object_copy(struct canvas *dst, const struct canvas *src,
                                               struct object_handle hndl)
{
	const struct group *grp;
	struct object_handle *new_members;
	int id;
	size_t i;
	
	switch (hndl.kind) {
	case OBJECT_KIND_STROKE:
		return stroke_store_copy_elem(&dst->stroke_store, &src->stroke_store, hndl.id);
	case OBJECT_KIND_TEXT:
		return text_store_copy_elem(&dst->text_store, &src->text_store, hndl.id);
	case OBJECT_KIND_GROUP:
		grp = src->group_store.group_da->elems + hndl.id;
		new_members = malloc(grp->member_count * sizeof(*new_members));

		for (i = 0; i < grp->member_count; i++) {
			new_members[i] = canvas_object_copy(dst, src, grp->members[i]);
		}

		/* groups aren't copied, but recreated. */
		id = canvas_object_group_owned(dst, new_members, grp->member_count);
		if (id >= 0) {
			return (struct object_handle){ .kind = OBJECT_KIND_GROUP, .id = id };
		}
		puts("something ain't right with this group");
		free(new_members);
		/* fall through */
	default: return HANDLE_DEFAULT;
	}
}

static void canvas_objects_copy(struct canvas *dst, const struct canvas *src,
                               struct object_handle *hndls, size_t count,
                               struct da_object_handle **hndl_da)
{
	struct object_handle hndl;
	size_t i;

	for (i = 0; i < count; i++) {
		hndl = canvas_object_copy(dst, src, hndls[i]);
		if (hndl_da) da_object_handle_append(hndl_da, hndl);
	}
}

static void canvas_object_copy_all(struct canvas *dst, const struct canvas *src, struct da_object_handle **dst_hndl_da)
{
	struct da_object_handle *src_hndl_da;
	size_t est_roots;

	est_roots = src->stroke_store.desc_da->count/2 + 1
	          + src->text_store.text_da->count/2 + 1
	          + src->group_store.group_da->count/2 + 1;
	da_object_handle_create(&src_hndl_da, est_roots);

	stroke_store_get_group(&src->stroke_store, -1, &src_hndl_da);
	text_store_get_group(&src->text_store, -1, &src_hndl_da);
	group_store_get_group(&src->group_store, -1, &src_hndl_da);

	canvas_objects_copy(dst, src, src_hndl_da->elems, src_hndl_da->count, dst_hndl_da);

	da_object_handle_destroy(&src_hndl_da);
}

static int canvas_delete_until(struct canvas *canvas, struct canvas_checkpoint checkpt)
{
	int dstroke = canvas->stroke_store.desc_da->count - checkpt.stroke_count,
	    dtext   = canvas->text_store.text_da->count - checkpt.text_count, 
	    dgroup  = canvas->group_store.group_da->count - checkpt.group_count;

	if (dstroke < 0 || dtext < 0 || dgroup < 0) return -1;

	stroke_store_delete_by(&canvas->stroke_store, dstroke);
	text_store_delete_by(&canvas->text_store, dtext);

	while (dgroup > 0) {
		canvas_group_delete_last(canvas);
		dgroup--;
	}

	return 0;
}

static int canvas_restore_until(struct canvas *canvas, struct canvas_checkpoint checkpt)
{
	int dstroke = checkpt.stroke_count - canvas->stroke_store.desc_da->count,
	    dtext   = checkpt.text_count - canvas->text_store.text_da->count,
	    dgroup  = checkpt.group_count - canvas->group_store.group_da->count;

	if (dstroke < 0 || dtext < 0 || dgroup < 0) return -1;

	stroke_store_restore_by(&canvas->stroke_store, dstroke);
	text_store_restore_by(&canvas->text_store, dtext);

	while (dgroup > 0) {
		canvas_group_restore_last(canvas);
		dgroup--;
	}

	return 0;
}

static void canvas_reset(struct canvas *canvas)
{
	canvas_delete_until(canvas, canvas_checkpoint_make_blank());
}

static int canvas_object_count(struct canvas *canvas)
{
	int stroke = canvas->stroke_store.desc_da->count,
	    text   = canvas->text_store.text_da->count,
	    group  = canvas->group_store.group_da->count;
	return stroke + text + group;
}

/* ==============================
 * CANVAS CMD
 * ==============================
 */
static void canvas_cmd_cleanup(struct canvas_cmd *cmd)
{
	switch (cmd->kind) {
	case CANVAS_CMD_OBJECT_DELETE:
		free(cmd->v.objs.hndls);
		break;
	case CANVAS_CMD_OBJECT_DRAG:
		free(cmd->v.drag.hndls);
		break;
	default: break;
	}
	cmd->kind = CANVAS_CMD_NONE;
}

static void canvas_cmd_undo(struct canvas_cmd c, struct canvas *canvas)
{
	size_t i;

	switch (c.kind) {
	case CANVAS_CMD_COPY_DST:
		canvas_delete_until(canvas, c.v.copy_dst.chkpt_before);
		break;
	case CANVAS_CMD_OBJECT_DELETE:
		for (i = 0; i < c.v.objs.count; i++) {
			canvas_object_set_deleted(canvas, c.v.objs.hndls[i], false);
		}
		break;
	case CANVAS_CMD_OBJECT_DRAG:
		for (i = 0; i < c.v.drag.count; i++) {
			canvas_object_transl(canvas, c.v.drag.hndls[i], vec2_neg(c.v.drag.delta));
		}
		break;
	case CANVAS_CMD_GROUP_DELETE:
		canvas_group_set_deleted(canvas, c.v.obj.id, false);
		break;
	case CANVAS_CMD_OBJECT_GROUP:
		canvas_group_delete_last(canvas);
		break;
	case CANVAS_CMD_STROKE_CREATE:
		stroke_store_delete_by(&canvas->stroke_store, 1);
		break;
	case CANVAS_CMD_TEXT_CREATE:
		text_store_delete_by(&canvas->text_store, 1);
		break;
	default: break;
	}
}

static void canvas_cmd_redo(struct canvas_cmd c, struct canvas *canvas)
{
	size_t i;

	switch (c.kind) {
	case CANVAS_CMD_COPY_DST:
		canvas_restore_until(canvas, c.v.copy_dst.chkpt_after);
		break;
	case CANVAS_CMD_OBJECT_DELETE:
		for (i = 0; i < c.v.objs.count; i++) {
			canvas_object_set_deleted(canvas, c.v.objs.hndls[i], true);
		}
		break;
	case CANVAS_CMD_OBJECT_DRAG:
		for (i = 0; i < c.v.drag.count; i++) {
			canvas_object_transl(canvas, c.v.drag.hndls[i], c.v.drag.delta);
		}
		break;
	case CANVAS_CMD_GROUP_DELETE:
		canvas_group_set_deleted(canvas, c.v.obj.id, true);
		break;
	case CANVAS_CMD_OBJECT_GROUP:
		canvas_group_restore_last(canvas);
		break;
	case CANVAS_CMD_STROKE_CREATE:
		stroke_store_restore_by(&canvas->stroke_store, 1);
		break;
	case CANVAS_CMD_TEXT_CREATE:
		text_store_restore_by(&canvas->text_store, 1);
		break;
	default: break;
	}
}

/* CANVAS CMD MAKE */
static struct canvas_cmd canvas_cmd_make(enum canvas_cmd_kind kind)
{
	struct canvas_cmd cmd;
	cmd.kind = kind;
	return cmd;
}

static struct canvas_cmd canvas_cmd_obj_make(enum canvas_cmd_kind kind, struct object_handle hndl)
{
	struct canvas_cmd cmd;
	cmd.kind = kind;
	cmd.v.obj = hndl;
	return cmd;
}

static struct canvas_cmd canvas_cmd_objs_make(enum canvas_cmd_kind kind, struct object_handle *hndls, size_t count)
{
	struct canvas_cmd cmd;
	cmd.kind = kind;
	cmd.v.objs.hndls = hndls;
	cmd.v.objs.count = count;
	return cmd;
}

static struct canvas_cmd canvas_cmd_drag_make(struct object_handle *hndls, size_t count, vec2 d)
{
	struct canvas_cmd cmd;
	cmd.kind = CANVAS_CMD_OBJECT_DRAG;
	cmd.v.drag.hndls = hndls;
	cmd.v.drag.count = count;
	cmd.v.drag.delta = d;
	return cmd;
}

/* CANVAS_HIST */
static void canvas_hist_record(struct canvas_hist *hist, struct canvas_cmd cmd)
{
	hist->cursor = RINGBUF_INCR(hist->cursor, ARRAY_SIZE(hist->cmds), 1);

	canvas_cmd_cleanup(hist->cmds + hist->cursor);
	hist->cmds[hist->cursor] = cmd;

	hist->last = hist->cursor;

	if (hist->before_first == hist->last)
		hist->before_first = RINGBUF_INCR(hist->before_first, ARRAY_SIZE(hist->cmds), 1);
}

static int canvas_hist_undo(struct canvas_hist *hist)
{
	if (hist->cursor == hist->before_first) {
		return -1;
	}

	canvas_cmd_undo(hist->cmds[hist->cursor], hist->canvas);
	hist->cursor = RINGBUF_DECR(hist->cursor, ARRAY_SIZE(hist->cmds), 1);
	return 0;
}

static int canvas_hist_redo(struct canvas_hist *hist)
{
	if (hist->cursor == hist->last) {
		return -1;
	}

	hist->cursor = RINGBUF_INCR(hist->cursor, ARRAY_SIZE(hist->cmds), 1);
	canvas_cmd_redo(hist->cmds[hist->cursor], hist->canvas);
	return 0;
}

