/**
 * WARNING
 * 
 * You will see many things in here that look "bad".
 * 
 * You will be tempted to change them for consistency or "efficiency."
 * 
 * When you do, you are going to lose a bunch of rendering throughput.
 * 
 * Something, or many things, are sensitive to the code generation and memory layout after
 * compiling `-O3` with LTO enabled.
 *
 * I have thought of these things, I have tried them. Things here are left as they are for a reason.
 * 
 * The current state of the repo is the version of the code producing the maximum output so far.
 */

#include "system.h"
#include "render.h"
#include "mem.h"
#include "utils.h"
#include "wipeout/game.h"
#include "render_stats.h"
#include <kos.h>
#include "alloc.h"

pvr_init_params_t pvr_params = {
	{ PVR_BINSIZE_16, 0, PVR_BINSIZE_16, 0, 0 },
	1048576,
	0, // 0 is dma disabled
	RENDER_USE_FSAA, // fsaa
	1, // 1 is autosort disabled
	2, // extra OPBs
	0, // Vertex buffer double-buffering enabled
};

#if RENDER_USE_FSAA
static float shakex = 640.0f;
#else
static float shakex = 320.0f;
#endif
static float shakey = 240.0f;
static float shakeCount = 0.0f;

// Split screen viewport (see render_set_viewport)
static int vp_split = 0;
static uint32_t vp_clip_bits = 0;
static float vp_ox = 0.0f, vp_oy = 0.0f, vp_hw = 320.0f, vp_hh = 240.0f;
static float proj_x = 1.0f, proj_f = 1.0f;

// Mirror mode (see render_set_mirror): the 3D image is mirrored left to right
// by the projection (x row negated). The winding of the polygons on screen is
// then reversed: the graphics chip culls the other side (CW instead of CCW)
// while a 3D view is set (mirror_now), and the 2D drawing (menus, HUD) is not
// mirrored. render_area_sign: sign to apply to a screen area before a back
// face test made by the processor (object.c).
static int mirror_enabled = 0;
static int mirror_now = 0;
float render_area_sign = 1.0f;

// Split screen: horizontal field of view compared to the full screen one.
// Lower than 1.0 gives a wider angle (more of the track around the ship).
#define SPLIT_FOV_SCALE 0.9f
static vec2i_t full_screen_size;

// View frustum (planes in world space), see render_sphere_frustum
static float frustum_planes[6][4];
static int frustum_dirty = 1;
static int render_clip_free = 0;

#define NEAR_PLANE 16.0f
#define FAR_PLANE (RENDER_FADEOUT_FAR)

#define TEXTURES_MAX 256

// (mirror_now: the headers carry the culling direction, see update_header())
#define RENDER_STATEMAP(w,t,c,bl) ((int)mirror_now | ((int)(w) << 1) | ((int)(t) << 2) | ((int)vp_split << 3) | ((int)(bl) << 4))

extern void memcpy32(const void *dst, const void *src, size_t s);

// thanks @FalcoGirgis
inline static void mat_load_apply(const matrix_t* matrix1, const matrix_t* matrix2) {
unsigned int prefetch_scratch;

asm volatile (
        "mov %[bmtrx], %[pref_scratch]\n\t"
        "add #32, %[pref_scratch]\n\t"
        "fschg\n\t"
        "pref @%[pref_scratch]\n\t"
        // back matrix
        "fmov.d @%[bmtrx]+, XD0\n\t" 
        "fmov.d @%[bmtrx]+, XD2\n\t"
        "fmov.d @%[bmtrx]+, XD4\n\t"
        "fmov.d @%[bmtrx]+, XD6\n\t"
        "pref @%[fmtrx]\n\t"
        "fmov.d @%[bmtrx]+, XD8\n\t" 
        "fmov.d @%[bmtrx]+, XD10\n\t"
        "fmov.d @%[bmtrx]+, XD12\n\t"
        "mov %[fmtrx], %[pref_scratch]\n\t"
        "add #32, %[pref_scratch]\n\t"
        "fmov.d @%[bmtrx], XD14\n\t"
        "pref @%[pref_scratch]\n\t"
        // front matrix
        // interleave loads and matrix multiply 4x4
        "fmov.d @%[fmtrx]+, DR0\n\t"
        "fmov.d @%[fmtrx]+, DR2\n\t"
        "fmov.d @%[fmtrx]+, DR4\n\t"
        "ftrv XMTRX, FV0\n\t"

        "fmov.d @%[fmtrx]+, DR6\n\t"
        "fmov.d @%[fmtrx]+, DR8\n\t"
        "ftrv XMTRX, FV4\n\t"

        "fmov.d @%[fmtrx]+, DR10\n\t"
        "fmov.d @%[fmtrx]+, DR12\n\t"
        "ftrv XMTRX, FV8\n\t"

        "fmov.d @%[fmtrx], DR14\n\t"
        "fschg\n\t"
        "ftrv XMTRX, FV12\n\t"
        "frchg\n"
        : [bmtrx] "+&r" ((unsigned int)matrix1), [fmtrx] "+r" ((unsigned int)matrix2), [pref_scratch] "=&r" (prefetch_scratch)
        : // no inputs
        : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13", "fr14", "fr15"
    );
}

// thanks @FalcoGirgis
inline static void fast_mat_load(const matrix_t* mtx) {
    asm volatile(
        R"(
            fschg
            fmov.d    @%[mtx],xd0
            add        #32,%[mtx]
            pref    @%[mtx]
            add        #-(32-8),%[mtx]
            fmov.d    @%[mtx]+,xd2
            fmov.d    @%[mtx]+,xd4
            fmov.d    @%[mtx]+,xd6
            fmov.d    @%[mtx]+,xd8
            fmov.d    @%[mtx]+,xd10
            fmov.d    @%[mtx]+,xd12
            fmov.d    @%[mtx]+,xd14
            fschg
        )"
        : [mtx] "+r" (mtx)
        :
        :
    );
}

// thanks @FalcoGirgis
inline static void fast_mat_store(matrix_t *mtx) {
    asm volatile(
        R"(
            fschg
            add            #64-8,%[mtx]
            fmov.d    xd14,@%[mtx]
            add            #-32,%[mtx]
            pref    @%[mtx]
            add         #32,%[mtx]
            fmov.d    xd12,@-%[mtx]
            fmov.d    xd10,@-%[mtx]
            fmov.d    xd8,@-%[mtx]
            fmov.d    xd6,@-%[mtx]
            fmov.d    xd4,@-%[mtx]
            fmov.d    xd2,@-%[mtx]
            fmov.d    xd0,@-%[mtx]
            fschg
        )"
        : [mtx] "+&r" (mtx), "=m" (*mtx)
        :
        :
    );
}

typedef struct {
	// 0 - 7
	vec2i_t offset;
	// 8 - 15
	vec2i_t size;
} render_texture_t;

float screen_2d_z = -1.0f;

pvr_dr_state_t dr_state;
// aligned: sent 8 bytes at a time (ta_send32, sq_fast_cpy)
pvr_vertex_t __attribute__((aligned(32))) vs[5];

// Step 20: sends n blocks of 32 bytes to the graphics chip, as pvr_prim()
// (lists not sent by DMA here: pvr_prim() only calls sq_fast_cpy()), but by
// ta_send32 (asmfuncs.S), placed with the drawing functions in the code cache.
void ta_send32(uint32_t *dest, const void *src, int n);
#if MESURE_AUTO
// Measurements (MESURE_AUTO): 1 = pvr_prim() as before step 20, to compare. Only
// with MESURE_TA_PRIM 1: the test makes the drawing code bigger (code cache).
int render_ta_prim = 0;
#endif
static inline __attribute__((always_inline)) void ta_send(const void *src, int n) {
#if MESURE_AUTO && MESURE_TA_PRIM
	if (render_ta_prim) {
		pvr_prim(src, n * 32);
		return;
	}
#endif
	ta_send32(SQ_MASK_DEST(PVR_TA_INPUT), src, n);
}

// Step 22: the opaque objects of the scenery are drawn in the opaque list (see
// race_draw_split): the graphics chip only shades the visible surface there,
// instead of every layer of the transparent list. While render_op is 1, the
// polygon headers (compiled for the transparent list) are sent turned into
// opaque ones: list type OP, no blending, alpha of the texture ignored (these
// textures have no transparent texel: see render_texture_has_transparency).
int render_op = 0;
static pvr_poly_hdr_t __attribute__((aligned(32))) op_hdr;

static inline __attribute__((always_inline)) void hdr_send(const pvr_poly_hdr_t *h) {
	if (__builtin_expect(render_op, 0)) {
		const uint32_t *src = (const uint32_t *)h;
		uint32_t *d = (uint32_t *)&op_hdr;
		d[0] = (src[0] & ~PVR_TA_CMD_TYPE_MASK) | (PVR_LIST_OP_POLY << PVR_TA_CMD_TYPE_SHIFT);
		d[1] = src[1];
		d[2] = (src[2] & ~(PVR_TA_PM2_SRCBLEND_MASK | PVR_TA_PM2_DSTBLEND_MASK | PVR_TA_PM2_ALPHA_MASK | PVR_TA_PM2_TXRALPHA_MASK))
			| (PVR_BLEND_ONE << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_ZERO << PVR_TA_PM2_DSTBLEND_SHIFT)
			| (PVR_ALPHA_DISABLE << PVR_TA_PM2_ALPHA_SHIFT) | (PVR_TXRALPHA_DISABLE << PVR_TA_PM2_TXRALPHA_SHIFT);
		d[3] = src[3];
		d[4] = src[4];
		d[5] = src[5];
		d[6] = src[6];
		d[7] = src[7];
		ta_send(d, 1);
	} else {
		ta_send(h, 1);
	}
}

void render_set_op(int op) {
	render_op = op;
	render_state.last_index = 256; // the next polygon sends its header again
}

// Step 22: textures with at least one transparent texel (alpha 0: black of the
// PlayStation), which must stay in the transparent list
static uint8_t texture_transparent[TEXTURES_MAX];

int render_texture_has_transparency(uint16_t texture_index) {
	return texture_index < TEXTURES_MAX && texture_transparent[texture_index];
}
void __attribute__((aligned(32))) *ptrs[TEXTURES_MAX] = {0};
uint8_t __attribute__((aligned(32))) last_mode[TEXTURES_MAX] = {0};

uint16_t RENDER_NO_TEXTURE;
const uint16_t HUD_NO_TEXTURE = 65535;

vec2i_t screen_size;

static mat4_t __attribute__((aligned(32))) projection_mat = mat4_identity();
static mat4_t __attribute__((aligned(32))) sprite_mat = mat4_identity();
mat4_t __attribute__((aligned(32))) storemat = mat4_identity();
mat4_t __attribute__((aligned(32))) view_mat = mat4_identity();
mat4_t __attribute__((aligned(32))) mvp_mat = mat4_identity();
mat4_t __attribute__((aligned(32))) vp_mat;

static render_texture_t __attribute__((aligned(32))) textures[TEXTURES_MAX];
static uint32_t textures_len = 0;

static uint8_t __attribute__((aligned(32))) OGNOFILT[TEXTURES_MAX] = {0};
static pvr_poly_hdr_t __attribute__((aligned(32))) *chdr[TEXTURES_MAX][2] = {0};
pvr_poly_hdr_t chdr_notex[2];
pvr_poly_hdr_t hud_hdr;

global_render_state_t __attribute__((aligned(32))) render_state;

// next power of 2 greater than / equal to v
static inline uint32_t np2(uint32_t v)
{
	if (v < 16) return 16;
	v--;
	v |= v >> 1;
	v |= v >> 2;
	v |= v >> 4;
	v |= v >> 8;
	v |= v >> 16;
	v++;
	return v;
}

