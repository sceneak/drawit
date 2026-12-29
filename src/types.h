#ifndef TYPES_H
#define TYPES_H

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "util.h"

#define GAPBUF_INITIAL_ALLOC 256

#define COLOR_INIT_HEX(hex) {             \
               .r = ((hex) >> 24) & 0xFF, \
               .g = ((hex) >> 16) & 0xFF, \
               .b = ((hex) >> 8) & 0xFF,  \
               .a =  (hex) & 0xFF,        \
        }
#define COLOR_FROM_HEX(hex) (color) COLOR_INIT_HEX(hex)

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

typedef struct { float x, y; } vec2;
typedef struct { float x, y, z; } vec3;
typedef struct { unsigned char r, g, b, a; } color;
typedef struct { float x0, y0, x1, y1; } rect;

struct range { int start, end; };

struct string_view {
	const char *data;
	size_t len;
};

struct gapbuf {	
	size_t gap_start, 
	       gap_end,
	       capacity;
	char data[];
};

struct gapbuf_caret { int row, col; };

static inline struct string_view string_view_chop_left(struct string_view sv)
{
	assert(sv.len);
	sv.data++;
	sv.len--;
	return sv;
}

static inline vec2 vec2_all(float s)
{
	return (vec2){s, s};
}

static inline vec2 vec2_add(vec2 a, vec2 b) { return (vec2){a.x + b.x, a.y + b.y}; }

static inline vec2 vec2_sub(vec2 a, vec2 b) { return (vec2){a.x - b.x, a.y - b.y}; }

static inline vec2 vec2_neg(vec2 a) { return (vec2){-a.x, -a.y}; }

static inline float vec2_dist2(vec2 from, vec2 to)
{
	vec2 dist = { to.x - from.x, to.y - from.y };
	return dist.x * dist.x + dist.y * dist.y; 
}


static inline rect rect_create(vec2 center, vec2 extents)
{
	return (rect){
		.x0 = center.x - extents.x,
		.y0 = center.y - extents.y,
		.x1 = center.x + extents.x,
		.y1 = center.y + extents.y,
	};
}

static inline rect rect_fit(rect r, vec2 v)
{
	return (rect){
		.x0 = fminf(r.x0, v.x),
		.y0 = fminf(r.y0, v.y),
		.x1 = fmaxf(r.x1, v.x),
		.y1 = fmaxf(r.y1, v.y),
	};
}

static inline rect rect_fit_rect(rect r1, rect r2)
{
	return (rect){
		.x0 = fminf(r1.x0, r2.x0),
		.y0 = fminf(r1.y0, r2.y0),
		.x1 = fmaxf(r1.x1, r2.x1),
		.y1 = fmaxf(r1.y1, r2.y1),
	};
}

static inline bool rect_contains(rect r, vec2 v)
{
	return r.x0 < v.x && v.x < r.x1
	    && r.y0 < v.y && v.y < r.y1;
}

static inline bool rect_overlaps(rect r0, rect r1)
{
	return r0.x0 < r1.x1 && r0.x1 > r1.x0 &&
	       r0.y0 < r1.y1 && r0.y1 > r1.y0;
}

static inline rect rect_transl(rect r, vec2 d)
{
	return (rect){
		.x0 = r.x0 + d.x,
		.y0 = r.y0 + d.y,
		.x1 = r.x1 + d.x,
		.y1 = r.y1 + d.y
	};
}

static inline rect rect_fit2(vec2 a, vec2 b)
{
	return (rect) {
		.x0 = min(a.x, b.x), .y0 = min(a.y, b.y),
		.x1 = max(a.x, b.x), .y1 = max(a.y, b.y),
	};
}


static inline struct gapbuf *gapbuf_create(size_t capacity)
{
	struct gapbuf *buf = (struct gapbuf *)calloc(1, sizeof(struct gapbuf) + capacity);
	buf->capacity = capacity;
	buf->gap_end = capacity;
	return buf;
}

