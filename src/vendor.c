#define GLAD_GL_IMPLEMENTATION
#include <glad2/gl.h>
#undef GLAD_GL_IMPLEMENTATION

#define SOKOL_IMPL
#define SOKOL_GLCORE
#include <sokol/sokol_app.h>
#undef SOKOL_IMPL
#undef SOKOL_GLCORE

#define SOKOL_TIME_IMPL
#include <sokol/sokol_time.h>
#undef SOKOL_TIME_IMPL

#define NANOVG_GL3_IMPLEMENTATION
#include <nanovg/nanovg.h>
#include <nanovg/nanovg_gl.h>
#undef NANOVG_GL3_IMPLEMENTATION

#define PFH_IMPLEMENTATION
#include <perfect-freehand/pfh.h>
#undef PFH_IMPLEMENTATION