static void CODE_DRAW update_header(uint16_t texture_index) {
		uint32_t header1;
		uint32_t header2;
		uint32_t *hp = (uint32_t *)chdr[texture_index][0];

		header1 = hp[1];
		header2 = hp[2];

		// depth write
		if (render_state.dep_en)
			header1 &= ~(PVR_TA_PM1_DEPTHWRITE_MASK);
		else
			header1 = (header1 & ~(PVR_TA_PM1_DEPTHWRITE_MASK)) | (PVR_DEPTHWRITE_DISABLE << PVR_TA_PM1_DEPTHWRITE_SHIFT);

		// depth test
		if (render_state.test_en)
			header1 = (header1 & ~(PVR_TA_PM1_DEPTHCMP_MASK)) | (PVR_DEPTHCMP_GREATER << PVR_TA_PM1_DEPTHCMP_SHIFT);
		else
			header1 = (header1 & ~(PVR_TA_PM1_DEPTHCMP_MASK)) | (PVR_DEPTHCMP_ALWAYS << PVR_TA_PM1_DEPTHCMP_SHIFT);

		// culling off
		//header1 &= ~(PVR_TA_PM1_CULLING_MASK);

		// clear blending
		header2 &= ~(PVR_TA_PM2_SRCBLEND_MASK | PVR_TA_PM2_DSTBLEND_MASK);

		// normal or brighter
		if (render_state.blend_mode == RENDER_BLEND_NORMAL) {
			header2 |= (PVR_BLEND_SRCALPHA << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_INVSRCALPHA << PVR_TA_PM2_DSTBLEND_SHIFT);
		}
		else if (render_state.blend_mode == RENDER_BLEND_LIGHTER) {
			header2 |= (PVR_BLEND_SRCALPHA << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_ONE << PVR_TA_PM2_DSTBLEND_SHIFT);
		}
		else if (render_state.blend_mode == RENDER_BLEND_SPECIAL) {
			// srcalpha brighter but bleeds
			header2 |= (PVR_BLEND_DESTCOLOR << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_ONE << PVR_TA_PM2_DSTBLEND_SHIFT);
		}
		else if (render_state.blend_mode == RENDER_BLEND_STUPID) {
			header2 |= (PVR_BLEND_ONE << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_ZERO << PVR_TA_PM2_DSTBLEND_SHIFT);
		}
		else if (render_state.blend_mode == RENDER_BLEND_SPECIAL2) {
			header2 |= (PVR_BLEND_ONE << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_ONE << PVR_TA_PM2_DSTBLEND_SHIFT);
		}
		else if (render_state.blend_mode == RENDER_BLEND_BRIGHTBRIGHT) {
			header2 |= (PVR_BLEND_ONE << PVR_TA_PM2_SRCBLEND_SHIFT) | (PVR_BLEND_INVSRCALPHA << PVR_TA_PM2_DSTBLEND_SHIFT);
		}

		hp[0] = (hp[0] & ~PVR_TA_CMD_USERCLIP_MASK) | vp_clip_bits;
		hp[1] = header1;
		hp[2] = header2;

		// culling on (the other side in a mirrored 3D view, see mirror_now)
		header1 |= ((mirror_now ? PVR_CULLING_CW : PVR_CULLING_CCW) << PVR_TA_PM1_CULLING_SHIFT);
		hp = (uint32_t *)chdr[texture_index][1];
		hp[0] = (hp[0] & ~PVR_TA_CMD_USERCLIP_MASK) | vp_clip_bits;
		hp[1] = header1;
		hp[2] = header2;
}

// Step 25: update_header() only when the headers of this texture were last
// compiled for another mode (last_mode[] holds the mode they were compiled
// for: depth write, depth test, split screen, blending; culling picks one of
// the two headers). Before, they were compiled again each time the texture
// changed, 60 % of the track faces and many polygons of the scenery: the same
// bytes again. Not for a texture without image, whose headers are
// chdr_notex, shared by several textures.
#if MESURE_AUTO
int header_refresh_always = 0; // measurements: 1 = compiled again each time, as before
#else
#define header_refresh_always 0
#endif

static inline __attribute__((always_inline)) void header_refresh(uint16_t texture_index) {
	if (header_refresh_always || last_mode[texture_index] != render_state.cur_mode || chdr[texture_index][0] == &chdr_notex[0]) {
		last_mode[texture_index] = render_state.cur_mode;
		update_header(texture_index);
	}
}

void compile_header(uint16_t texture_index) {
	pvr_poly_cxt_t ccxt;
	last_mode[texture_index] = 0xff; // not compiled for any mode yet (step 25)
	render_texture_t *t = &textures[texture_index];
	uint32_t filtering = (render_state.LOAD_UNFILTERED || !save.filter) ? PVR_FILTER_NONE : PVR_FILTER_BILINEAR;
	OGNOFILT[texture_index] = render_state.LOAD_UNFILTERED;
	if ((texture_index != 0)) {
		chdr[texture_index][0] = memalign(32, sizeof(pvr_poly_hdr_t)*2);
		chdr[texture_index][1] = (pvr_poly_hdr_t *)((uintptr_t)chdr[texture_index][0] + sizeof(pvr_poly_hdr_t));

		if (!render_state.load_OP) {
			pvr_poly_cxt_txr(&ccxt, PVR_LIST_TR_POLY, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_TWIDDLED, t->offset.x, t->offset.y, ptrs[texture_index], filtering);
		} else {
			pvr_poly_cxt_txr(&ccxt, PVR_LIST_OP_POLY, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_TWIDDLED, t->offset.x, t->offset.y, ptrs[texture_index], filtering);
		}

		ccxt.gen.specular = PVR_SPECULAR_ENABLE;
//		// rapier silverstream uses vertex coloring for aurora, everything else doesn't need it and can be DECAL
		if (render_state.load_OP) { //&& !((g.race_class == RACE_CLASS_RAPIER) && g.circut == CIRCUT_SILVERSTREAM))
			if (g.race_class == RACE_CLASS_VENOM) {
				if (g.circut == CIRCUT_TERRAMAX || g.circut == CIRCUT_ARRIDOS_IV) {
					ccxt.txr.env = PVR_TXRENV_DECAL;
				}
			}
		}
//			ccxt.txr.env = PVR_TXRENV_DECAL;
//		else if (render_state.load_OP && ((g.race_class == RACE_CLASS_RAPIER) && g.circut == CIRCUT_SILVERSTREAM))
//			ccxt.txr.env = PVR_TXRENV_MODULATE;
		ccxt.depth.write = PVR_DEPTHWRITE_DISABLE;
		ccxt.depth.comparison = PVR_DEPTHCMP_NEVER;
		pvr_poly_compile(chdr[texture_index][1], &ccxt);

		ccxt.gen.culling = PVR_CULLING_NONE;
		pvr_poly_compile(chdr[texture_index][0], &ccxt);
	} else {
		pvr_poly_cxt_col(&ccxt, PVR_LIST_TR_POLY);
		ccxt.gen.specular = PVR_SPECULAR_ENABLE;
		pvr_poly_compile(&chdr_notex[1], &ccxt);

		ccxt.gen.specular = PVR_SPECULAR_ENABLE;
		ccxt.gen.culling = PVR_CULLING_NONE;
		pvr_poly_compile(&chdr_notex[0], &ccxt);
	}
}

void render_init(void) {
	pvr_poly_cxt_t ccxt;
	pvr_init(&pvr_params);

	// 3mb VRAM block for glDC allocator
	pvr_ptr_t block = pvr_mem_malloc((1048576*3)+2048);
	if (-1 == alloc_init((void*)block, (1048576*3)))
		exit(-1);

	render_state.in_menu = 0;
	render_state.in_race = 0;
	render_state.last_index = 256;
	render_state.cull_en = 1;
	render_state.dep_en = 1;
	render_state.test_en = 1;
	render_state.blend_mode = RENDER_BLEND_NORMAL;
	pvr_set_bg_color(0.0f,0.0f,0.0f);

	render_state.cur_mode = RENDER_STATEMAP(1,1,1,0);

	vs[0].flags = PVR_CMD_VERTEX;
	vs[0].oargb = 0;
	vs[1].flags = PVR_CMD_VERTEX;
	vs[1].oargb = 0;
	vs[2].flags = PVR_CMD_VERTEX_EOL;
	vs[2].oargb = 0;
	vs[3].flags = PVR_CMD_VERTEX_EOL;
	vs[3].oargb = 0;
	vs[4].flags = PVR_CMD_VERTEX_EOL;
	vs[4].oargb = 0;

	uint16_t white_pixels[4] = {0xffff,0xffff,0xffff,0xffff};

	RENDER_NO_TEXTURE = render_texture_create(2, 2, white_pixels);

	pvr_poly_cxt_col(&ccxt, PVR_LIST_TR_POLY);
	ccxt.depth.write = PVR_DEPTHWRITE_DISABLE;
	pvr_poly_compile(&hud_hdr, &ccxt);

	pvr_set_zclip(0.000005f);
}

void render_cleanup(void) {
	; //
}

void render_reset_proj(float farval) {
	float nf = /* -approx_recip */1.0f / (NEAR_PLANE - farval);
	float f1 = (farval + NEAR_PLANE) * nf;
	float f2 = 2 * farval * NEAR_PLANE * nf;

	projection_mat.m[10] = f1;
	projection_mat.m[14] = f2;

	vp_mat.m[10] = f1;
	vp_mat.m[14] = f2;
}

void render_set_screen_size(vec2i_t size) {
	screen_size = size;

	float aspect = (float)size.x / (float)size.y;
	float fov = (73.75f / 180.0f) * F_PI;
	float f = 1.0f / tanf(fov * 0.5f);
	float nf = 1.0f / (NEAR_PLANE - 96000.0f);

	full_screen_size = size;
	proj_f = f;
	proj_x = f / aspect;

	projection_mat = mat4(
		f / aspect, 0, 0, 0,
		0, f, 0, 0,
		0, 0, (96000.0f + NEAR_PLANE) * nf, -1,
		0, 0, 2 * 96000.0f * NEAR_PLANE * nf, 0);

	if (mirror_enabled) {
		projection_mat.m[0] = -projection_mat.m[0];
	}

	memcpy32(&vp_mat.m[0], &projection_mat.m[0], 16*4);
}

void render_set_mirror(bool enabled) {
	mirror_enabled = enabled ? 1 : 0;
	mirror_now = 0;
	render_area_sign = enabled ? -1.0f : 1.0f;

	float sx = fabsf(projection_mat.m[0]);
	projection_mat.m[0] = enabled ? -sx : sx;
	vp_mat.m[0] = projection_mat.m[0];
	frustum_dirty = 1;

	// Force the next polygon to send a new header
	render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	render_state.last_index = 256;
}

vec2i_t render_res_to_size(render_resolution_t res) {
	vec2i_t ssize[2];
	ssize[0].x = 640;
	ssize[0].y = 480;

	ssize[1].x = 640;
	ssize[1].y = 360;

	return ssize[(int)res];
}

void render_set_resolution(render_resolution_t res) {
	render_set_screen_size(render_res_to_size(res));
}

void render_set_post_effect(render_post_effect_t post) {
}

vec2i_t render_size(void) {
	return screen_size;
}

static uint32_t __attribute__((aligned(32))) vp_clip_pkt[8];

void render_set_viewport(int x, int y, int w, int h) {
	int split = !(x == 0 && y == 0 && w == 640 && h == 480);

	vp_split = split;
	vp_ox = ((float)x + (float)w * 0.5f) - 320.0f;
	vp_oy = ((float)y + (float)h * 0.5f) - 240.0f;
	vp_hw = (float)w * 0.5f;
	vp_hh = (float)h * 0.5f;
	screen_size = split ? vec2i(w, h) : full_screen_size;

	// Keep the horizontal field of view, adapt the vertical one
	float sx = split ? proj_x * SPLIT_FOV_SCALE : proj_x;
	float sy = split ? sx * ((float)w / (float)h) : proj_f;
	if (mirror_enabled) {
		sx = -sx; // mirrored image, see render_set_mirror()
	}
	projection_mat.m[0] = sx;
	projection_mat.m[5] = sy;
	vp_mat.m[0] = sx;
	vp_mat.m[5] = sy;

	if (split) {
		// Hardware user clip, in 32x32 pixels tiles (inclusive end)
		vp_clip_pkt[0] = PVR_CMD_USERCLIP;
		vp_clip_pkt[1] = 0;
		vp_clip_pkt[2] = 0;
		vp_clip_pkt[3] = 0;
		vp_clip_pkt[4] = (uint32_t)(x >> 5);
		vp_clip_pkt[5] = (uint32_t)(y >> 5);
		vp_clip_pkt[6] = (uint32_t)(((x + w) >> 5) - 1);
		vp_clip_pkt[7] = (uint32_t)(((y + h) >> 5) - 1);
		pvr_prim(vp_clip_pkt, 32);
	}

	// Every polygon header has to carry the user clip mode
	vp_clip_bits = split ? ((uint32_t)PVR_USERCLIP_INSIDE << PVR_TA_CMD_USERCLIP_SHIFT) : 0;
	for (int i = 0; i < 2; i++) {
		uint32_t *hp = (uint32_t *)&chdr_notex[i];
		hp[0] = (hp[0] & ~PVR_TA_CMD_USERCLIP_MASK) | vp_clip_bits;
	}
	{
		uint32_t *hp = (uint32_t *)&hud_hdr;
		hp[0] = (hp[0] & ~PVR_TA_CMD_USERCLIP_MASK) | vp_clip_bits;
	}

	frustum_dirty = 1;

	// Force the next polygon to send a new header
	render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	render_state.last_index = 256;
}

