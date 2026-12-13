#ifndef RENDER_H
#define RENDER_H

#include "types.h"

// Step 19: placement in the code cache of the SH4. It holds 8 KB of code and
// is direct mapped: an address always takes the same place in it, the line
// (address >> 5) & 255 (lines of 32 bytes). Two functions that run together
// and take the same lines throw each other out at every call. The functions
// of the drawing loops go in the sections .sub0 and .sub1 of the link script
// of KallistiOS (shlelf.xc), each aligned on 8 KB: inside them, the place of a
// function in the cache no longer depends on the size of the rest of the code
// (measurement discs included); outils/cache_code.py checks that the
// functions that run together do not overlap.
#define CODE_DRAW __attribute__((section(".sub0"))) // decor, ships, droids, track (split screen)
#define CODE_CLIP __attribute__((section(".sub1"))) // objects crossing the near plane, clipping
#define CODE_HUD __attribute__((section(".sub2")))  // HUD of each view (step 20): texts, speedometer
// Step 27: object_draw_projected() (ships, droids, scenery objects without a
// compact list), on the lines of the code cache of the track and of
// object_draw_compact(), which do not run at the same time (see platform_dc.c)
#define CODE_PROJ __attribute__((section(".sub5")))
// Step 34: ships_draw() (its loop calls render_sphere_frustum() and
// object_draw() for each ship) on lines 64 to 106 of the code cache, those of
// the track, which does not run at the same time (see platform_dc.c); in .text
// it took the lines of update_header() ... render_project_vertices_code()
#define CODE_SHIPS __attribute__((section(".sub6")))

typedef enum {
	RENDER_BLEND_NORMAL,
	RENDER_BLEND_LIGHTER,
	RENDER_BLEND_SPECIAL,
	RENDER_BLEND_STUPID,
	RENDER_BLEND_SPECIAL2,
	RENDER_BLEND_BRIGHTBRIGHT,
} render_blend_mode_t;

typedef enum {
	RENDER_RES_43,
	RENDER_RES_169A,
	RENDER_RES_169L,
} render_resolution_t;

typedef enum {
	RENDER_POST_NONE,
	RENDER_POST_CRT,
	NUM_RENDER_POST_EFFCTS,
} render_post_effect_t;

typedef struct {
	// 0
	int last_index;
	// 4
	int cur_mode;
	// 8
	render_blend_mode_t blend_mode;
	// 12
	uint8_t cull_dirty;
	// 13
	uint8_t cull_en;
	// 14
	uint8_t dep_en;
	// 15
	uint8_t test_en;
	// 16
	uint8_t load_OP;
	// 17
	uint8_t LOAD_UNFILTERED;
	// 18
	uint8_t in_menu;
	// 19
	uint8_t in_race;
} global_render_state_t;
extern global_render_state_t render_state;

// dont do it, you'll see lol
#define RENDER_USE_FSAA 0

#define RENDER_USE_MIPMAPS 0

#define RENDER_FADEOUT_NEAR 48000.0f
#define RENDER_FADEOUT_FAR 64000.0f

extern uint16_t RENDER_NO_TEXTURE;

void render_init();
void render_cleanup(void);
vec2i_t render_res_to_size(render_resolution_t res);
void render_reset_proj(float farval);
void render_set_screen_size(vec2i_t size);
void render_set_resolution(render_resolution_t res);
void render_set_post_effect(render_post_effect_t post);
vec2i_t render_size(void);

// Split screen: restrict all drawing (3D and 2D) to a rectangle of the
// 640x480 frame. x, y, w and h must be multiples of 32 (hardware tile size).
// render_size() then returns the size of the viewport.
void render_set_viewport(int x, int y, int w, int h);
void render_reset_viewport(void);
// Step 26: keeps what drawing needs about the current view (viewport and
// camera) as view v (0 to 3), and comes back to it later (split screen, opaque
// pass drawn object by object for all the views: see race_draw_split())
void render_view_save(int v);
void render_view_select(int v);
void render_begin_transparent_list(void);
// step 22: headers sent as opaque ones (opaque list), and textures that must
// stay in the transparent list
void render_set_op(int op);
int render_texture_has_transparency(uint16_t texture_index);

// View frustum culling. Returns 0 if the sphere is completely outside of the
// view, 1 if it crosses the border of the view, 2 if it is completely inside.
int render_sphere_frustum(vec3_t center, float radius);
// Step 23: the 6 planes of the view (a, b, c, d: a * x + b * y + c * z + d is
// the distance to the plane, positive inside), up to date
const float (*render_frustum_planes(void))[4];

// When set, render_quad() skips its clipping tests (use it only for polygons
// known to be completely inside of the view frustum).
void render_set_clip_free(int enabled);

// Debug: when set, the split screen drawing does not use the optimizations
// (view culling, shared track vertices, objects drawn with projected
// vertices), to compare the images with the optimized ones. See race_update().
void render_set_classic_path(int enabled);
int render_classic_path(void);