static inline void gapbuf_destroy(struct gapbuf **buf)
{
	free(*buf);
	*buf = NULL;
}

static inline struct gapbuf *gapbuf_copy(struct gapbuf *buf)
{
	struct gapbuf *copy = gapbuf_create(buf->capacity);
	memcpy(copy, buf, sizeof(struct gapbuf) + buf->capacity);
	return copy;
}

static inline int gapbuf_suffix_len(const struct gapbuf *buf)
{
	return buf->capacity - buf->gap_end;
}

static inline int gapbuf_len(const struct gapbuf *buf)
{
	return buf->gap_start + gapbuf_suffix_len(buf);
}

static inline int gapbuf_gapsize(const struct gapbuf *buf)
{
	return buf->gap_end - buf->gap_start;
}

static inline size_t gapbuf_to_actual(const struct gapbuf *buf, int idx)
{
	return (size_t)idx < buf->gap_start ? idx : idx + gapbuf_gapsize(buf);
}

static inline int gapbuf_to_logical(const struct gapbuf *buf, size_t i)
{
	return i < buf->gap_start ? i : i - gapbuf_gapsize(buf);
}

static inline bool gapbuf_open(struct gapbuf *buf, int idx)
{
	size_t delta;

	if (idx < 0 || idx > gapbuf_len(buf))
		return false;

	if (buf->gap_start == (size_t)idx)
		return true;

	if ((size_t)idx < buf->gap_start) {
		delta = buf->gap_start - idx; 

		buf->gap_start -= delta;
		buf->gap_end -= delta;
		memmove(buf->data + buf->gap_end, buf->data + buf->gap_start, delta);
	} else {
		delta = idx - buf->gap_start; 

		memmove(buf->data + buf->gap_start, buf->data + buf->gap_end, delta);
		buf->gap_start += delta;
		buf->gap_end += delta;
	}

	return true;
}

static inline int gapbuf_grow(struct gapbuf **buf_ptr, size_t new_capacity)
{
	struct gapbuf *buf = *buf_ptr;
	size_t new_gap_end = new_capacity - gapbuf_suffix_len(buf);

	buf = realloc(buf, sizeof(struct gapbuf) + new_capacity);
	if (!buf) {
		fputs("Allocation failure: buy more ram lol", stderr);
		return -1;
	}
	
	if (buf->gap_end < buf->capacity)
		memmove(buf->data + new_gap_end, buf->data + buf->gap_end, gapbuf_suffix_len(buf));

	buf->capacity = new_capacity;
	buf->gap_end = new_gap_end;

	*buf_ptr = buf;
	return 0;
}

static inline void gapbuf_insert_n(struct gapbuf **buf_ptr, const char *chrs, size_t count)
{
	struct gapbuf *buf = *buf_ptr;
	size_t req_capacity = buf->capacity;
	size_t total = gapbuf_len(buf) + count;

	while (total >= req_capacity) req_capacity *= 2;
	if (buf->capacity < req_capacity) {
		gapbuf_grow(&buf, req_capacity);
	}

	memcpy(buf->data + buf->gap_start, chrs, count);
	buf->gap_start += count;

	*buf_ptr = buf;
}

static inline void gapbuf_insert(struct gapbuf **buf_ptr, char c)
{
	gapbuf_insert_n(buf_ptr, &c, 1);
}

static inline void gapbuf_backspace(struct gapbuf *buf)
{
	if (buf->gap_start > 0)
		buf->gap_start--;
}

static inline void gapbuf_delete(struct gapbuf *buf)
{
	if (buf->gap_end < buf->capacity)
		buf->gap_end++;
}