// Step 26: what drawing an object needs to know about a view (viewport and
// camera), kept by render_view_save() so that render_view_select() can come
// back to that view without render_set_viewport() and render_set_view(). Used
// by the opaque pass of the split screen, where the objects of the scenery are
// drawn for all the views, object by object (see race_draw_split()).
typedef struct {
	mat4_t vp;            // vp_mat
	mat4_t view;          // view_mat
	uint32_t clip[8];     // user clip packet of the viewport
	float ox, oy, hw, hh; // vp_ox, vp_oy, vp_hw, vp_hh
	float px, py;         // projection_mat.m[0], m[5]
	vec2i_t size;         // screen_size
} render_view_t;
static render_view_t __attribute__((aligned(32))) render_views[4];

void render_view_save(int v) {
	// keeps the empty space before render_view_select() in .sub4 (platform_dc.c),
	// which the link would otherwise remove (unused section)
	extern char render_view_pad[];
	__asm__ __volatile__("" : : "r"(render_view_pad));
	render_view_t *s = &render_views[v];
	s->vp = vp_mat;
	s->view = view_mat;
	memcpy(s->clip, vp_clip_pkt, sizeof(s->clip));
	s->ox = vp_ox;
	s->oy = vp_oy;
	s->hw = vp_hw;
	s->hh = vp_hh;
	s->px = projection_mat.m[0];
	s->py = projection_mat.m[5];
	s->size = screen_size;
}

// Back to view v. The headers and the state of drawing do not change (same
// user clip mode, depth, mirror for all the 3D views): only the user clip of
// the viewport is sent again, and a new header before the next polygon, as
// after render_set_viewport(). In .sub4, after 1280 empty bytes (platform_dc.c).
void __attribute__((noinline, section(".sub4"))) render_view_select(int v) {
	const render_view_t *s = &render_views[v];
	vp_mat = s->vp;
	view_mat = s->view;
	vp_ox = s->ox;
	vp_oy = s->oy;
	vp_hw = s->hw;
	vp_hh = s->hh;
	projection_mat.m[0] = s->px;
	projection_mat.m[5] = s->py;
	screen_size = s->size;
	if (vp_split) {
		ta_send(s->clip, 1); // as pvr_prim(vp_clip_pkt, 32) in render_set_viewport()
	}
	frustum_dirty = 1;
	render_state.last_index = 256;
}

// once per view: apart, so that render_sphere_frustum stays small in the code cache
static void __attribute__((noinline)) frustum_update(void) {
	// M = vp_mat * view_mat, world space -> clip space (column major: the
	// element at row r, column c is m[c * 4 + r])
	float M[16];
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			float s = 0.0f;
			for (int k = 0; k < 4; k++) {
				s += vp_mat.m[k * 4 + r] * view_mat.m[c * 4 + k];
			}
			M[c * 4 + r] = s;
		}
	}

	// A point is inside when -w <= x, y, z <= w. Each plane is
	// row3 +/- rowK, normalized so that a * x + b * y + c * z + d is the
	// distance of the point to the plane (positive inside).
	static const int row_of_plane[6] = {0, 0, 1, 1, 2, 2};
	static const float sign_of_plane[6] = {1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f};
	for (int i = 0; i < 6; i++) {
		int k = row_of_plane[i];
		float sg = sign_of_plane[i];
		float a = M[0 * 4 + 3] + sg * M[0 * 4 + k];
		float b = M[1 * 4 + 3] + sg * M[1 * 4 + k];
		float c = M[2 * 4 + 3] + sg * M[2 * 4 + k];
		float d = M[3 * 4 + 3] + sg * M[3 * 4 + k];
		float len = sqrtf(a * a + b * b + c * c);
		float inv = (len > 0.0f) ? (1.0f / len) : 0.0f;
		frustum_planes[i][0] = a * inv;
		frustum_planes[i][1] = b * inv;
		frustum_planes[i][2] = c * inv;
		frustum_planes[i][3] = d * inv;
	}
	frustum_dirty = 0;
}

const float (*render_frustum_planes(void))[4] {
	if (frustum_dirty) {
		frustum_update();
	}
	return (const float (*)[4])frustum_planes;
}

int CODE_DRAW render_sphere_frustum(vec3_t center, float radius) {
	if (frustum_dirty) {
		frustum_update();
	}

	int result = 2;
	for (int i = 0; i < 6; i++) {
		float d =
			frustum_planes[i][0] * center.x +
			frustum_planes[i][1] * center.y +
			frustum_planes[i][2] * center.z +
			frustum_planes[i][3];
		if (d < -radius) {
			return 0;
		}
		if (d < radius) {
			result = 1;
		}
	}
	return result;
}

void CODE_DRAW render_set_clip_free(int enabled) {
	render_clip_free = enabled;
}

static int render_classic = 0;

void render_set_classic_path(int enabled) {
#if RENDER_STATS
	if (enabled != render_classic) {
		render_stats_reset();
	}
#endif
	render_classic = enabled;
}

int render_classic_path(void) {
	return render_classic;
}

// -----------------------------------------------------------------------------
// Diagnostic instrumentation (see render_stats.h). Compiled only when
// RENDER_STATS is not 0. None of this changes how anything is drawn.
#if RENDER_STATS
render_stats_t render_stats;
static int stats_in_track = 0;
static uint64_t stats_view_ns[RENDER_STATS_VIEWS];
static uint64_t stats_sum[STAT_FIELDS];
static uint64_t stats_sum_ns[RENDER_STATS_VIEWS];
static render_stats_t stats_shown;
static uint32_t stats_shown_us[RENDER_STATS_VIEWS];
static int stats_frames = 0;
static int stats_ready = 0;

#if RENDER_STATS & 1
#define STAT_QUAD_CALL() do { if (stats_in_track) { render_stats.quad_calls++; render_stats.xform_classic += 4; } } while (0)
#define STAT_QUAD_REJECT() do { if (stats_in_track) { render_stats.quad_rejected++; } } while (0)
#define STAT_QUAD_SENT() do { if (stats_in_track) { render_stats.quads_to_pvr++; } } while (0)
#else
#define STAT_QUAD_CALL() ((void)0)
#define STAT_QUAD_REJECT() ((void)0)
#define STAT_QUAD_SENT() ((void)0)
#endif

uint64_t render_stats_track_begin(void) {
	stats_in_track = 1;
#if RENDER_STATS & 2
	return timer_ns_gettime64();
#else
	return 0;
#endif
}

void render_stats_track_end(uint64_t start, int view) {
#if RENDER_STATS & 2
	if (view < 0 || view >= RENDER_STATS_VIEWS) {
		view = 0;
	}
	stats_view_ns[view] += timer_ns_gettime64() - start;
#else
	(void)start;
	(void)view;
#endif
	stats_in_track = 0;
}

void render_stats_frame_end(void) {
	const uint32_t *counters = (const uint32_t *)&render_stats;
	for (unsigned i = 0; i < STAT_FIELDS; i++) {
		stats_sum[i] += counters[i];
	}
	for (int v = 0; v < RENDER_STATS_VIEWS; v++) {
		stats_sum_ns[v] += stats_view_ns[v];
		stats_view_ns[v] = 0;
	}
	memset(&render_stats, 0, sizeof(render_stats));

	// average over 60 frames
	if (++stats_frames >= 60) {
		uint32_t *shown = (uint32_t *)&stats_shown;
		for (unsigned i = 0; i < STAT_FIELDS; i++) {
			shown[i] = (uint32_t)(stats_sum[i] / 60);
			stats_sum[i] = 0;
		}
		for (int v = 0; v < RENDER_STATS_VIEWS; v++) {
			stats_shown_us[v] = (uint32_t)(stats_sum_ns[v] / 60 / 1000);
			stats_sum_ns[v] = 0;
		}
		stats_frames = 0;
		stats_ready = 1;
	}
}

void render_stats_reset(void) {
	memset(&render_stats, 0, sizeof(render_stats));
	memset(stats_sum, 0, sizeof(stats_sum));
	memset(stats_sum_ns, 0, sizeof(stats_sum_ns));
	memset(stats_view_ns, 0, sizeof(stats_view_ns));
	memset(&stats_shown, 0, sizeof(stats_shown));
	memset(stats_shown_us, 0, sizeof(stats_shown_us));
	stats_frames = 0;
	stats_ready = 0;
}

int render_stats_ready(void) {
	return stats_ready;
}

const render_stats_t *render_stats_average(void) {
	return &stats_shown;
}

uint32_t render_stats_view_us(int view) {
	return stats_shown_us[view];
}
#else
#define STAT_QUAD_CALL() ((void)0)
#define STAT_QUAD_REJECT() ((void)0)
#define STAT_QUAD_SENT() ((void)0)
#endif

void render_reset_viewport(void) {
	render_set_viewport(0, 0, 640, 480);
}

// Close the opaque list and open the transparent one
void render_begin_transparent_list(void) {
	pvr_list_finish();
	pvr_list_begin(PVR_LIST_TR_POLY);
	pvr_dr_init(&dr_state);
}

void render_frame_prepare(void) {
	render_set_depth_write(true);
	render_set_depth_test(true);

	pvr_scene_begin();

	if (render_state.in_menu || render_state.in_race)
	 	pvr_list_begin(PVR_LIST_OP_POLY);
	else
		pvr_list_begin(PVR_LIST_TR_POLY);

	pvr_dr_init(&dr_state);

	pvr_set_zclip(0.000005f);
}

void render_frame_end(void) {
    pvr_list_finish();
    pvr_scene_finish();

	screen_2d_z = -1.0f;
}

void render_set_view(vec3_t pos, vec3_t angles) {
	render_set_depth_write(true);
	render_set_depth_test(true);

	view_mat = mat4_identity();

	mat4_set_translation(&view_mat, vec3(0, 0, 0));
	mat4_set_roll_pitch_yaw(&view_mat, vec3(angles.x, -angles.y + F_PI, angles.z + F_PI));
	mat4_translate(&view_mat, vec3_inv(pos));
	mat4_set_yaw_pitch_roll(&sprite_mat, vec3(-angles.x, angles.y - F_PI, 0));
	frustum_dirty = 1;

	if (mirror_now != mirror_enabled) {
		mirror_now = mirror_enabled;
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	}
}

void render_set_view_2d(void) {
	render_set_depth_test(false);
	render_set_depth_write(false);

	if (mirror_now) {
		mirror_now = 0; // the 2D drawing is never mirrored
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	}

	float near = -1;
	float far = 1;
	float left = 0;
	float right = screen_size.x;
	float bottom = screen_size.y;
	float top = 0;
	float lr = 1 / (left - right);
	float bt = 1 / (bottom - top);
	float nf = 1 / (near - far);

	mvp_mat = mat4(
		-2 * lr, 0, 0, 0,
		0, -2 * bt, 0, 0,
		0, 0, 2 * nf, 0,
		(left + right) * lr, (top + bottom) * bt, (far + near) * nf, 1);

	fast_mat_load(&mvp_mat.cols);
}

extern void fast_mat_apply(const matrix_t *mat);

void CODE_DRAW render_set_model_mat(mat4_t *m) {
	mat_load_apply(&vp_mat.cols, &view_mat.cols);
	fast_mat_apply(&m->cols);
}

void render_set_model_ident(void) {
	mat_load_apply(&vp_mat.cols, &view_mat.cols);
}

void render_set_depth_write(bool enabled) {
	if ((int)enabled != render_state.dep_en) {
		render_state.dep_en = enabled;
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	}
}

void CODE_HUD render_set_depth_test(bool enabled) {
	if ((int)enabled != render_state.test_en) {
		render_state.test_en = enabled;
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	}
}