// Mirror mode (option of the races of several players): the 3D image is
// mirrored left to right, the 2D drawing (HUD, menus) is not. Set by
// race_start(), cleared when the scene changes. render_area_sign is -1 when
// mirrored: the sign to apply to a screen area before a back face test.
void render_set_mirror(bool enabled);
extern float render_area_sign;

// Split screen, objects completely in front of the near plane (see
// object_draw_projected() in object.c): vertices clipped and projected once
// each, polygons sent already projected. A single sided polygon is only
// skipped as a back face when its screen area (the parallelogram) is below
// -BACK_FACE_MARGIN square pixels: faces seen almost edge-on are left to the
// graphics chip.
#define BACK_FACE_MARGIN 0.01f
void render_project_vertices(vector_t *v, uint8_t *codes, int count);
void render_project_vertices_mixed(const vector_t *in, vector_t *out, uint8_t *codes, uint8_t *front, int count);
// Step 27: as render_project_vertices(), the clip code of each vertex written
// in place of its w, as an integer (see object_draw_compact() in object.c)
void render_project_vertices_code(vector_t *v, int count);
void render_quad_projected(uint16_t texture_index);
void render_tri_projected(uint16_t texture_index);
void render_header_only(uint16_t texture_index);

// Track faces that share their vertices: each vertex is transformed once per
// view. render_track_init() is called when the track is loaded,
// render_track_begin() before drawing the track in a view.
void render_track_init(const vec3_t *vertices, int vertex_count);
void render_track_begin(void);

// Step 25: what drawing a track face needs, 16 bytes per face, in the order of
// the faces (two faces per cache line): its shared vertices, its color, its
// texture. Its vertices in face_verts (pvr_vertex_t, 128 bytes per face) are
// only read again for the faces that are clipped or are boost / item pads.
typedef struct {
	uint16_t vidx[4]; // shared vertices of face_verts[0..3]
	uint32_t argb;    // color of the 4 vertices (track_face_set_color)
	uint16_t texture; // texture index (first texture of the track + face texture)
	uint8_t flip;     // 1 = FACE_FLIP_TEXTURE (texture coordinates)
	uint8_t pad;      // 1 = boost or item pad (face_verts[0].oargb > 2),
	                  // 2 = texture with transparent texels (step 29)
} render_track_face_t;

// Step 29: split screen, the track in the opaque list. render_track_later_begin()
// before drawing the track of a view with render_set_op(1): the faces with
// pad != 0 are noted; render_track_later_draw() draws them later, in the
// transparent list (same view and matrices).
#define RENDER_VIEWS_MAX 4
#define RENDER_TRACK_LATER_MAX 512
void render_track_later_begin(int view);
void render_track_later_draw(int view);

// Draws count faces that follow each other: faces[0..count-1], whose vertices
// are face_verts[0 .. 4 * count - 1]
void render_track_faces(const render_track_face_t *faces, const pvr_vertex_t *face_verts, int count);
// texture coordinates of the 4 vertices of a face, [flip][vertex]
extern const float render_track_u[2][4];
extern const float render_track_v[2][4];

// Measurements only (MESURE_AUTO): the faces drawn as at step 24 (see render_dc.c)
void render_track_init_24(int vertex_count);
void render_track_quad(uint16_t texture_index, const pvr_vertex_t *face_verts, const uint16_t *vertex_indices, int next);

void render_frame_prepare(void);
void render_frame_end(void);

void render_set_view(vec3_t pos, vec3_t angles);
void render_set_view_2d(void);
void render_set_model_mat(mat4_t *m);
void render_set_model_ident(void);
void render_set_depth_write(bool enabled);
void render_set_depth_test(bool enabled);
void render_set_depth_offset(float offset);
void render_set_screen_position(vec2_t pos);
void render_set_blend_mode(render_blend_mode_t mode);
void render_set_cull_backface(bool enabled);

void render_hud_quad(uint16_t texture);

void __attribute__((noinline)) render_quad(uint16_t texture);
void __attribute__((noinline)) render_tri(uint16_t texture);
void __attribute__((noinline)) render_quad_noxform(uint16_t texture_index, float *w);
void __attribute__((noinline)) render_tri_noxform(uint16_t texture_index, float *w);
void __attribute__((noinline)) render_quad_noxform_noclip(uint16_t texture_index, float *w);
void __attribute__((noinline)) render_tri_noxform_noclip(uint16_t texture_index, float *w);

void  __attribute__((noinline)) render_push_sprite(vec3_t pos, vec2i_t size, uint32_t color, uint16_t texture);
void render_push_2d(vec2i_t pos, vec2i_t size, rgba_t color, uint16_t texture);
void render_push_2d_tile(vec2i_t pos, vec2i_t uv_offset, vec2i_t uv_size, vec2i_t size, rgba_t color, uint16_t texture_index);

uint16_t render_texture_create(uint32_t width, uint32_t height, uint16_t *pixels);
vec2i_t render_texture_size(uint16_t texture_index);
vec2i_t render_texture_padsize(uint16_t texture_index);
void render_texture_replace_pixels(int16_t texture_index, uint16_t *pixels);
uint16_t render_textures_len(void);
void render_textures_reset(uint16_t len);
void render_textures_dump(const char *path);

#endif