static inline void gapbuf_delete_range(struct gapbuf *buf, int idx, int len)
{
	size_t shift_size;
	int end_idx = idx + len;

	assert(idx >= 0);
	assert(end_idx <= gapbuf_len(buf));

	if (!len) return;

	if ((size_t)end_idx <= buf->gap_start) {
		shift_size = buf->gap_start - end_idx;
		memmove(buf->data + idx, buf->data + end_idx, shift_size);
		buf->gap_start -= len;
	} else if ((size_t)idx < buf->gap_start) {
		buf->gap_end = gapbuf_to_actual(buf, end_idx);
		buf->gap_start = idx;
	} else {
		shift_size = idx - buf->gap_start;
		memmove(buf->data + buf->gap_end + len, buf->data + buf->gap_end, shift_size);
		buf->gap_end += len;
	}
}

static inline void gapbuf_copy_range(char *dest, const struct gapbuf *buf, int idx, int len)
{
	int amount = 0;

	assert(idx + len <= gapbuf_len(buf));
	if (!len) return;

	if ((size_t)idx < buf->gap_start) {
		amount = min((size_t)len, buf->gap_start - idx);
		memcpy(dest, buf->data + idx, amount);
		len -= amount;
	}

	if (len > 0) {
		idx = gapbuf_to_actual(buf, idx + amount);
		memcpy(dest + amount, buf->data + idx, len);
	}
}

static inline int gapbuf_incr_while(const struct gapbuf *buf, int start, const char *chrs, size_t count)
{
	size_t i = gapbuf_to_actual(buf, start);

	for (; i < buf->gap_start; i++) {
		if (memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}

	if (i <= buf->gap_start) i = buf->gap_end;

	for (; i < buf->capacity; i++) {
		if (!memchr(chrs, buf->data[i], count)) break;
	}
	return gapbuf_to_logical(buf, i);
}

static inline int gapbuf_next(const struct gapbuf *buf, int start, const char *chrs, size_t count)
{
	size_t i = gapbuf_to_actual(buf, start);

	for (; i < buf->gap_start; i++) {
		if (!memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}

	if (i <= buf->gap_start) i = buf->gap_end;

	for (; i < buf->capacity; i++) {
		if (!memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}
	return -1;
}

static inline int gapbuf_nextc(const struct gapbuf *buf, int start, char c)
{
	return gapbuf_next(buf, start, &c, 1);
}

static inline int gapbuf_decr_while(const struct gapbuf *buf, int start, const char *chrs, size_t count)
{
	size_t i = gapbuf_to_actual(buf, start) + 1;

	assert(i <= buf->capacity); /* start < len */

	while (i > buf->gap_end) {
		i--;
		if (memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}

	if (i > buf->gap_start) i = buf->gap_start;

	while (i --> 0) {
		if (memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}
	return -1;
}

static inline int gapbuf_prev(const struct gapbuf *buf, int start, const char *chrs, size_t count)
{
	size_t i = gapbuf_to_actual(buf, start) + 1;

	assert(i <= buf->capacity && start >= 0); /* start < len */

	while (i > buf->gap_end) {
		i--;
		if (!memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}

	if (i > buf->gap_start) i = buf->gap_start;

	while (i --> 0) {
		if (!memchr(chrs, buf->data[i], count)) continue;
		return gapbuf_to_logical(buf, i);
	}

	return -1;
}

static inline int gapbuf_prevc(const struct gapbuf *buf, int start, char c)
{
	return gapbuf_prev(buf, start, &c, 1);
}


static struct gapbuf_caret gapbuf_get_caret(struct gapbuf *buf)
{
	struct gapbuf_caret caret = {0};
	int idx;

	if (!buf->gap_start) return caret;

	idx = gapbuf_prevc(buf, buf->gap_start-1, '\n');
	caret.col = (buf->gap_start-1) - idx;

	for (; idx >= 0; caret.row++) {
		if (idx == 0) {
			idx = -1;
			continue;
		}
 		idx = gapbuf_prevc(buf, idx-1, '\n');
	}

	return caret;
}

static inline char gapbuf_at(const struct gapbuf *buf, int idx)
{
	return buf->data[gapbuf_to_actual(buf, idx)];
}

#endif