void render_set_depth_offset(float offset) {
	; //
}

void render_set_screen_position(vec2_t pos) {
	; //
}

void CODE_DRAW render_set_blend_mode(render_blend_mode_t new_mode) {
	if (new_mode != render_state.blend_mode) {
		render_state.blend_mode = new_mode;
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
	}
}

int cull_dirty = 0;

void CODE_DRAW render_set_cull_backface(bool enabled) {
	if (enabled != render_state.cull_en) {
		render_state.cull_en = enabled;
		render_state.cur_mode = RENDER_STATEMAP(render_state.dep_en,render_state.test_en,render_state.cull_en,render_state.blend_mode);
		render_state.cull_dirty = 1;
	}
}

static float wout;
#define cliplerp(__a, __b, __t) ((__a) + (((__b) - (__a))*(__t)))

static void  __attribute__((noinline)) CODE_CLIP nearz_clip(pvr_vertex_t *v0, pvr_vertex_t *v1, pvr_vertex_t *outv, float w0, float w1) {
#if 0
	const float d0 = w0 + v0->z;
	const float d1 = w1 + v1->z;
	const float d1subd0 = d1 - d0;
	const float t = fabsf(d0 * approx_recip(d1subd0));
#else
	const float t = fabsf(v0->z * approx_recip(v1->z - v0->z));
#endif
	wout = cliplerp(w0, w1, t);
	outv->x = cliplerp(v0->x, v1->x, t);
	outv->y = cliplerp(v0->y, v1->y, t);
	outv->z = cliplerp(v0->z, v1->z, t);
	outv->u = cliplerp(v0->u, v1->u, t);
	outv->v = cliplerp(v0->v, v1->v, t);
	// these won't matter again until lighting is added
	outv->argb = v0->argb;//color_lerp(t, v0->argb, v1->argb);
//	if (v0->oargb)
//		outv->oargb = v0->oargb;//color_lerp(t, v0->oargb, v1->oargb);
}

void SetShake(float duration) {
	shakeCount = (duration / 30.0f);
}

void ShakeScreen(void) {
	if(shakeCount > 0.0f) {
		// phoboslab/wipeout-rewrite fca01a0
		float s = 0.5f * shakeCount * 45.0f;
#if RENDER_USE_FSAA
		shakex = 640.0f + rand_float(-s, s) * 2.0f;
#else
		shakex = 320.0f + rand_float(-s, s);
#endif
		shakey = 240.0f + rand_float(-s, s);

		shakeCount -= system_tick();
	}
	else {
#if RENDER_USE_FSAA
		shakex = 640.0f;
#else
		shakex = 320.0f;
#endif
		shakey = 240.0f;
		shakeCount = 0.0f;
	}
}

static inline void perspdiv(pvr_vertex_t *v, float w) {
	const float invw = approx_recip(w);
	float x = v->x * invw;
	float y = v->y * invw;

#if RENDER_USE_FSAA
	x = shakex + (640.0f * x);
#else
	x = shakex + vp_ox + (vp_hw * x);
#endif
	// 4:3 or 16:9 anamorphic
	y = shakey + vp_oy - (vp_hh * y);

	v->x = x;
	v->y = y;
	v->z = invw;
}

void render_hud_quad(uint16_t texture_index) {
	float w0,w1,w2,w3;
	screen_2d_z += 0.0005f;

	vs[0].z = screen_2d_z;
	vs[1].z = screen_2d_z;
	vs[2].z = screen_2d_z;
	vs[3].z = screen_2d_z;

	pvr_prim(&hud_hdr, sizeof(pvr_poly_hdr_t));

	mat_trans_single3_nodivw(vs[0].x, vs[0].y, vs[0].z, w0);
	mat_trans_single3_nodivw(vs[1].x, vs[1].y, vs[1].z, w1);
	mat_trans_single3_nodivw(vs[2].x, vs[2].y, vs[2].z, w2);
	mat_trans_single3_nodivw(vs[3].x, vs[3].y, vs[3].z, w3);

	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);
	perspdiv(&vs[3], w3);

	pvr_prim(&vs[0], sizeof(pvr_vertex_t) * 4);
}


// Sends the (already projected) vertices of a quad to the graphics chip
static inline __attribute__((always_inline)) void quad_send(uint16_t texture_index, int sendverts, int quad_is_pad) {
	STAT_QUAD_SENT();
	// anything but boost/item pads
	if (!quad_is_pad) {
		if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
			// ^-- both of these need to be checked at top level, not one with one nested
			render_state.last_index = texture_index;

			header_refresh(texture_index);

			hdr_send(chdr[texture_index][render_state.cull_en]);
		} else if (__builtin_expect(render_state.cull_dirty,0)) {
			hdr_send(chdr[texture_index][render_state.cull_en]);

			render_state.cull_dirty = 0;
		}

		ta_send(vs, sendverts);
	} else {
		// boost/item pads use blending to be bright enough/glow
		render_blend_mode_t prev_blend = render_state.blend_mode;
		render_state.last_index = texture_index;

		// base quad
		render_set_blend_mode(RENDER_BLEND_STUPID);

		header_refresh(texture_index);

		hdr_send(chdr[texture_index][render_state.cull_en]);

		ta_send(vs, sendverts);

		// blended quad
		render_set_blend_mode(RENDER_BLEND_SPECIAL);

		header_refresh(texture_index);

		hdr_send(chdr[texture_index][render_state.cull_en]);

		// slight offset up and toward near plane
		for (int i=0;i<sendverts;i++) {
			vs[i].y += 0.000005f;
			vs[i].z += 0.000005f;
		}

		ta_send(vs, sendverts);

		// restore blend mode that was set before any of this
		render_set_blend_mode(prev_blend);
	}
}

void  __attribute__((noinline)) CODE_HUD render_quad(uint16_t texture_index) {
	STAT_QUAD_CALL();
	// ((vs[0].z >= -w0) | ((vs[1].z >= -w1) << 1) | ((vs[2].z >= -w2) << 2) | ((vs[3].z >= -w3) << 3))
	uint32_t vismask;
	uint8_t cl0, cl1, cl2, cl3;
	float w0,w1,w2,w3,w4;

	mat_trans_single3_nodivw(vs[0].x, vs[0].y, vs[0].z, w0);
	mat_trans_single3_nodivw(vs[1].x, vs[1].y, vs[1].z, w1);
	mat_trans_single3_nodivw(vs[2].x, vs[2].y, vs[2].z, w2);
	mat_trans_single3_nodivw(vs[3].x, vs[3].y, vs[3].z, w3);

	if (__builtin_expect(render_clip_free, 0)) {
		// completely inside of the view: all 4 vertices are in front of the camera
		vismask = 15;
	} else {
		cl0 = !(vs[0].z >  w0);
		cl0 = (cl0 << 1) | !(vs[0].z < -w0);
		cl0 = (cl0 << 1) | !(vs[0].y >  w0);
		cl0 = (cl0 << 1) | !(vs[0].y < -w0);
		cl0 = (cl0 << 1) | !(vs[0].x >  w0);
		cl0 = (cl0 << 1) | !(vs[0].x < -w0);

		vismask = (cl0 & 0x10) >> 4;

		cl1 = !(vs[1].z >  w1);
		cl1 = (cl1 << 1) | !(vs[1].z < -w1);
		cl1 = (cl1 << 1) | !(vs[1].y >  w1);
		cl1 = (cl1 << 1) | !(vs[1].y < -w1);
		cl1 = (cl1 << 1) | !(vs[1].x >  w1);
		cl1 = (cl1 << 1) | !(vs[1].x < -w1);

		vismask |= (cl1 & 0x10) >> 3;

		cl2 = !(vs[2].z >  w2);
		cl2 = (cl2 << 1) | !(vs[2].z < -w2);
		cl2 = (cl2 << 1) | !(vs[2].y >  w2);
		cl2 = (cl2 << 1) | !(vs[2].y < -w2);
		cl2 = (cl2 << 1) | !(vs[2].x >  w2);
		cl2 = (cl2 << 1) | !(vs[2].x < -w2);

		vismask |= (cl2 & 0x10) >> 2;

		cl3 = !(vs[3].z >  w3);
		cl3 = (cl3 << 1) | !(vs[3].z < -w3);
		cl3 = (cl3 << 1) | !(vs[3].y >  w3);
		cl3 = (cl3 << 1) | !(vs[3].y < -w3);
		cl3 = (cl3 << 1) | !(vs[3].x >  w3);
		cl3 = (cl3 << 1) | !(vs[3].x < -w3);

		vismask |= (cl3 & 0x10) >> 1;

		if ((cl0 | cl1 | cl2 | cl3) != 0x3f) {
			STAT_QUAD_REJECT();
			return;
		}
	}

	int sendverts = 4;
	int quad_is_pad = vs[0].oargb > 2;
	vs[0].oargb = 0;

	if (vismask == 15) {
		perspdiv(&vs[3], w3);
		goto quad_sendit;
	} else {
		switch (vismask)
		{
		// quad only 0 visible
		case 1:
			sendverts = 3;
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad only 1 visible
		case 2:
			sendverts = 3;

			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[2], w1, w3);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 0 + 1 visible
		case 3:
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad only 2 visible
		case 4:
			sendverts = 3;

			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[1], w2, w3);
			w1 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 0 + 2 visible
		case 5:
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[3], w2, w3);
			w3 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 1 + 2 visible
		case 7:
			sendverts = 5;

			nearz_clip(&vs[2], &vs[3], &vs[4], w2, w3);
			w4 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;

			vs[3].flags = PVR_CMD_VERTEX;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad only 3 visible
		case 8:
			sendverts = 3;

			nearz_clip(&vs[1], &vs[3], &vs[0], w1, w3);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[2], w2, w3);
			w2 = wout;

			memcpy32(&vs[1], &vs[3], 32);
			w1 = w3;

			vs[1].flags = PVR_CMD_VERTEX;
			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 1 + 3 visible
		case 10:
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[2], w2, w3);
			w2 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 1 + 3 visible
		case 11:
			sendverts = 5;

			nearz_clip(&vs[2], &vs[3], &vs[4], w2, w3);
			w4 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[3].flags = PVR_CMD_VERTEX;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad 2 + 3 visible
		case 12:
			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[1], w1, w3);
			w1 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 2 + 3 visible
		case 13:
			sendverts = 5;

			memcpy32(&vs[4], &vs[3], 32);
			w4 = w3;

			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;

			vs[3].flags = PVR_CMD_VERTEX;
			vs[4].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad 1 + 2 + 3 visible
		case 14:
			sendverts = 5;

			memcpy32(&vs[4], &vs[2], 32);
			w4 = w2;

			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;

			vs[3].flags = PVR_CMD_VERTEX;
			vs[4].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;
		}
	}

quad_sendit:
	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);

	quad_send(texture_index, sendverts, quad_is_pad);
}

// -----------------------------------------------------------------------------
// Track quads with shared vertices
//
// The faces of the track share most of their corners (a vertex is used by 3 faces
// on average). Every vertex is transformed, tested and projected only once per
// view, and the result is reused by the other faces that need it.
//
// Step 25: one record of 32 bytes per vertex (one cache line), its position
// and its projection together (before: 20 bytes of projection in one array,
// 12 bytes of position in another, read separately). The vertices of the
// track are numbered along the track, so the faces drawn one after the other
// read records that follow each other.

typedef struct {
	float x, y, z;      // position
	float sx, sy, sz;   // projected position, valid when in front of the near plane
	uint32_t stamp;     // view for which sx, sy, sz, cl are valid
	uint32_t cl;        // inside flags of the 6 clip planes, like in render_quad
} track_vertex_t;

static track_vertex_t *track_vertices = NULL;
static uint32_t track_cache_stamp = 0;

void render_track_init(const vec3_t *vertices, int vertex_count) {
	void *p = mem_bump(sizeof(track_vertex_t) * vertex_count + 32);
	track_vertices = (track_vertex_t *)(((uintptr_t)p + 31) & ~31);
	for (int i = 0; i < vertex_count; i++) {
		track_vertex_t *t = &track_vertices[i];
		t->x = vertices[i].x;
		t->y = vertices[i].y;
		t->z = vertices[i].z;
		t->sx = t->sy = t->sz = 0;
		t->stamp = 0;
		t->cl = 0;
	}
	track_cache_stamp = 0;
}

// To be called once per view (the matrices must not change until the next call)
void render_track_begin(void) {
	track_cache_stamp++;
}

// -----------------------------------------------------------------------------
// Step 27: these functions of the scenery placed here, before those of the
// track, so that in the code cache (see CODE_DRAW) the functions of the track
// and object_draw_compact() (object.c) follow each other: object_draw_projected()
// takes their place for the ships (see CODE_PROJ in object.c).
// Split screen, objects completely in front of the near plane (see
// object_draw_projected() in object.c): every vertex is clipped and projected
// once, instead of once for each polygon that uses it, and the polygons are
// sent already projected.

// Clip code and projection of every vertex, in place: x and y become screen
// coordinates and z becomes 1/w, exactly as perspdiv() does for each polygon
// in render_quad_noxform_noclip(). The clip code has the same bits as there
// (a bit is set when the vertex is inside of that side of the view).
void CODE_DRAW render_project_vertices(vector_t *v, uint8_t *codes, int count) {
	for (int i = 0; i < count; i++) {
		const float x = v[i].x;
		const float y = v[i].y;
		const float z = v[i].z;
		const float w = v[i].w;
		uint8_t cl = !(z > w);
		cl = (cl << 1) | !(y > w);
		cl = (cl << 1) | !(y < -w);
		cl = (cl << 1) | !(x > w);
		cl = (cl << 1) | !(x < -w);
		codes[i] = cl;

		pvr_vertex_t p;
		p.x = x;
		p.y = y;
		perspdiv(&p, w);
		v[i].x = p.x;
		v[i].y = p.y;
		v[i].z = p.z;
	}
}

// Step 27: the same clip code and projection, the code written in place of w
// (an integer: the w of a projected vertex is no longer used), next to x, y
// and z: object_draw_compact() reads it in the same cache line.
typedef struct {
	float x, y, z;
	uint32_t code;
} render_coded_vertex_t;

void CODE_DRAW render_project_vertices_code(vector_t *v, int count) {
	render_coded_vertex_t *out = (render_coded_vertex_t *)v;
	for (int i = 0; i < count; i++) {
		const float x = v[i].x;
		const float y = v[i].y;
		const float z = v[i].z;
		const float w = v[i].w;
		uint32_t cl = !(z > w);
		cl = (cl << 1) | !(y > w);
		cl = (cl << 1) | !(y < -w);
		cl = (cl << 1) | !(x > w);
		cl = (cl << 1) | !(x < -w);

		pvr_vertex_t p;
		p.x = x;
		p.y = y;
		perspdiv(&p, w);
		out[i].x = p.x;
		out[i].y = p.y;
		out[i].z = p.z;
		out[i].code = cl;
	}
}

// Same header handling as render_quad_noxform_noclip()
static inline void projected_header(uint16_t texture_index) {
	int notex = (texture_index == RENDER_NO_TEXTURE);

	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(render_state.cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		render_state.cull_dirty = 0;
	}
}

// The header that sending a polygon of this texture would send, without the
// polygon: leaves the graphics chip in the state it would be in if a skipped
// back face had been sent (see object_draw_projected()).
void CODE_DRAW render_header_only(uint16_t texture_index) {
	projected_header(texture_index);
}

// The first use of a vertex in a view: transformed, tested and projected. Out
// of line: render_track_faces() stays small in the code cache (8 KB, see
// CODE_DRAW), and a vertex is only computed once per view.
static void __attribute__((noinline)) CODE_DRAW track_vertex_fill(track_vertex_t *t) {
	STAT_INC(vtx_misses);
	STAT_INC(xform_shared);
	float x = t->x;
	float y = t->y;
	float z = t->z;
	float w;
	mat_trans_single3_nodivw(x, y, z, w);

	uint32_t cl;
	if (__builtin_expect(render_clip_free, 0)) {
		// the vertex is known to be inside of the view
		cl = 0x3f;
	} else {
		cl = !(z > w);
		cl = (cl << 1) | !(z < -w);
		cl = (cl << 1) | !(y > w);
		cl = (cl << 1) | !(y < -w);
		cl = (cl << 1) | !(x > w);
		cl = (cl << 1) | !(x < -w);
	}

	if (cl & 0x10) {
		// in front of the near plane: same projection as perspdiv()
		pvr_vertex_t p;
		p.x = x;
		p.y = y;
		p.z = z;
		perspdiv(&p, w);
		t->sx = p.x;
		t->sy = p.y;
		t->sz = p.z;
	}
	t->cl = cl;
	t->stamp = track_cache_stamp;
}

static inline __attribute__((always_inline)) const track_vertex_t *track_vertex_get(int index) {
	track_vertex_t *t = &track_vertices[index];
	STAT_INC(vtx_requests);
	if (t->stamp != track_cache_stamp) {
		track_vertex_fill(t);
	}
#if RENDER_STATS & 1
	else {
		render_stats.vtx_hits++;
	}
#endif
	return t;
}

// pvr_dr_commit() without its "memory" clobber (as sq_commit() in object.c):
// this pref only reads the 32 bytes written into the store queue
static inline __attribute__((always_inline)) void track_sq_commit(uint32_t *d) {
	__asm__ __volatile__("pref @%0" : : "r"(d), "m"(*(const struct { uint32_t w[8]; } *)d));
}

// Texture coordinates of face_verts[0..3] (see track_load_faces(): the corners
// 3, 2, 0, 1 of track_uv), without and with FACE_FLIP_TEXTURE; checked when
// the track is loaded
const float render_track_u[2][4] = {{1, 0, 1, 0}, {0, 1, 0, 1}};
const float render_track_v[2][4] = {{1, 1, 0, 0}, {1, 1, 0, 0}};

// One vertex of a track face written straight into a store queue: the same 32
// bytes as face_verts[k] with the projected position (step 24), but the
// attributes come from the record of the face (step 25)
static inline __attribute__((always_inline)) void track_send(pvr_dr_state_t *st, uint32_t flags, const track_vertex_t *t, float u, float v, uint32_t argb) {
	uint32_t *d = (uint32_t *)pvr_dr_target(*st);
	float *f = (float *)d;
	d[0] = flags;
	f[1] = t->sx;
	f[2] = t->sy;
	f[3] = t->sz;
	f[4] = u;
	f[5] = v;
	d[6] = argb;
	d[7] = 0;
	track_sq_commit(d);
}

// A boost or item pad: as before, vs[] then quad_send(). Out of line (rare),
// but in .sub0 just before render_track_faces() (not static: GCC puts the
// static functions of a section first), so that it does not take the lines
// of the code cache of render_track_faces() (in .text, 19 lines in common).
void __attribute__((noinline)) CODE_DRAW track_face_pad(uint16_t texture_index, const pvr_vertex_t *face_verts,
	const track_vertex_t *t0, const track_vertex_t *t1, const track_vertex_t *t2, const track_vertex_t *t3) {
	memcpy32(vs, face_verts, 128);
	vs[0].oargb = 0;
	vs[0].x = t0->sx;
	vs[0].y = t0->sy;
	vs[0].z = t0->sz;
	vs[1].x = t1->sx;
	vs[1].y = t1->sy;
	vs[1].z = t1->sz;
	vs[2].x = t2->sx;
	vs[2].y = t2->sy;
	vs[2].z = t2->sz;
	vs[3].x = t3->sx;
	vs[3].y = t3->sy;
	vs[3].z = t3->sz;
	STAT_INC(faces_sent);
	quad_send(texture_index, 4, 1);
}

// Step 29: while the track is drawn in the opaque list (render_op 1, see
// race_draw_split), the faces that must stay in the transparent list (pads:
// their second quad is blended; faces with a texture that has transparent
// texels: f->pad 2) are not drawn but noted for their view, with the clipping
// state of their section; render_track_later_draw() draws them in the
// transparent list, at the place of the track in the order of this list.
typedef struct {
	const render_track_face_t *f;
	const pvr_vertex_t *verts;
	int clip_free;
} track_later_t;
static track_later_t track_later[RENDER_VIEWS_MAX][RENDER_TRACK_LATER_MAX];
static int track_later_len[RENDER_VIEWS_MAX];
static int track_later_view = 0;

void render_track_later_begin(int view) {
	track_later_view = view;
	track_later_len[view] = 0;
}

void render_track_later_draw(int view) {
	render_track_begin(); // the vertices projected again, for this view
	for (int i = 0; i < track_later_len[view]; i++) {
		const track_later_t *e = &track_later[view][i];
		render_set_clip_free(e->clip_free);
		render_track_faces(e->f, e->verts, 1);
	}
	render_set_clip_free(0);
}

static void __attribute__((noinline)) track_later_note(const render_track_face_t *f, const pvr_vertex_t *face_verts) {
	const int n = track_later_len[track_later_view];
	if (n < RENDER_TRACK_LATER_MAX) { // always (see track_load)
		track_later_t *e = &track_later[track_later_view][n];
		e->f = f;
		e->verts = face_verts;
		e->clip_free = render_clip_free;
		track_later_len[track_later_view] = n + 1;
	}
}

// Step 25: the faces of one section. Same tests, same headers and same bytes as
// render_track_quad() at step 24 (vs[] and render_quad() for the faces that
// cross the near plane, quad_send() for the pads), but each face is read from
// its record of 16 bytes (before: the 212 bytes of track_face_t for its
// texture, two cache lines, and its 128 bytes of face_verts, four lines). The
// record after the next one and the vertices of the next face are asked from
// memory in advance.
void CODE_DRAW render_track_faces(const render_track_face_t *f, const pvr_vertex_t *face_verts, int count) {
	const render_track_face_t *end = f + count;
	for (; f < end; f++, face_verts += 4) {
		STAT_INC(faces_in);
		if (f + 1 < end) {
			__builtin_prefetch(f + 2);
			__builtin_prefetch(&track_vertices[f[1].vidx[0]]);
			__builtin_prefetch(&track_vertices[f[1].vidx[1]]);
			__builtin_prefetch(&track_vertices[f[1].vidx[2]]);
			__builtin_prefetch(&track_vertices[f[1].vidx[3]]);
		}

		const track_vertex_t *t0 = track_vertex_get(f->vidx[0]);
		const track_vertex_t *t1 = track_vertex_get(f->vidx[1]);
		const track_vertex_t *t2 = track_vertex_get(f->vidx[2]);
		const track_vertex_t *t3 = track_vertex_get(f->vidx[3]);
		const uint16_t texture_index = f->texture;

		if (__builtin_expect(f->pad, 0) && render_op) {
			// step 29: drawn later, in the transparent list
			track_later_note(f, face_verts);
			continue;
		}

		if (!render_clip_free) {
			// completely outside of one of the planes: nothing to draw
			if ((t0->cl | t1->cl | t2->cl | t3->cl) != 0x3f) {
				STAT_INC(faces_rejected);
				continue;
			}
			// a vertex is behind the near plane: let render_quad() clip the quad
			if ((t0->cl & t1->cl & t2->cl & t3->cl & 0x10) == 0) {
				STAT_INC(faces_fallback);
				memcpy32(vs, face_verts, 128);
				render_quad(texture_index);
				continue;
			}
		}

		if (__builtin_expect(f->pad == 1, 0)) {
			// boost or item pad (a few per view)
			track_face_pad(texture_index, face_verts, t0, t1, t2, t3);
			continue;
		}

		// the same header test as quad_send()
		if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
			render_state.last_index = texture_index;
			header_refresh(texture_index);
			hdr_send(chdr[texture_index][render_state.cull_en]);
		} else if (__builtin_expect(render_state.cull_dirty, 0)) {
			hdr_send(chdr[texture_index][render_state.cull_en]);
			render_state.cull_dirty = 0;
		}
		STAT_INC(faces_sent);
		STAT_QUAD_SENT();

		const float *u = render_track_u[f->flip];
		const float *v = render_track_v[f->flip];
		const uint32_t argb = f->argb;
		pvr_dr_state_t st = dr_state;
		track_send(&st, PVR_CMD_VERTEX, t0, u[0], v[0], argb);
		track_send(&st, PVR_CMD_VERTEX, t1, u[1], v[1], argb);
		track_send(&st, PVR_CMD_VERTEX, t2, u[2], v[2], argb);
		track_send(&st, PVR_CMD_VERTEX_EOL, t3, u[3], v[3], argb);
		dr_state = st;
	}
}

#if MESURE_AUTO
// -----------------------------------------------------------------------------
// Measurements (MESURE_AUTO): the track faces drawn as at step 24, to compare.
// Its own arrays, as at step 24: the projections (20 bytes per vertex) and the
// positions (g.track.shared_vertices, 12 bytes per vertex) apart. The stamp
// of the views is shared with step 25.

typedef struct {
	float sx, sy, sz;   // projected position, valid when in front of the near plane
	uint32_t stamp;     // view for which this entry is valid
	uint32_t cl;        // inside flags of the 6 clip planes, like in render_quad
} track_vertex_cache_t;

static track_vertex_cache_t *track_cache = NULL;
static const vec3_t *track_positions = NULL;

void render_track_init_24(int vertex_count) {
	// keeps the empty space before render_track_quad() in .sub3 (platform_dc.c),
	// which the link would otherwise remove (unused section)
	extern char mesure_sub3_pad[];
	__asm__ __volatile__("" : : "r"(mesure_sub3_pad));
	track_cache = (track_vertex_cache_t *)mem_bump(sizeof(track_vertex_cache_t) * vertex_count);
	for (int i = 0; i < vertex_count; i++) {
		track_cache[i].stamp = 0;
	}
	track_positions = g.track.shared_vertices;
}

static inline track_vertex_cache_t *track_vertex(int index) {
	track_vertex_cache_t *t = &track_cache[index];
	STAT_INC(vtx_requests);
	if (t->stamp != track_cache_stamp) {
		STAT_INC(vtx_misses);
		STAT_INC(xform_shared);
		float x = track_positions[index].x;
		float y = track_positions[index].y;
		float z = track_positions[index].z;
		float w;
		mat_trans_single3_nodivw(x, y, z, w);

		uint32_t cl;
		if (__builtin_expect(render_clip_free, 0)) {
			// the vertex is known to be inside of the view
			cl = 0x3f;
		} else {
			cl = !(z > w);
			cl = (cl << 1) | !(z < -w);
			cl = (cl << 1) | !(y > w);
			cl = (cl << 1) | !(y < -w);
			cl = (cl << 1) | !(x > w);
			cl = (cl << 1) | !(x < -w);
		}

		if (cl & 0x10) {
			// in front of the near plane: same projection as perspdiv()
			pvr_vertex_t p;
			p.x = x;
			p.y = y;
			p.z = z;
			perspdiv(&p, w);
			t->sx = p.x;
			t->sy = p.y;
			t->sz = p.z;
		}
		t->cl = cl;
		t->stamp = track_cache_stamp;
	}
#if RENDER_STATS & 1
	else {
		render_stats.vtx_hits++;
	}
#endif
	return t;
}

// Step 24: one vertex of a track face written straight into a store queue,
// the same 32 bytes as vs[k] after memcpy32 and the positions (see below)
static inline __attribute__((always_inline)) void track_send_vertex(pvr_dr_state_t *st, const pvr_vertex_t *src, const track_vertex_cache_t *t, uint32_t oargb) {
	uint32_t *d = (uint32_t *)pvr_dr_target(*st);
	const uint32_t *v = (const uint32_t *)src;
	float *f = (float *)d;
	d[0] = v[0];
	f[1] = t->sx;
	f[2] = t->sy;
	f[3] = t->sz;
	d[4] = v[4];
	d[5] = v[5];
	d[6] = v[6];
	d[7] = oargb;
	track_sq_commit(d);
}

// Same result as copying the 4 vertices of the face in vs[] and calling
// render_quad(), but the 4 positions come from the shared vertices.
// vertex_indices are the shared vertices of face_verts[0..3].
// Step 24: the vertices of the faces that need no clipping (and are not boost
// or item pads) are written straight into the store queues, without being
// copied into vs[] first, then from vs[] to the graphics chip: the same
// bytes, in the same order. The data of the next face is asked in advance.
// Measurement discs only: in .sub3, after 1152 bytes left empty (platform_dc.c):
// in the code cache, it takes the place of render_track_faces() and of the
// code of the scenery, not used while the track is drawn, and not that of
// update_header(), render_set_clip_free(), track_draw(), ta_send32().
void __attribute__((section(".sub3"))) render_track_quad(uint16_t texture_index, const pvr_vertex_t *face_verts, const uint16_t *vertex_indices, int next) {
	STAT_INC(faces_in);
	if (next) {
		const char *nv = (const char *)(face_verts + 4);
		__builtin_prefetch(nv);
		__builtin_prefetch(nv + 32);
		__builtin_prefetch(nv + 64);
		__builtin_prefetch(nv + 96);
		__builtin_prefetch(&track_cache[vertex_indices[4]]);
		__builtin_prefetch(&track_cache[vertex_indices[5]]);
		__builtin_prefetch(&track_cache[vertex_indices[6]]);
		__builtin_prefetch(&track_cache[vertex_indices[7]]);
	}

	track_vertex_cache_t *t0 = track_vertex(vertex_indices[0]);
	track_vertex_cache_t *t1 = track_vertex(vertex_indices[1]);
	track_vertex_cache_t *t2 = track_vertex(vertex_indices[2]);
	track_vertex_cache_t *t3 = track_vertex(vertex_indices[3]);

	if (!render_clip_free) {
		// completely outside of one of the planes: nothing to draw
		if ((t0->cl | t1->cl | t2->cl | t3->cl) != 0x3f) {
			STAT_INC(faces_rejected);
			return;
		}
		// a vertex is behind the near plane: let render_quad() clip the quad
		if ((t0->cl & t1->cl & t2->cl & t3->cl & 0x10) == 0) {
			STAT_INC(faces_fallback);
			memcpy32(vs, face_verts, 128);
			render_quad(texture_index);
			return;
		}
	}

	int quad_is_pad = face_verts[0].oargb > 2;

	if (!quad_is_pad) {
		// the same header test as quad_send()
		if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
			render_state.last_index = texture_index;
			header_refresh(texture_index);
			hdr_send(chdr[texture_index][render_state.cull_en]);
		} else if (__builtin_expect(render_state.cull_dirty, 0)) {
			hdr_send(chdr[texture_index][render_state.cull_en]);
			render_state.cull_dirty = 0;
		}
		STAT_INC(faces_sent);
		STAT_QUAD_SENT();
		pvr_dr_state_t st = dr_state;
		track_send_vertex(&st, &face_verts[0], t0, 0);
		track_send_vertex(&st, &face_verts[1], t1, face_verts[1].oargb);
		track_send_vertex(&st, &face_verts[2], t2, face_verts[2].oargb);
		track_send_vertex(&st, &face_verts[3], t3, face_verts[3].oargb);
		dr_state = st;
		return;
	}

	memcpy32(vs, face_verts, 128);

	vs[0].oargb = 0;

	vs[0].x = t0->sx;
	vs[0].y = t0->sy;
	vs[0].z = t0->sz;
	vs[1].x = t1->sx;
	vs[1].y = t1->sy;
	vs[1].z = t1->sz;
	vs[2].x = t2->sx;
	vs[2].y = t2->sy;
	vs[2].z = t2->sz;
	vs[3].x = t3->sx;
	vs[3].y = t3->sy;
	vs[3].z = t3->sz;

	STAT_INC(faces_sent);
	quad_send(texture_index, 4, quad_is_pad);
}
#endif // MESURE_AUTO


void  __attribute__((noinline)) render_tri(uint16_t texture_index) {
	float w0,w1,w2,w3;
	uint8_t cl0, cl1, cl2;

	int notex = (texture_index == RENDER_NO_TEXTURE);

	mat_trans_single3_nodivw(vs[0].x, vs[0].y, vs[0].z, w0);
	mat_trans_single3_nodivw(vs[1].x, vs[1].y, vs[1].z, w1);
	mat_trans_single3_nodivw(vs[2].x, vs[2].y, vs[2].z, w2);

	cl0 = !(vs[0].z >  w0);
	cl0 = (cl0 << 1) | !(vs[0].z < -w0);
	cl0 = (cl0 << 1) | !(vs[0].y >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y < -w0);
	cl0 = (cl0 << 1) | !(vs[0].x >  w0);
	cl0 = (cl0 << 1) | !(vs[0].x < -w0);

	cl1 = !(vs[1].z >  w1);
	cl1 = (cl1 << 1) | !(vs[1].z < -w1);
	cl1 = (cl1 << 1) | !(vs[1].y >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y < -w1);
	cl1 = (cl1 << 1) | !(vs[1].x >  w1);
	cl1 = (cl1 << 1) | !(vs[1].x < -w1);

	cl2 = !(vs[2].z >  w2);
	cl2 = (cl2 << 1) | !(vs[2].z < -w2);
	cl2 = (cl2 << 1) | !(vs[2].y >  w2);
	cl2 = (cl2 << 1) | !(vs[2].y < -w2);
	cl2 = (cl2 << 1) | !(vs[2].x >  w2);
	cl2 = (cl2 << 1) | !(vs[2].x < -w2);

	if ((cl0 | cl1 | cl2) != 0x3f)
		return;

	uint32_t vismask = (((vs[0].z >= -w0)) | (((vs[1].z >= -w1)) << 1) | (((vs[2].z >= -w2)) << 2));
	int sendverts = 3;

	if (vismask == 7) {
		goto tri_sendit;
	} else {
		switch (vismask)
		{
		// triangle only 0 visible
		case 1:
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			break;
		// triangle only 1 visible
		case 2:
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[1], &vs[2], &vs[2], w1, w2);
			w2 = wout;

			break;
		// triangle 0 + 1 visible
		case 3:
			sendverts = 4;

			nearz_clip(&vs[1], &vs[2], &vs[3], w1, w2);
			w3 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;
			perspdiv(&vs[3], w3);

			break;
		// triangle only 2 visible
		case 4:
			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[1], &vs[2], &vs[1], w1, w2);
			w1 = wout;

			break;
		// triangle 0 + 2 visible
		case 5:
			sendverts = 4;

			nearz_clip(&vs[1], &vs[2], &vs[3], w1, w2);
			w3 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;
			perspdiv(&vs[3], w3);

			break;
		// triangle 1 + 2 visible
		case 6:
			sendverts = 4;

			memcpy32(&vs[3], &vs[2], 32);
			w3 = w2;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;
			perspdiv(&vs[3], w3);

			break;
		}
	}

tri_sendit:
	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);

	// don't do anything header-related if we're on the same texture or render mode as the last call
	render_set_blend_mode(RENDER_BLEND_NORMAL);

	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		cull_dirty = 0;
	}

	pvr_prim(vs, sendverts * 32);
}

void  __attribute__((noinline)) CODE_CLIP render_quad_noxform(uint16_t texture_index, float *w) {
	// ((vs[0].z >= -w0) | ((vs[1].z >= -w1) << 1) | ((vs[2].z >= -w2) << 2) | ((vs[3].z >= -w3) << 3))
	uint32_t vismask;
	uint8_t cl0, cl1, cl2, cl3;
	float w0,w1,w2,w3,w4;
	int notex = (texture_index == RENDER_NO_TEXTURE);

	w0 = w[0];
	w1 = w[1];
	w2 = w[2];
	w3 = w[3];

	cl0 = !(vs[0].z >  w0);
	cl0 = (cl0 << 1) | !(vs[0].z < -w0);
	cl0 = (cl0 << 1) | !(vs[0].y >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y < -w0);
	cl0 = (cl0 << 1) | !(vs[0].x >  w0);
	cl0 = (cl0 << 1) | !(vs[0].x < -w0);

	vismask = (cl0 & 0x10) >> 4;

	cl1 = !(vs[1].z >  w1);
	cl1 = (cl1 << 1) | !(vs[1].z < -w1);
	cl1 = (cl1 << 1) | !(vs[1].y >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y < -w1);
	cl1 = (cl1 << 1) | !(vs[1].x >  w1);
	cl1 = (cl1 << 1) | !(vs[1].x < -w1);

	vismask |= (cl1 & 0x10) >> 3;

	cl2 = !(vs[2].z >  w2);
	cl2 = (cl2 << 1) | !(vs[2].z < -w2);
	cl2 = (cl2 << 1) | !(vs[2].y >  w2);
	cl2 = (cl2 << 1) | !(vs[2].y < -w2);
	cl2 = (cl2 << 1) | !(vs[2].x >  w2);
	cl2 = (cl2 << 1) | !(vs[2].x < -w2);

	vismask |= (cl2 & 0x10) >> 2;

	cl3 = !(vs[3].z >  w3);
	cl3 = (cl3 << 1) | !(vs[3].z < -w3);
	cl3 = (cl3 << 1) | !(vs[3].y >  w3);
	cl3 = (cl3 << 1) | !(vs[3].y < -w3);
	cl3 = (cl3 << 1) | !(vs[3].x >  w3);
	cl3 = (cl3 << 1) | !(vs[3].x < -w3);

	vismask |= (cl3 & 0x10) >> 1;

	if ((cl0 | cl1 | cl2 | cl3) != 0x3f)
		return;

	int sendverts = 4;

	if (vismask == 15) {
		perspdiv(&vs[3], w3);
		goto quad_sendit;
	} else {
		switch (vismask)
		{
		// quad only 0 visible
		case 1:
			sendverts = 3;

			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad only 1 visible
		case 2:
			sendverts = 3;

			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[2], w1, w3);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 0 + 1 visible
		case 3:
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad only 2 visible
		case 4:
			sendverts = 3;

			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[1], w2, w3);
			w1 = wout;

			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 0 + 2 visible
		case 5:
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[3], w2, w3);
			w3 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 1 + 2 visible
		case 7:
			sendverts = 5;

			nearz_clip(&vs[2], &vs[3], &vs[4], w2, w3);
			w4 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;

			vs[3].flags = PVR_CMD_VERTEX;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad only 3 visible
		case 8:
			sendverts = 3;

			nearz_clip(&vs[1], &vs[3], &vs[0], w1, w3);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[2], w2, w3);
			w2 = wout;

			memcpy32(&vs[1], &vs[3], 32);
			w1 = w3;

			vs[1].flags = PVR_CMD_VERTEX;
			vs[2].flags = PVR_CMD_VERTEX_EOL;

			break;

		// quad 1 + 3 visible
		case 10:
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[2], &vs[3], &vs[2], w2, w3);
			w2 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 1 + 3 visible
		case 11:
			sendverts = 5;

			nearz_clip(&vs[2], &vs[3], &vs[4], w2, w3);
			w4 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[3].flags = PVR_CMD_VERTEX;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad 2 + 3 visible
		case 12:
			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[1], &vs[3], &vs[1], w1, w3);
			w1 = wout;

			perspdiv(&vs[3], w3);

			break;

		// quad 0 + 2 + 3 visible
		case 13:
			sendverts = 5;

			memcpy32(&vs[4], &vs[3], 32);
			w4 = w3;

			nearz_clip(&vs[1], &vs[3], &vs[3], w1, w3);
			w3 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;

			vs[3].flags = PVR_CMD_VERTEX;
			vs[4].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;

		// quad 1 + 2 + 3 visible
		case 14:
			sendverts = 5;

			memcpy32(&vs[4], &vs[2], 32);
			w4 = w2;

			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;

			vs[3].flags = PVR_CMD_VERTEX;
			vs[4].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);
			perspdiv(&vs[4], w4);

			break;
		}
	}

quad_sendit:
	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);

	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		cull_dirty = 0;
	}

	pvr_prim(vs, sendverts * 32);
}

void  __attribute__((noinline)) CODE_CLIP render_tri_noxform(uint16_t texture_index, float *w) {
	// ((vs[0].z >= -w0) | ((vs[1].z >= -w1) << 1) | ((vs[2].z >= -w2) << 2) | ((vs[3].z >= -w3) << 3));
	uint32_t vismask;
	uint8_t cl0, cl1, cl2;
	uint8_t pad;
	float w0,w1,w2,w3;
	int notex = (texture_index == RENDER_NO_TEXTURE);
	(void)pad;
	w0 = w[0];
	w1 = w[1];
	w2 = w[2];

	cl0 = !(vs[0].z >  w0);
	cl0 = (cl0 << 1) | !(vs[0].z < -w0);
	cl0 = (cl0 << 1) | !(vs[0].y >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y < -w0);
	cl0 = (cl0 << 1) | !(vs[0].x >  w0);
	cl0 = (cl0 << 1) | !(vs[0].x < -w0);

	vismask = (cl0 & 0x10) >> 4;

	cl1 = !(vs[1].z >  w1);
	cl1 = (cl1 << 1) | !(vs[1].z < -w1);
	cl1 = (cl1 << 1) | !(vs[1].y >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y < -w1);
	cl1 = (cl1 << 1) | !(vs[1].x >  w1);
	cl1 = (cl1 << 1) | !(vs[1].x < -w1);

	vismask |= (cl1 & 0x10) >> 3;

	cl2 = !(vs[2].z >  w2);
	cl2 = (cl2 << 1) | !(vs[2].z < -w2);
	cl2 = (cl2 << 1) | !(vs[2].y >  w2);
	cl2 = (cl2 << 1) | !(vs[2].y < -w2);
	cl2 = (cl2 << 1) | !(vs[2].x >  w2);
	cl2 = (cl2 << 1) | !(vs[2].x < -w2);

	vismask |= (cl2 & 0x10) >> 2;

	if ((cl0 | cl1 | cl2) != 0x3f)
		return;

	int sendverts = 3;

	if (vismask == 7) {
		goto tri_sendit;
	} else {
		switch (vismask)
		{
		// triangle only 0 visible
		case 1:
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			break;
		// triangle only 1 visible
		case 2:
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;
			nearz_clip(&vs[1], &vs[2], &vs[2], w1, w2);
			w2 = wout;

			break;
		// triangle 0 + 1 visible
		case 3:
			sendverts = 4;

			nearz_clip(&vs[1], &vs[2], &vs[3], w1, w2);
			w3 = wout;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);

			break;
		// triangle only 2 visible
		case 4:
			nearz_clip(&vs[0], &vs[2], &vs[0], w0, w2);
			w0 = wout;
			nearz_clip(&vs[1], &vs[2], &vs[1], w1, w2);
			w1 = wout;

			break;
		// triangle 0 + 2 visible
		case 5:
			sendverts = 4;

			nearz_clip(&vs[1], &vs[2], &vs[3], w1, w2);
			w3 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[1], w0, w1);
			w1 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);

			break;
		// triangle 1 + 2 visible
		case 6:
			sendverts = 4;

			memcpy32(&vs[3], &vs[2], 32);
			w3 = w2;
			nearz_clip(&vs[0], &vs[2], &vs[2], w0, w2);
			w2 = wout;
			nearz_clip(&vs[0], &vs[1], &vs[0], w0, w1);
			w0 = wout;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;

			perspdiv(&vs[3], w3);

			break;
		}
	}

tri_sendit:
	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);

//	render_set_blend_mode(RENDER_BLEND_NORMAL);
	if ((vs[0].argb & 0xff000000) < 0xff000000) {
		if ((vs[0].argb & 0xff000000) != 0x60000000)
			render_set_blend_mode(RENDER_BLEND_BRIGHTBRIGHT);
		else
			render_set_blend_mode(RENDER_BLEND_NORMAL);
	} else {
		render_set_blend_mode(RENDER_BLEND_NORMAL);
	}

	// don't do anything header-related if we're on the same texture or render mode as the last call
	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(render_state.cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		render_state.cull_dirty = 0;
	}

	pvr_prim(vs, sendverts * 32);
}

void __attribute__((noinline)) render_quad_noxform_noclip(uint16_t texture_index, float *w) {
	float w0,w1,w2,w3;
	uint8_t cl0, cl1, cl2, cl3;

	int notex = (texture_index == RENDER_NO_TEXTURE);

	w0 = w[0];
	w1 = w[1];
	w2 = w[2];
	w3 = w[3];

	cl0 = !(vs[0].z >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y < -w0);
	cl0 = (cl0 << 1) | !(vs[0].x >  w0);
	cl0 = (cl0 << 1) | !(vs[0].x < -w0);

	cl1 = !(vs[1].z >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y < -w1);
	cl1 = (cl1 << 1) | !(vs[1].x >  w1);
	cl1 = (cl1 << 1) | !(vs[1].x < -w1);

	cl2 = !(vs[2].z >  w2);
	cl2 = (cl2 << 1) |!(vs[2].y >  w2);
	cl2 = (cl2 << 1) | !(vs[2].y < -w2);
	cl2 = (cl2 << 1) | !(vs[2].x >  w2);
	cl2 = (cl2 << 1) | !(vs[2].x < -w2);

	cl3 = !(vs[3].z >  w3);
	cl3 = (cl3 << 1) | !(vs[3].y >  w3);
	cl3 = (cl3 << 1) | !(vs[3].y < -w3);
	cl3 = (cl3 << 1) | !(vs[3].x >  w3);
	cl3 = (cl3 << 1) | !(vs[3].x < -w3);

	if ((cl0 | cl1 | cl2 | cl3) != 0x1f)
		return;

	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);
	perspdiv(&vs[3], w3);

	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(render_state.cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		render_state.cull_dirty = 0;
	}

	pvr_prim(vs, 128);
}

void  __attribute__((noinline)) render_tri_noxform_noclip(uint16_t texture_index, float *w) {
	float w0,w1,w2;
 	uint8_t cl0, cl1, cl2;
	uint8_t pad;
	int notex = (texture_index == RENDER_NO_TEXTURE);

	(void)pad;

	w0 = w[0];
	w1 = w[1];
	w2 = w[2];

	cl0 = !(vs[0].z >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y >  w0);
	cl0 = (cl0 << 1) | !(vs[0].y < -w0);
	cl0 = (cl0 << 1) | !(vs[0].x >  w0);
	cl0 = (cl0 << 1) | !(vs[0].x < -w0);

	cl1 = !(vs[1].z >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y >  w1);
	cl1 = (cl1 << 1) | !(vs[1].y < -w1);
	cl1 = (cl1 << 1) | !(vs[1].x >  w1);
	cl1 = (cl1 << 1) | !(vs[1].x < -w1);

	cl2 = !(vs[2].z >  w2);
	cl2 = (cl2 << 1) |!(vs[2].y >  w2);
	cl2 = (cl2 << 1) | !(vs[2].y < -w2);
	cl2 = (cl2 << 1) | !(vs[2].x >  w2);
	cl2 = (cl2 << 1) | !(vs[2].x < -w2);

	if ((cl0 | cl1 | cl2) != 0x1f)
		return;

	perspdiv(&vs[0], w0);
	perspdiv(&vs[1], w1);
	perspdiv(&vs[2], w2);

//	render_set_blend_mode(RENDER_BLEND_NORMAL);
	if ((vs[0].argb & 0xff000000) < 0xff000000) {
		if ((vs[0].argb & 0xff000000) != 0x60000000)
			render_set_blend_mode(RENDER_BLEND_BRIGHTBRIGHT);
		else
			render_set_blend_mode(RENDER_BLEND_NORMAL);
	} else {
		render_set_blend_mode(RENDER_BLEND_NORMAL);
	}
	if (render_state.last_index != texture_index || render_state.cur_mode != last_mode[texture_index]) {
		// ^-- both of these need to be checked at top level, not one with one nested
		render_state.last_index = texture_index;

		header_refresh(texture_index);

		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);
	} else if (__builtin_expect(render_state.cull_dirty,0)) {
		if(__builtin_expect(notex,0))
			hdr_send(&chdr_notex[render_state.cull_en]);
		else
			hdr_send(chdr[texture_index][render_state.cull_en]);

		render_state.cull_dirty = 0;
	}

	pvr_prim(vs, 96);
}

// As render_project_vertices(), for an object that crosses the near plane
// (object_draw_mixed() in object.c): the projected vertices go to another
// array, so that the clip coordinates stay available for the polygons that
// cross the near plane. front[i] is set when the vertex is in front of the near
// plane, with the test of render_quad_noxform() and render_tri_noxform(): a
// polygon whose vertices are all in front is not clipped there, and its
// vertices get the same projection as here.
void CODE_CLIP render_project_vertices_mixed(const vector_t *in, vector_t *out, uint8_t *codes, uint8_t *front, int count) {
	for (int i = 0; i < count; i++) {
		const float x = in[i].x;
		const float y = in[i].y;
		const float z = in[i].z;
		const float w = in[i].w;
		uint8_t cl = !(z > w);
		cl = (cl << 1) | !(y > w);
		cl = (cl << 1) | !(y < -w);
		cl = (cl << 1) | !(x > w);
		cl = (cl << 1) | !(x < -w);
		codes[i] = cl;
		front[i] = !(z < -w);
		if (front[i]) {
			pvr_vertex_t p;
			p.x = x;
			p.y = y;
			perspdiv(&p, w);
			out[i].x = p.x;
			out[i].y = p.y;
			out[i].z = p.z;
		}
	}
}

// Sends vs[0..3] (a quad) or vs[0..2] (a triangle), already projected
void __attribute__((noinline)) render_quad_projected(uint16_t texture_index) {
	projected_header(texture_index);
	pvr_prim(vs, 128);
}

void __attribute__((noinline)) render_tri_projected(uint16_t texture_index) {
	projected_header(texture_index);
	pvr_prim(vs, 96);
}

void  __attribute__((noinline)) render_push_sprite(vec3_t pos, vec2i_t size, uint32_t lcol, uint16_t texture_index) {
	screen_2d_z += 0.0005f;

 	fast_mat_store(&storemat.cols);
	fast_mat_load(&sprite_mat.cols);

	// this ordering fixes the drawing of sprites without disabling culling
	vec3_t t1 = vec3_transform(vec3( size.x * 0.5f, -size.y * 0.5f, screen_2d_z));
	vec3_t t2 = vec3_transform(vec3(-size.x * 0.5f, -size.y * 0.5f, screen_2d_z));
	vec3_t t3 = vec3_transform(vec3( size.x * 0.5f,  size.y * 0.5f, screen_2d_z));
	vec3_t t4 = vec3_transform(vec3(-size.x * 0.5f,  size.y * 0.5f, screen_2d_z));
	vec3_t p1 = vec3_add(pos, t1);
	vec3_t p2 = vec3_add(pos, t2);
	vec3_t p3 = vec3_add(pos, t3);
	vec3_t p4 = vec3_add(pos, t4);

	fast_mat_load(&storemat.cols);

	render_texture_t *t = &textures[texture_index];
	float rpw = approx_recip(t->offset.x);
	float rph = approx_recip(t->offset.y);

//	vs[0].flags = PVR_CMD_VERTEX;
	vs[0].x = p1.x;
	vs[0].y = p1.y;
	vs[0].z = p1.z;
	vs[0].u = rpw;
	vs[0].v = rph;
	vs[0].argb = lcol;
	vs[0].oargb = 0;

//	vs[1].flags = PVR_CMD_VERTEX;
	vs[1].x = p2.x;
	vs[1].y = p2.y;
	vs[1].z = p2.z;
	vs[1].u = (t->size.x  - 1.0f) * rpw;
	vs[1].v = rph;
	vs[1].argb = lcol;
//	vs[1].oargb = 0;

	vs[2].flags = PVR_CMD_VERTEX;
	vs[2].x = p3.x;
	vs[2].y = p3.y;
	vs[2].z = p3.z;
	vs[2].u = rpw;
	vs[2].v = (t->size.y  - 1.0f) * rph;
	vs[2].argb = lcol;
//	vs[2].oargb = 0;

	vs[3].flags = PVR_CMD_VERTEX_EOL;
	vs[3].x = p4.x;
	vs[3].y = p4.y;
	vs[3].z = p4.z;
	vs[3].u = (t->size.x - 1.0f) * rpw;
	vs[3].v = (t->size.y - 1.0f) * rph;
	vs[3].argb = lcol;
//	vs[3].oargb = 0;

	render_quad(texture_index);
}

void CODE_HUD render_push_2d(vec2i_t pos, vec2i_t size, rgba_t color, uint16_t texture_index) {
	render_push_2d_tile(pos, vec2i(0, 0), render_texture_size(texture_index), size, color, texture_index);
}

void CODE_HUD render_push_2d_tile(vec2i_t pos, vec2i_t uv_offset, vec2i_t uv_size, vec2i_t size, rgba_t color, uint16_t texture_index) {
	vec2i_t tsize = render_texture_padsize(texture_index);
	float rpw = approx_recip((float)tsize.x);
	float rph = approx_recip((float)tsize.y);

	screen_2d_z += 0.0005f;

	uint32_t tilecol = (color.a << 24) | (color.r << 16) | (color.g << 8) | (color.b);

//	vs[0].flags = PVR_CMD_VERTEX;
	vs[0].x = pos.x;
	vs[0].y = pos.y;
	vs[0].z = screen_2d_z;
	vs[0].u = (uv_offset.x) * rpw;
	vs[0].v = (uv_offset.y) * rph;
	vs[0].argb = tilecol;
	vs[0].oargb = 0;

//	vs[1].flags = PVR_CMD_VERTEX;
	vs[1].x = pos.x + size.x;
	vs[1].y = pos.y;
	vs[1].z = screen_2d_z;
	vs[1].u = (uv_offset.x + uv_size.x) * rpw;
	vs[1].v = (uv_offset.y) * rph;
	vs[1].argb = tilecol;
//	vs[1].oargb = 0;

	vs[2].flags = PVR_CMD_VERTEX;
	vs[2].x = pos.x;
	vs[2].y = pos.y + size.y;
	vs[2].z = screen_2d_z;
	vs[2].u = (uv_offset.x) * rpw;
	vs[2].v = (uv_offset.y + uv_size.y) * rph;
	vs[2].argb = tilecol;
//	vs[2].oargb = 0;

	vs[3].flags = PVR_CMD_VERTEX_EOL;
	vs[3].x = pos.x + size.x;
	vs[3].y = pos.y + size.y;
	vs[3].z = screen_2d_z;
	vs[3].u = (uv_offset.x + uv_size.x) * rpw;
	vs[3].v = (uv_offset.y + uv_size.y) * rph;
	vs[3].argb = tilecol;
//	vs[3].oargb = 0;

	render_quad(texture_index);
}

#include "platform.h"

extern int is_sky;

uint16_t render_texture_create(uint32_t tw, uint32_t th, uint16_t *pixels) {
	uint16_t texture_index = textures_len++;

	// step 22: any transparent texel (alpha bit 0)?
	if (texture_index < TEXTURES_MAX) {
		texture_transparent[texture_index] = 0;
		if (pixels) {
			for (uint32_t i = 0; i < tw * th; i++) {
				if (!(pixels[i] & 0x8000)) {
					texture_transparent[texture_index] = 1;
					break;
				}
			}
		}
	}

	if (texture_index != 0) {
		int wp2 = np2(tw);
		int hp2 = np2(th);

		if (tw == 0 || th == 0) {
			// this is the ring and something else possibly on the stopwatch model
			// 0x1 texture
			tw = 8;
			th = 8;
			goto theelse;
//
//			goto createbail;
		} else {
			if (g.race_class == RACE_CLASS_VENOM && g.circut == CIRCUT_TERRAMAX && texture_index == 0x88) {
				uint32_t dcpad_size;
				ptrs[texture_index] = alloc_malloc(NULL, wp2 * hp2 * 2);
				// if we ran out of VRAM (we don't, but if we did), handle it by just using color poly header
				if (ptrs[texture_index == 0])
					goto createbail;

				textures[texture_index] = (render_texture_t){ {wp2, hp2}, {tw, th} };

				void *objdata = platform_load_asset("wipeout/common/sonic.raw", &dcpad_size);
				pvr_txr_load(objdata, ptrs[texture_index], 128*64*2);
				mem_temp_free(objdata);
			} else {
theelse:
				uint16_t *tmpstore = (uint16_t *)mem_temp_alloc(sizeof(uint16_t)*wp2*hp2);

				// there's something weird with textures of the bottom of the right wing of every ship
				// u,v issue of some kind
				// i dont really know what is going on there, but this is a color that doesnt look ridiculous
				// for any of those contexts
				for (int i = 0; i < wp2 * hp2; i++) {
					if (texture_index == 0x21)
						tmpstore[i] = 0xBDEF;
					else
						tmpstore[i] = 0;
				}

				ptrs[texture_index] = alloc_malloc(NULL, wp2 * hp2 * 2);
				// if we ran out of VRAM (we don't, but if we did), handle it by just using color poly header
				if (ptrs[texture_index == 0])
					goto createbail;

				textures[texture_index] = (render_texture_t){ {wp2, hp2}, {tw, th} };

				if (!is_sky)  {
					// copy source texture into larger pow2-padded texture
					for (uint32_t y = 0; y < th; y++)
						for(uint32_t x = 0; x < tw; x++)
							tmpstore[(y*wp2) + x] = pixels[(y*tw) + x];
					// pad horizontal space with repeated texture columns
					for (uint32_t y = 0; y < th; y++)
						for (uint32_t x = tw; x < wp2; x++)
							tmpstore[(y*wp2) + x] = tmpstore[(y*wp2) + (x-tw)];
					// pad vertical space with repeated texture rows
					for (uint32_t y = th; y < hp2; y++)
						for (uint32_t x = 0; x < wp2; x++)
							tmpstore[(y*wp2) + x] = tmpstore[((y-th)*wp2) + x];
				} else {
					// copy source texture into larger pow2-padded texture
					for (uint32_t y = 0; y < th; y++)
						for(uint32_t x = 0; x < tw; x++)
							tmpstore[(y*wp2) + x] = pixels[(y*tw) + x];

					// move some columns over and copy some
					// this mostly gets filtered skies to match unfiltered
					// Rapier Karbonis still has lines. those are present on PSX also
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+4] = tmpstore[(y*wp2)+3];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+3] = tmpstore[(y*wp2)+2];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+2] = tmpstore[(y*wp2)+1];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+1] = tmpstore[(y*wp2)];

					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+(tw-4)] = tmpstore[(y*wp2)+(tw-3)];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+(tw-3)] = tmpstore[(y*wp2)+(tw-2)];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+(tw-2)] = tmpstore[(y*wp2)+1];
					for (uint32_t y = 0; y < th; y++)
						tmpstore[(y*wp2)+(tw-1)] = tmpstore[(y*wp2)];
				}

				pvr_txr_load_ex(tmpstore, ptrs[texture_index], wp2, hp2, PVR_TXRLOAD_16BPP);
				mem_temp_free(tmpstore);
			}
		}
	}

	compile_header(texture_index);

createbail:
	if (ptrs[texture_index] == 0) {
		chdr[texture_index][0] = &chdr_notex[0];
		chdr[texture_index][1] = &chdr_notex[1];
	}

	return texture_index;
}

vec2i_t CODE_HUD render_texture_size(uint16_t texture_index) {
	return textures[texture_index].size;
}

vec2i_t render_texture_padsize(uint16_t texture_index) {
	return textures[texture_index].offset;
}

void render_texture_replace_pixels(int16_t texture_index, uint16_t *pixels) {
	; // only used by pl_mpeg for intro video
}

uint16_t render_textures_len(void) {
	return textures_len;
}

void render_textures_reset(uint16_t len) {
	for (uint16_t curlen = len;curlen<textures_len;curlen++) {
		if (ptrs[curlen]) {
			alloc_free(NULL, ptrs[curlen]);
			ptrs[curlen] = 0;

			free(chdr[curlen][0]);
			chdr[curlen][0] = NULL;
			chdr[curlen][1] = NULL;
		}

		last_mode[curlen] = 0xff; // step 25: no mode
		OGNOFILT[curlen] = 0;
	}

	textures_len = len;

	for (int i=1;i<len;i++) {
		if (!OGNOFILT[i]) {
			uint32_t *hp = (uint32_t *)chdr[i][0];
			uint32_t header2;
			header2 = hp[2];
			header2 = (header2 & ~PVR_TA_PM2_FILTER_MASK) | ((save.filter * 2) << PVR_TA_PM2_FILTER_SHIFT);
			hp[2] = header2;
			hp = (uint32_t *)chdr[i][1];
			header2 = hp[2];
			header2 = (header2 & ~PVR_TA_PM2_FILTER_MASK) | ((save.filter * 2) << PVR_TA_PM2_FILTER_SHIFT);
			hp[2] = header2;
		}
	}

	// Clear completely and recreate the default white texture
	if (len == 0) {
		uint16_t white_pixels[4] = {0xffff, 0xffff, 0xffff, 0xffff};
		RENDER_NO_TEXTURE = render_texture_create(2, 2, white_pixels);
		return;
	}
}

void render_textures_dump(const char *path) {
	; //
}
