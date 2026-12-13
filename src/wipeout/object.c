#include "../types.h"
#include "../mem.h"
#include "../render.h"
#include "../utils.h"
#include "../platform.h"

#include "object.h"
#include "track.h"
#include "ship.h"
#include "weapon.h"
#include "droid.h"
#include "camera.h"
#include "object.h"
#include "scene.h"
#include "hud.h"
#include "object.h"

#include "game.h"

#include <kos.h>
#include <string.h>

static float __attribute__((aligned(32))) w[4];
extern pvr_vertex_t vs[5];

// try to promote spatial locality for accessing these pointers
// reading one of the two pointers was missing the cache every time
// not dereferencing, just loading the pointer to begin with
typedef struct other_state {
	float *ws;
	pvr_vertex_t *evs;
} other_state_t;

static other_state_t vars;

static void object_find_strip_pairs(Object *object);

Object *objects_load(char *name, texture_list_t tl) {
	vars.ws = &w[0];
	vars.evs = &vs[0];

	uint32_t __attribute__((aligned(32))) p = 0;
	uint32_t length = 0;
	uint8_t *bytes = platform_load_asset(name, &length);
	if (!bytes) {
		die("Failed to load file %s\n", name);
	}

	// because of padding, start of objectList is not actually this position
	// but this is where allocator needs to "unwind" to
	void *mark_it = mem_mark();
	(void)mark_it;

	Object *objectList = NULL;
	Object *prevObject = NULL;

	while (p < length) {
		char name[16];
		void *o = mem_bump(sizeof(Object) + 32);
		Object *object = (Object *)(((uintptr_t)o + 31) & ~31);

		if (p == 0) objectList = object;

		if (prevObject) {
			prevObject->next = object;
		}
		prevObject = object;

		for (int i = 0; i < 16; i++) {
			name[i] = get_i8(bytes, &p);
		}

		if (str_starts_with(name, "start")) {
			object->extent = OBJNAME_START;
		} else if (str_starts_with(name, "redl")) {
			object->extent = OBJNAME_REDL;
		} else if (str_starts_with(name, "donkey")) {
			object->extent = OBJNAME_DONKEY;
		} else if (str_starts_with(name, "lostad")) {
			object->extent = OBJNAME_LOSTAD;
		} else if (str_starts_with(name, "stad_")) {
			object->extent = OBJNAME_STAD_;
		} else if (str_starts_with(name, "newstad_")) {
			object->extent = OBJNAME_NEWSTAD_;
		} else {
			object->extent = OBJNAME_ERROR;
		}
		void *om = mem_bump(sizeof(mat4_t) + 32);
		object->mat = (mat4_t *)(((uintptr_t)om + 31) & ~31);
		object->mat->cols[0][0] = object->mat->cols[1][1] = object->mat->cols[2][2] = object->mat->cols[3][3] = 1.0f;

		object->vertices_len = get_i16(bytes, &p); p += 2;
		object->vertices = NULL; get_i32(bytes, &p);
		object->normals_len = get_i16(bytes, &p); p += 2;
		object->normals = NULL; get_i32(bytes, &p);
		object->primitives_len = get_i16(bytes, &p); p += 2;
		object->primitives = NULL; get_i32(bytes, &p);
		get_i32(bytes, &p);
		get_i32(bytes, &p);
		get_i32(bytes, &p); // Skeleton ref
		/* object->extent = */ get_i32(bytes, &p);
		object->flags = get_i16(bytes, &p); p += 2;
		object->next = NULL; get_i32(bytes, &p);

		p += 3 * 3 * 2; // relative rot matrix
		p += 2; // padding

		object->origin.x = get_i32(bytes, &p);
		object->origin.y = get_i32(bytes, &p);
		object->origin.z = get_i32(bytes, &p);

		p += 3 * 3 * 2; // absolute rot matrix
		p += 2; // padding
		p += 3 * 4; // absolute translation matrix
		p += 2; // skeleton update flag
		p += 2; // padding
		p += 4; // skeleton super
		p += 4; // skeleton sub
		p += 4; // skeleton next

		object->radius = 0;

		void *ov = mem_bump((object->vertices_len * sizeof(vector_t))+32);
		object->vertices = (vector_t *)(((uintptr_t)ov + 31) & ~31);

		void *ox = mem_bump((object->vertices_len * sizeof(vector_t))+32);
		object->xform = (vector_t *)(((uintptr_t)ox + 31) & ~31);

		for (int i = 0; i < object->vertices_len; i++) {
			object->vertices[i].x = get_i16(bytes, &p);
			object->vertices[i].y = get_i16(bytes, &p);
			object->vertices[i].z = get_i16(bytes, &p);
			object->vertices[i].w = 1;
			p += 2; // padding
// two different ways to get a radius
#if 1
			if (fabsf(object->vertices[i].x) > object->radius) {
				object->radius = fabsf(object->vertices[i].x);
			}
			if (fabsf(object->vertices[i].y) > object->radius) {
				object->radius = fabsf(object->vertices[i].y);
			}
			if (fabsf(object->vertices[i].z) > object->radius) {
				object->radius = fabsf(object->vertices[i].z);
			}
#else
			vec3_t ovec = vec3(object->vertices[i].x, object->vertices[i].y, object->vertices[i].z);
			float r0 = vec3_len(ovec);//object->vertices[i]);
			if (r0 > object->radius) object->radius = r0;
#endif
		}

		object->normals = mem_bump(object->normals_len * sizeof(vec3_t));
		for (int i = 0; i < object->normals_len; i++) {
			object->normals[i].x = get_i16(bytes, &p);
			object->normals[i].y = get_i16(bytes, &p);
			object->normals[i].z = get_i16(bytes, &p);
			p += 2; // padding
		}
		float pw,ph;
		vec2i_t tsize;

		// end of last memory bump, used to rewind to beginning of primitives
		uint32_t p_at_first_prim = p;
		object->primitives = mem_mark();

		// skipping the engine exhaust this time
		for (int i = 0; i < object->primitives_len; i++) {
			Prm prm;
			int16_t prm_type = get_i16(bytes, &p);
			int16_t prm_flag = get_i16(bytes, &p);

			switch (prm_type) {
			case PRM_TYPE_F3:
				prm.ptr = mem_bump(sizeof(F3));
				prm.f3->type = prm_type;
				prm.f3->flag = prm_flag;
				prm.f3->coords[0] = get_i16(bytes, &p);
				prm.f3->coords[1] = get_i16(bytes, &p);
				prm.f3->coords[2] = get_i16(bytes, &p);
				prm.f3->pad1 = get_i16(bytes, &p);
				// untextured polys use normal r,g,b range of 0-255
				// where 255 is full bright, unlike textured polys
				prm.f3->color = notex_argb_from_u32(get_u32(bytes, &p));
				break;

			case PRM_TYPE_F4:
				prm.ptr = mem_bump(sizeof(F4));
				prm.f4->type = prm_type;
				prm.f4->flag = prm_flag;
				prm.f4->coords[0] = get_i16(bytes, &p);
				prm.f4->coords[1] = get_i16(bytes, &p);
				prm.f4->coords[2] = get_i16(bytes, &p);
				prm.f4->coords[3] = get_i16(bytes, &p);
				// untextured polys use normal r,g,b range of 0-255
				// where 255 is full bright, unlike textured polys
				prm.f4->color = notex_argb_from_u32(get_u32(bytes, &p));
				break;

			case PRM_TYPE_FT3:
				if (flags_is(prm_flag, PRM_SHIP_ENGINE)) {
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);

					get_u16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i16(bytes, &p);
					get_u32(bytes, &p);
				} else {
					prm.ptr = mem_bump(sizeof(FT3));
					prm.ft3->type = prm_type;
					prm.ft3->flag = prm_flag;
					prm.ft3->coords[0] = get_i16(bytes, &p);
					prm.ft3->coords[1] = get_i16(bytes, &p);
					prm.ft3->coords[2] = get_i16(bytes, &p);

					prm.ft3->texture = texture_from_list(tl, get_u16(bytes, &p));
					prm.ft3->cba = get_i16(bytes, &p);
					prm.ft3->tsb = get_i16(bytes, &p);
					prm.ft3->u0 = get_i8(bytes, &p);
					prm.ft3->v0 = get_i8(bytes, &p);
					prm.ft3->u1 = get_i8(bytes, &p);
					prm.ft3->v1 = get_i8(bytes, &p);
					prm.ft3->u2 = get_i8(bytes, &p);
					prm.ft3->v2 = get_i8(bytes, &p);

					prm.ft3->pad1 = 0;
					get_i16(bytes, &p); // was pad1
					prm.ft3->color = argb_from_u32(get_u32(bytes, &p));

					tsize = render_texture_padsize(prm.ft3->texture);
					pw = 1.0f / (float)tsize.x;
					ph = 1.0f / (float)tsize.y;
					prm.ft3->u[0] = (float)prm.ft3->u0 * pw;
					prm.ft3->v[0] = (float)prm.ft3->v0 * ph;
					prm.ft3->u[1] = (float)prm.ft3->u1 * pw;
					prm.ft3->v[1] = (float)prm.ft3->v1 * ph;
					prm.ft3->u[2] = (float)prm.ft3->u2 * pw;
					prm.ft3->v[2] = (float)prm.ft3->v2 * ph;
				}
				break;

			case PRM_TYPE_FT4:
				prm.ptr = mem_bump(sizeof(FT4));
				prm.ft4->type = prm_type;
				prm.ft4->flag = prm_flag;
				prm.ft4->coords[0] = get_i16(bytes, &p);
				prm.ft4->coords[1] = get_i16(bytes, &p);
				prm.ft4->coords[2] = get_i16(bytes, &p);
				prm.ft4->coords[3] = get_i16(bytes, &p);

				prm.ft4->texture = texture_from_list(tl, get_u16(bytes, &p));
				prm.ft4->cba = get_i16(bytes, &p);
				prm.ft4->tsb = get_i16(bytes, &p);
				prm.ft4->u0 = get_i8(bytes, &p);
				prm.ft4->v0 = get_i8(bytes, &p);
				prm.ft4->u1 = get_i8(bytes, &p);
				prm.ft4->v1 = get_i8(bytes, &p);
				prm.ft4->u2 = get_i8(bytes, &p);
				prm.ft4->v2 = get_i8(bytes, &p);
				prm.ft4->u3 = get_i8(bytes, &p);
				prm.ft4->v3 = get_i8(bytes, &p);
				prm.ft4->pad1 = get_i16(bytes, &p);
				prm.ft4->color = argb_from_u32(get_u32(bytes, &p));

				tsize = render_texture_padsize(prm.ft4->texture);
				pw = 1.0f / (float)tsize.x;
				ph = 1.0f / (float)tsize.y;
				prm.ft4->u[0] = (float)prm.ft4->u0 * pw;
				prm.ft4->v[0] = (float)prm.ft4->v0 * ph;
				prm.ft4->u[1] = (float)prm.ft4->u1 * pw;
				prm.ft4->v[1] = (float)prm.ft4->v1 * ph;
				prm.ft4->u[2] = (float)prm.ft4->u2 * pw;
				prm.ft4->v[2] = (float)prm.ft4->v2 * ph;
				prm.ft4->u[3] = (float)prm.ft4->u3 * pw;
				prm.ft4->v[3] = (float)prm.ft4->v3 * ph;
				break;

			case PRM_TYPE_G3:
				prm.ptr = mem_bump(sizeof(G3));
				prm.g3->type = prm_type;
				prm.g3->flag = prm_flag;
				prm.g3->coords[0] = get_i16(bytes, &p);
				prm.g3->coords[1] = get_i16(bytes, &p);
				prm.g3->coords[2] = get_i16(bytes, &p);
				prm.g3->pad1 = get_i16(bytes, &p);
				// untextured polys use normal r,g,b range of 0-255
				// where 255 is full bright, unlike textured polys
				prm.g3->color[0] = notex_argb_from_u32(get_u32(bytes, &p));
				prm.g3->color[1] = notex_argb_from_u32(get_u32(bytes, &p));
				prm.g3->color[2] = notex_argb_from_u32(get_u32(bytes, &p));
				break;

			case PRM_TYPE_G4:
				prm.ptr = mem_bump(sizeof(G4));
				prm.g4->type = prm_type;
				prm.g4->flag = prm_flag;
				prm.g4->coords[0] = get_i16(bytes, &p);
				prm.g4->coords[1] = get_i16(bytes, &p);
				prm.g4->coords[2] = get_i16(bytes, &p);
				prm.g4->coords[3] = get_i16(bytes, &p);
				// untextured polys use normal r,g,b range of 0-255
				// where 255 is full bright, unlike textured polys
				prm.g4->color[0] = notex_argb_from_u32(get_u32(bytes, &p));
				prm.g4->color[1] = notex_argb_from_u32(get_u32(bytes, &p));
				prm.g4->color[2] = notex_argb_from_u32(get_u32(bytes, &p));
				prm.g4->color[3] = notex_argb_from_u32(get_u32(bytes, &p));
				break;

			case PRM_TYPE_GT3:
				if (flags_is(prm_flag, PRM_SHIP_ENGINE)) {
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);

					get_u16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i16(bytes, &p);
					get_u32(bytes, &p);
					get_u32(bytes, &p);
					get_u32(bytes, &p);
				} else {
					prm.ptr = mem_bump(sizeof(GT3));
					prm.gt3->type = prm_type;
					prm.gt3->flag = prm_flag;
					prm.gt3->coords[0] = get_i16(bytes, &p);
					prm.gt3->coords[1] = get_i16(bytes, &p);
					prm.gt3->coords[2] = get_i16(bytes, &p);

					prm.gt3->texture = texture_from_list(tl, get_u16(bytes, &p));
					prm.gt3->cba = get_i16(bytes, &p);
					prm.gt3->tsb = get_i16(bytes, &p);
					prm.gt3->u0 = get_i8(bytes, &p);
					prm.gt3->v0 = get_i8(bytes, &p);
					prm.gt3->u1 = get_i8(bytes, &p);
					prm.gt3->v1 = get_i8(bytes, &p);
					prm.gt3->u2 = get_i8(bytes, &p);
					prm.gt3->v2 = get_i8(bytes, &p);
					prm.gt3->pad1 = 0;
					get_i16(bytes, &p); // was pad1
					prm.gt3->color[0] = argb_from_u32(get_u32(bytes, &p));
					prm.gt3->color[1] = argb_from_u32(get_u32(bytes, &p));
					prm.gt3->color[2] = argb_from_u32(get_u32(bytes, &p));

					tsize = render_texture_padsize(prm.gt3->texture);
					pw = 1.0f / (float)tsize.x;
					ph = 1.0f / (float)tsize.y;
					prm.gt3->u[0] = (float)prm.gt3->u0 * pw;
					prm.gt3->v[0] = (float)prm.gt3->v0 * ph;
					prm.gt3->u[1] = (float)prm.gt3->u1 * pw;
					prm.gt3->v[1] = (float)prm.gt3->v1 * ph;
					prm.gt3->u[2] = (float)prm.gt3->u2 * pw;
					prm.gt3->v[2] = (float)prm.gt3->v2 * ph;
				}
				break;

			case PRM_TYPE_GT4:
				prm.ptr = mem_bump(sizeof(GT4));
				prm.gt4->type = prm_type;
				prm.gt4->flag = prm_flag;
				prm.gt4->coords[0] = get_i16(bytes, &p);
				prm.gt4->coords[1] = get_i16(bytes, &p);
				prm.gt4->coords[2] = get_i16(bytes, &p);
				prm.gt4->coords[3] = get_i16(bytes, &p);

				prm.gt4->texture = texture_from_list(tl, get_u16(bytes, &p));
				prm.gt4->cba = get_i16(bytes, &p);
				prm.gt4->tsb = get_i16(bytes, &p);
				prm.gt4->u0 = get_i8(bytes, &p);
				prm.gt4->v0 = get_i8(bytes, &p);
				prm.gt4->u1 = get_i8(bytes, &p);
				prm.gt4->v1 = get_i8(bytes, &p);
				prm.gt4->u2 = get_i8(bytes, &p);
				prm.gt4->v2 = get_i8(bytes, &p);
				prm.gt4->u3 = get_i8(bytes, &p);
				prm.gt4->v3 = get_i8(bytes, &p);
				prm.gt4->pad1 = get_i16(bytes, &p);
				prm.gt4->color[0] = argb_from_u32(get_u32(bytes, &p));
				prm.gt4->color[1] = argb_from_u32(get_u32(bytes, &p));
				prm.gt4->color[2] = argb_from_u32(get_u32(bytes, &p));
				prm.gt4->color[3] = argb_from_u32(get_u32(bytes, &p));

				tsize = render_texture_padsize(prm.gt4->texture);
				pw = 1.0f / (float)tsize.x;
				ph = 1.0f / (float)tsize.y;
				prm.gt4->u[0] = (float)prm.gt4->u0 * pw;
				prm.gt4->v[0] = (float)prm.gt4->v0 * ph;
				prm.gt4->u[1] = (float)prm.gt4->u1 * pw;
				prm.gt4->v[1] = (float)prm.gt4->v1 * ph;
				prm.gt4->u[2] = (float)prm.gt4->u2 * pw;
				prm.gt4->v[2] = (float)prm.gt4->v2 * ph;
				prm.gt4->u[3] = (float)prm.gt4->u3 * pw;
				prm.gt4->v[3] = (float)prm.gt4->v3 * ph;
				break;

			case PRM_TYPE_TSPR:
			case PRM_TYPE_BSPR:
				prm.ptr = mem_bump(sizeof(SPR));
				prm.spr->type = prm_type;
				prm.spr->flag = prm_flag;
				prm.spr->coord = get_i16(bytes, &p);
				prm.spr->width = get_i16(bytes, &p);
				prm.spr->height = get_i16(bytes, &p);
				prm.spr->texture = texture_from_list(tl, get_i16(bytes, &p));
				prm.spr->color = argb_from_u32(get_u32(bytes, &p));
				break;

			default:
				die("bad primitive type %x \n", prm_type);
			} // switch
		} // each prim

		// adding just the engine exhaust this time
		p = p_at_first_prim;
		for (int i = 0; i < object->primitives_len; i++) {
			Prm prm;
			int16_t prm_type = get_i16(bytes, &p);
			int16_t prm_flag = get_i16(bytes, &p);
			switch (prm_type) {
			case PRM_TYPE_F3:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_F4:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_FT3:
				if (flags_is(prm_flag, PRM_SHIP_ENGINE)) {
					prm.ptr = mem_bump(sizeof(FT3));
					prm.ft3->type = prm_type;
					prm.ft3->flag = prm_flag;
					prm.ft3->coords[0] = get_i16(bytes, &p);
					prm.ft3->coords[1] = get_i16(bytes, &p);
					prm.ft3->coords[2] = get_i16(bytes, &p);

					prm.ft3->texture = texture_from_list(tl, get_u16(bytes, &p));
					prm.ft3->cba = get_i16(bytes, &p);
					prm.ft3->tsb = get_i16(bytes, &p);
					prm.ft3->u0 = get_i8(bytes, &p);
					prm.ft3->v0 = get_i8(bytes, &p);
					prm.ft3->u1 = get_i8(bytes, &p);
					prm.ft3->v1 = get_i8(bytes, &p);
					prm.ft3->u2 = get_i8(bytes, &p);
					prm.ft3->v2 = get_i8(bytes, &p);

					prm.ft3->pad1 = 0;
					get_i16(bytes, &p); // was pad1
					// engine colors are 25% of what they should be
					prm.ft3->color = eng_argb_from_u32(get_u32(bytes, &p));

					tsize = render_texture_padsize(prm.ft3->texture);
					pw = 1.0f / (float)tsize.x;
					ph = 1.0f / (float)tsize.y;
					prm.ft3->u[0] = (float)prm.ft3->u0 * pw;
					prm.ft3->v[0] = (float)prm.ft3->v0 * ph;
					prm.ft3->u[1] = (float)prm.ft3->u1 * pw;
					prm.ft3->v[1] = (float)prm.ft3->v1 * ph;
					prm.ft3->u[2] = (float)prm.ft3->u2 * pw;
					prm.ft3->v[2] = (float)prm.ft3->v2 * ph;
				} else {
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);

					get_u16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i16(bytes, &p);
					get_u32(bytes, &p);
				}
				break;

			case PRM_TYPE_FT4:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);

				get_u16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_G3:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_G4:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_GT3:
				if (flags_is(prm_flag, PRM_SHIP_ENGINE)) {
					prm.ptr = mem_bump(sizeof(GT3));
					prm.gt3->type = prm_type;
					prm.gt3->flag = prm_flag;
					prm.gt3->coords[0] = get_i16(bytes, &p);
					prm.gt3->coords[1] = get_i16(bytes, &p);
					prm.gt3->coords[2] = get_i16(bytes, &p);

					prm.gt3->texture = texture_from_list(tl, get_u16(bytes, &p));
					prm.gt3->cba = get_i16(bytes, &p);
					prm.gt3->tsb = get_i16(bytes, &p);
					prm.gt3->u0 = get_i8(bytes, &p);
					prm.gt3->v0 = get_i8(bytes, &p);
					prm.gt3->u1 = get_i8(bytes, &p);
					prm.gt3->v1 = get_i8(bytes, &p);
					prm.gt3->u2 = get_i8(bytes, &p);
					prm.gt3->v2 = get_i8(bytes, &p);
					prm.gt3->pad1 = 0;
					get_i16(bytes, &p); // was pad1
					// engine colors are 25% of what they should be
					prm.gt3->color[0] = eng_argb_from_u32(get_u32(bytes, &p));
					prm.gt3->color[1] = eng_argb_from_u32(get_u32(bytes, &p));
					prm.gt3->color[2] = eng_argb_from_u32(get_u32(bytes, &p));

					tsize = render_texture_padsize(prm.gt3->texture);
					pw = 1.0f / (float)tsize.x;
					ph = 1.0f / (float)tsize.y;
					prm.gt3->u[0] = (float)prm.gt3->u0 * pw;
					prm.gt3->v[0] = (float)prm.gt3->v0 * ph;
					prm.gt3->u[1] = (float)prm.gt3->u1 * pw;
					prm.gt3->v[1] = (float)prm.gt3->v1 * ph;
					prm.gt3->u[2] = (float)prm.gt3->u2 * pw;
					prm.gt3->v[2] = (float)prm.gt3->v2 * ph;
				} else {
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);

					get_u16(bytes, &p);
					get_i16(bytes, &p);
					get_i16(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i8(bytes, &p);
					get_i16(bytes, &p);
					get_u32(bytes, &p);
					get_u32(bytes, &p);
					get_u32(bytes, &p);
				}
				break;

			case PRM_TYPE_GT4:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);

				get_u16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i8(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				get_u32(bytes, &p);
				break;

			case PRM_TYPE_TSPR:
			case PRM_TYPE_BSPR:
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_i16(bytes, &p);
				get_u32(bytes, &p);
				break;

			default:
				die("bad primitive type %x \n", prm_type);
			} // switch
		} // each prim

		object_find_strip_pairs(object);
	} // each object

	mem_temp_free(bytes);
	return objectList;
}





struct SortedSprite_s {
	uint8_t *ptr;
	vector_t *vertex;
	mat4_t *mat;
	uint32_t pad;
};

struct SortedSprite_s __attribute__((aligned(32))) sprs[256];

int sprites_to_draw = 0;
int max_sprites_to_draw = 0;
void draw_all_sprites(void) {
	int mat_change = 0;
	mat4_t *last_mat = NULL;

	for (int i=0;i<sprites_to_draw;i++) {
		struct SortedSprite_s *tmp = &sprs[i];
		Prm poly = {.primitive = (Primitive*)tmp->ptr};
		int coord0 = poly.spr->coord;

		// don't need to change the model matrix for every sprite drawn, there is a savings here
		if (last_mat != tmp->mat) {
			render_set_model_mat(tmp->mat);
			last_mat = tmp->mat;
			mat_change++;
		}

		render_push_sprite(
			vec3(
				tmp->vertex[coord0].x,
				tmp->vertex[coord0].y + ((poly.primitive->type == PRM_TYPE_TSPR ? poly.spr->height : -poly.spr->height) >> 1),
				tmp->vertex[coord0].z
			),
			vec2i(poly.spr->width, poly.spr->height),
			poly.spr->color,
			poly.spr->texture
		);
	}

	sprites_to_draw = 0;
}

void emplace_ssp(uint8_t *p, mat4_t *mat, vector_t *v) {
	if (sprites_to_draw == 256) return;
	struct SortedSprite_s *rsp = &sprs[sprites_to_draw++];
	rsp->ptr = p;
	rsp->mat = mat;
	rsp->vertex = v;
}

static void (*quadfunc)(uint16_t texture_index, float *w);
static void (*trifunc)(uint16_t texture_index, float *w);

int xform_all_verts(vector_t *output, vector_t *input, int c);

// -----------------------------------------------------------------------------
// Split screen, optimized path, objects completely in front of the near plane
// (the objects that use the _noclip functions). Each vertex is clipped and
// projected once (render_project_vertices) instead of once for each polygon
// that uses it (3.5 polygons per vertex on average). Then, for each polygon:
//  - outside of the view: skipped, as render_*_noxform_noclip() would do;
//  - triangle: blend mode set from the alpha of its first vertex, as
//    render_tri_noxform_noclip() does (the following quads keep it);
//  - single sided (PRM_SINGLE_SIDED) and facing away from the camera (screen
//    area below -BACK_FACE_MARGIN): skipped, the graphics chip would have
//    thrown it away (it is sent with a "cull CCW" header);
//  - otherwise sent, already projected;
//  - pairs of triangles (strip_pairs): sent as one strip, see below.
// The polygons that are sent get exactly the same headers as before. When the
// last polygon in the view is a skipped back face, its header alone is sent,
// so that the graphics chip ends in the same state as before: render_quad(),
// used by the sprites, relies on it. The image does not change.

#define PROJECTED_MAX_VERTICES 1024
static uint8_t vertex_codes[PROJECTED_MAX_VERTICES];

// -----------------------------------------------------------------------------
// Split screen, optimized path, objects that cross the near plane (the sky, which
// surrounds the camera, a scenery object or a ship very close to the camera):
// before, every polygon of such an object went through the clipping functions
// (render_quad_noxform, render_tri_noxform), the slowest path. Now
// (object_draw_mixed): each vertex is projected once into mixed_vertices
// (render_project_vertices_mixed), the clip coordinates staying in
// the transformed vertices (xform). Then, for each polygon:
//  - all its vertices behind the near plane, or all outside of one side of
//    the view: skipped, as the clipping functions would do;
//  - all its vertices in front of the near plane: drawn as in
//    object_draw_projected (the clipping functions would not clip it either);
//  - otherwise (it crosses the near plane): given to the clipping functions,
//    exactly as before.
// object_mixed_off = 1 turns this path off (measurements).
static vector_t mixed_vertices[PROJECTED_MAX_VERTICES] __attribute__((aligned(32)));
static uint8_t vertex_front[PROJECTED_MAX_VERTICES];
int object_mixed_off = 0;

static inline int gt3_in_front(const GT3 *t, const uint8_t *front) {
	return front[t->coords[0]] & front[t->coords[1]] & front[t->coords[2]];
}

// size of each primitive type, to step over a skipped one
static const uint8_t prm_size[9] = {
	0, sizeof(F3), sizeof(FT3), sizeof(F4), sizeof(FT4), sizeof(G3), sizeof(GT3), sizeof(G4), sizeof(GT4)
};

static inline void set_position(pvr_vertex_t *d, const vector_t *s) {
	d->x = s->x;
	d->y = s->y;
	d->z = s->z;
}

// -----------------------------------------------------------------------------
// Sending a polygon of object_draw_projected / object_draw_mixed without
// function calls (instead of render_quad_projected / render_tri_projected, then
// pvr_prim, then sq_fast_cpy): the same header test as projected_header() in
// render_dc.c (the header itself, rare, is still sent by render_header_only),
// then each vertex of vs[] copied into a store queue and sent to the graphics
// chip (pvr_dr_target / pvr_dr_commit, the direct rendering of KallistiOS,
// whose state render_frame_prepare initializes for each list). The graphics
// chip receives exactly the same bytes, in the same order.
// Step 18b: the vertices are no longer written into vs[] then copied: each one
// is written straight into a store queue (send_vertex), with the same 32 bytes
// (except u and v of a polygon without texture, which the graphics chip
// ignores: 0 instead of what vs[] held). vs[] is then only used by the
// polygons that cross the near plane (clipped).
// send: how these polygons are sent, a constant given to
// object_draw_projected_body(): 0 = as at step 17 (render_quad_projected and
// render_tri_projected, state setters always called, no prefetch), 1 = step
// 18a (vs[] copied into the store queues), 2 = step 18b (the game). The
// measurement discs also have the functions of steps 17 and 18a, to compare
// (object_send, below).
#define DIRECT_ON (send >= 1)       // step 18a
#define VERTICES_DIRECT (send >= 2) // step 18b

// Step 26: the polygons of an object are asked from memory in advance, a
// line of 32 bytes after the other, up to PREF_AHEAD bytes after the polygon
// being drawn (at most two lines per polygon). Before, only the line 64 bytes
// after it: a polygon of the scenery is 60 (GT3) or 76 (GT4) bytes long, about
// 2 lines, so half the lines were not asked in advance. The vertices to
// transform (xform_all_verts) are asked 64 bytes in advance instead of 16, the
// first two lines of the polygons before they are transformed, and the
// structure of the next object while one is drawn (scene.c). Measurements
// (MESURE_AUTO): object_pref26 = 0 does as at step 25.
#define PREF_AHEAD 128
extern int xform_pref_ahead; // asmfuncs.S: 64 (step 26) or 0 (as at step 25)
// Step 32: 0, as diag33b, which ran the 7 circuits at 3 and 4 players on the
// console without freezing (see race_scene_by_object, race.c).
#if MESURE_AUTO
int object_pref26 = 0;
#define PREF26 object_pref26
#else
#define PREF26 0
#endif

extern pvr_dr_state_t dr_state;  // render_dc.c
extern uint8_t last_mode[];      // render_dc.c
void render_header_only(uint16_t texture_index);

static inline void send_header(uint16_t texture) {
	if (render_state.last_index != texture || render_state.cur_mode != last_mode[texture] || render_state.cull_dirty) {
		render_header_only(texture);
	}
}

static inline void send_vertices(const pvr_vertex_t *src, int n) {
	for (int k = 0; k < n; k++) {
		uint32_t *d = (uint32_t *)pvr_dr_target(dr_state);
		const uint32_t *v = (const uint32_t *)&src[k];
		d[0] = v[0];
		d[1] = v[1];
		d[2] = v[2];
		d[3] = v[3];
		d[4] = v[4];
		d[5] = v[5];
		d[6] = v[6];
		d[7] = v[7];
		pvr_dr_commit(d);
	}
}

// Sends vs[0..3] (n = 4, a quad or a strip pair) or vs[0..2] (n = 3, a
// triangle), as at step 17 (send 0) or 18a (send 1). A macro, not a function:
// the compiler then makes the same code as with the calls written at each
// place.
#define SEND_POLYGON(texture, n) do { \
	if (send == 0) { /* as at step 17 */ \
		if ((n) == 4) { \
			render_quad_projected(texture); \
		} else { \
			render_tri_projected(texture); \
		} \
	} else { \
		send_header(texture); \
		send_vertices(vs, (n)); \
	} \
} while (0)

// pvr_dr_commit() without its "memory" clobber, which makes the compiler
// reload after each vertex every value it kept in a register: this pref only
// reads the 32 bytes written into the store queue, so they are written before.
static inline __attribute__((always_inline)) void sq_commit(uint32_t *d) {
	__asm__ __volatile__("pref @%0" : : "r"(d), "m"(*(const struct { uint32_t w[8]; } *)d));
}

// Step 18b: one vertex written straight into a store queue, the same 32 bytes
// as a vertex of vs[]. st: copy of dr_state kept by the caller for the whole
// polygon (dr_state itself would be read and written again after each store
// into the queue, which the compiler cannot tell apart from it).
static inline __attribute__((always_inline)) void send_vertex(pvr_dr_state_t *st, uint32_t flags, const vector_t *p, float u, float v, uint32_t argb, uint32_t oargb) {
	uint32_t *d = (uint32_t *)pvr_dr_target(*st);
	float *f = (float *)d;
	d[0] = flags;
	f[1] = p->x;
	f[2] = p->y;
	f[3] = p->z;
	f[4] = u;
	f[5] = v;
	d[6] = argb;
	d[7] = oargb;
	sq_commit(d);
}

static const float uv_none[4] = {0, 0, 0, 0}; // polygons without texture

// Step 18b: the vertices of a polygon entirely in front of the near plane,
// with the same attributes as object_draw_projected_body() puts in vs[]
// (offset color on the first vertex only, flags: the last one ends the strip).
// u, v, argb: the polygon's own arrays (argb_step 0: one color for all the
// vertices), chosen by the switch of the body, so that there is only one.
static inline __attribute__((always_inline)) void send_polygon_direct(const vector_t *vertex, const int16_t *c, int quad, const float *u, const float *v, const uint32_t *argb, int argb_step, uint32_t oargb0) {
	pvr_dr_state_t st = dr_state;
	send_vertex(&st, PVR_CMD_VERTEX, &vertex[c[0]], u[0], v[0], argb[0], oargb0);
	send_vertex(&st, PVR_CMD_VERTEX, &vertex[c[1]], u[1], v[1], argb[argb_step], 0);
	if (quad) {
		send_vertex(&st, PVR_CMD_VERTEX, &vertex[c[2]], u[2], v[2], argb[2 * argb_step], 0);
		send_vertex(&st, PVR_CMD_VERTEX_EOL, &vertex[c[3]], u[3], v[3], argb[3 * argb_step], 0);
	} else {
		send_vertex(&st, PVR_CMD_VERTEX_EOL, &vertex[c[2]], u[2], v[2], argb[2 * argb_step], 0);
	}
	dr_state = st;
}

// render_set_cull_backface() and render_set_blend_mode() only when the state
// changes (they do nothing otherwise): no call for most polygons
static inline void set_cull(bool single, const int send) {
	if (!DIRECT_ON || single != render_state.cull_en) {
		render_set_cull_backface(single);
	}
}

static inline void set_blend(render_blend_mode_t mode, const int send) {
	if (!DIRECT_ON || mode != render_state.blend_mode) {
		render_set_blend_mode(mode);
	}
}

// -----------------------------------------------------------------------------
// Split screen, objects drawn by object_draw_projected(): pairs of triangles
// sent as one strip of 4 vertices v0, v1, v2, v3, that is the triangles
// (v0, v1, v2) and (v1, v2, v3): the same 2 triangles, drawn in the same
// order, but 4 vertices prepared and sent instead of 6, and one polygon less
// to handle. The 2 triangles must follow each other in the list of the object
// (the scenery is drawn in the transparent list, in the order of the list),
// be of type GT3 (nearly all the triangles of the scenery), have the same
// flags and texture, share the side (v1, v2) and go along it in opposite
// directions (both face the same way), and have the same texture coordinates
// and colors on v1 and v2.
// strip_pairs[i] is set for the first triangle of each pair: STRIP_PAIR |
// (corner of the first triangle that is v0) << 2 | (corner of the second
// triangle that is v3).
// One difference with the triangles sent one by one: object_draw() gives an
// offset color of 1 (1/255 of blue) to the first corner of each GT3 triangle,
// and a vertex of a strip has a single offset color for both triangles, so
// that of the second triangle can move to another corner or disappear.

#define STRIP_PAIR 0x80

static const uint8_t corner_next[3] = {1, 2, 0}; // (k + 1) % 3
static const uint8_t corner_prev[3] = {2, 0, 1}; // (k + 2) % 3

static int strip_pair_find(const GT3 *t1, const GT3 *t2) {
	const int16_t *c1 = t1->coords;
	const int16_t *c2 = t2->coords;

	if (t1->flag != t2->flag || flags_is(t1->flag, PRM_SHIP_ENGINE) || t1->texture != t2->texture) {
		return 0;
	}
	if (c1[0] == c1[1] || c1[1] == c1[2] || c1[2] == c1[0] || c2[0] == c2[1] || c2[1] == c2[2] || c2[2] == c2[0]) {
		return 0;
	}
	for (int a = 0; a < 3; a++) {
		const int b = corner_next[a]; // corners of t1 that are v1 and v2
		const int c = corner_prev[a];
		for (int k = 0; k < 3; k++) {
			const int kb = corner_prev[k]; // corners of t2 that are v1 and v2
			const int kc = corner_next[k];
			if (c2[kb] != c1[b] || c2[kc] != c1[c] || c2[k] == c1[a]) {
				continue;
			}
			// the shared side: same texture coordinates and colors on both triangles
			if (t1->u[b] == t2->u[kb] && t1->v[b] == t2->v[kb] && t1->color[b] == t2->color[kb] &&
			    t1->u[c] == t2->u[kc] && t1->v[c] == t2->v[kc] && t1->color[c] == t2->color[kc]) {
				return STRIP_PAIR | (a << 2) | k;
			}
			return 0;
		}
	}
	return 0;
}

static inline int prm_list_size(int16_t type) {
	return (type == PRM_TYPE_TSPR || type == PRM_TYPE_BSPR) ? (int)sizeof(SPR) : prm_size[type];
}

// Called once the primitives of an object are loaded
static void object_find_strip_pairs(Object *object) {
	uint8_t *pairs = mem_bump(object->primitives_len);
	int found = 0;
	Prm poly = {.primitive = object->primitives};

	for (int i = 0; i < object->primitives_len; i++) {
		Prm next = {.ptr = poly.ptr + prm_list_size(poly.primitive->type)};
		if (i + 1 < object->primitives_len && poly.primitive->type == PRM_TYPE_GT3 && next.primitive->type == PRM_TYPE_GT3) {
			const int pair = strip_pair_find(poly.gt3, next.gt3);
			if (pair) {
				pairs[i] = pair;
				found++;
				i++;
				next.ptr += sizeof(GT3);
			}
		}
		poly = next;
	}

	if (found) {
		object->strip_pairs = pairs;
	} else {
		mem_reset(pairs); // nothing to keep
	}
}

bool object_final_cull(Object *object) {
	Prm poly = {.primitive = object->primitives};
	bool cull = true;
	for (int i = 0; i < object->primitives_len; i++) {
		const int16_t type = poly.primitive->type;
		// as both loops of object_draw(): a polygon sets it from its flags,
		// anything else (sprites) enables it
		cull = (type >= PRM_TYPE_F3 && type <= PRM_TYPE_GT4) ? flags_is(poly.primitive->flag, PRM_SINGLE_SIDED) : true;
		poly.ptr += prm_list_size(type);
	}
	return cull;
}

// blend mode of a triangle, as render_tri_noxform_noclip() sets it
static inline int blend_is_bright(uint32_t argb) {
	return (argb & 0xff000000) < 0xff000000 && (argb & 0xff000000) != 0x60000000;
}

enum {
	PAIR_ONE_BY_ONE,   // to draw one by one
	PAIR_SENT,         // sent as a strip
	PAIR_FACING_AWAY,  // both facing away: skipped
	PAIR_OUTSIDE,      // both outside of the view: skipped
};

// The pair of triangles t1, t1 + 1. They are drawn one by one when only one of
// them is in the view (the graphics chip would draw the other one, even
// beyond the far plane), when the colors of the shared side or the blend
// modes differ (some objects change their colors during the race: droids,
// ships, weapons), or for a glowing weapon (pad1 == 1000: offset color).
// Always inlined, as the compiler does by itself in the game: the measurement
// discs, whose object.c is bigger, then have the same code layout.
static inline __attribute__((always_inline)) int strip_pair_draw(const GT3 *t1, int pair, bool single, const vector_t *vertex, const uint8_t *codes, pvr_vertex_t *vs, const int send) {
	const GT3 *t2 = t1 + 1;
	const int a = (pair >> 2) & 3; // corners of t1 that are v0, v1, v2
	const int b = corner_next[a];
	const int c = corner_prev[a];
	const int k = pair & 3;        // corner of t2 that is v3
	const int i0 = t1->coords[a];
	const int i1 = t1->coords[b];
	const int i2 = t1->coords[c];
	const int i3 = t2->coords[k];

	const uint8_t in1 = codes[i0] | codes[i1] | codes[i2];
	const uint8_t in2 = codes[i1] | codes[i2] | codes[i3];
	if (in1 != 0x1f || in2 != 0x1f) {
		return (in1 != 0x1f && in2 != 0x1f) ? PAIR_OUTSIDE : PAIR_ONE_BY_ONE;
	}
	if (t1->color[b] != t2->color[corner_prev[k]] || t1->color[c] != t2->color[corner_next[k]]
	    || blend_is_bright(t1->color[0]) != blend_is_bright(t2->color[0])
	    || t1->pad1 == 1000 || t2->pad1 == 1000) {
		return PAIR_ONE_BY_ONE;
	}

	set_blend(blend_is_bright(t1->color[0]) ? RENDER_BLEND_BRIGHTBRIGHT : RENDER_BLEND_NORMAL, send);

	const vector_t *p0 = &vertex[i0];
	const vector_t *p1 = &vertex[i1];
	const vector_t *p2 = &vertex[i2];
	const vector_t *p3 = &vertex[i3];
	// (render_area_sign: -1 in mirror mode, where the screen areas change sign)
	if (single
	    && render_area_sign * ((p1->x - p0->x) * (p2->y - p0->y) - (p2->x - p0->x) * (p1->y - p0->y)) < -BACK_FACE_MARGIN
	    && render_area_sign * ((p1->x - p2->x) * (p3->y - p2->y) - (p3->x - p2->x) * (p1->y - p2->y)) < -BACK_FACE_MARGIN) {
		return PAIR_FACING_AWAY;
	}
	// when only one of them faces away, the graphics chip throws it away

	set_cull(single, send);

	if (VERTICES_DIRECT) {
		// step 18b: straight into the store queues, vs[] untouched
		send_header(t1->texture);
		pvr_dr_state_t st = dr_state;
		send_vertex(&st, PVR_CMD_VERTEX, p0, t1->u[a], t1->v[a], t1->color[a], a == 0);
		send_vertex(&st, PVR_CMD_VERTEX, p1, t1->u[b], t1->v[b], t1->color[b], b == 0);
		send_vertex(&st, PVR_CMD_VERTEX, p2, t1->u[c], t1->v[c], t1->color[c], c == 0);
		send_vertex(&st, PVR_CMD_VERTEX_EOL, p3, t2->u[k], t2->v[k], t2->color[k], k == 0);
		dr_state = st;
		return PAIR_SENT;
	}

	set_position(&vs[0], p0);
	set_position(&vs[1], p1);
	set_position(&vs[2], p2);
	set_position(&vs[3], p3);
	vs[0].u = t1->u[a];
	vs[0].v = t1->v[a];
	vs[0].argb = t1->color[a];
	vs[1].u = t1->u[b];
	vs[1].v = t1->v[b];
	vs[1].argb = t1->color[b];
	vs[2].u = t1->u[c];
	vs[2].v = t1->v[c];
	vs[2].argb = t1->color[c];
	vs[3].u = t2->u[k];
	vs[3].v = t2->v[k];
	vs[3].argb = t2->color[k];
	vs[2].flags = PVR_CMD_VERTEX;
	vs[3].flags = PVR_CMD_VERTEX_EOL;
	// offset color 1 on the first corner of t1, and of t2 when it is v3
	vs[0].oargb = (a == 0);
	vs[1].oargb = (b == 0);
	vs[2].oargb = (c == 0);
	vs[3].oargb = (k == 0);

	SEND_POLYGON(t1->texture, 4);

	vs[1].oargb = vs[2].oargb = vs[3].oargb = 0; // as everywhere else
	return PAIR_SENT;
}

// mixed = 0: object_draw_projected ; mixed = 1: object_draw_mixed (see above).
// send: see DIRECT_ON. Always inlined with constants: specialized functions,
// no test added to the path of object_draw_projected.
static inline __attribute__((always_inline)) void object_draw_projected_body(Object *object, mat4_t *mat, vector_t *xform, const int mixed, const int send) {
	// once projected: x, y on screen, z = 1/w
	const vector_t *vertex = mixed ? mixed_vertices : xform;
	const uint8_t *codes = vertex_codes;
	const uint8_t *front = vertex_front;
	const uint8_t *pairs = object->strip_pairs;
	Prm poly = {.primitive = object->primitives};
	pvr_vertex_t *vs = vars.evs;
	bool final_cull = render_state.cull_en;
	int skipped_last = 0; // the last polygon in the view was a skipped back face
	uint16_t skipped_texture = 0;
	// step 26: next line of the polygons to ask in advance (the first two were
	// asked by object_draw); the end of memory when it is not done
	const int pref26 = (send >= 2 && !mixed) ? PREF26 : 0;
	const uint8_t *pf = pref26
		? (const uint8_t *)(((uintptr_t)object->primitives & ~(uintptr_t)31) + 64)
		: (const uint8_t *)UINTPTR_MAX;

	if (mixed) {
		render_project_vertices_mixed(xform, mixed_vertices, vertex_codes, vertex_front, object->vertices_len);
	} else {
		render_project_vertices(xform, vertex_codes, object->vertices_len);
	}

	for (int i = 0; i < object->primitives_len; i++) {
		const int16_t type = poly.primitive->type;
		// the polygons are read in order: load the next ones into the cache
		// while this one is handled (pref)
		if (DIRECT_ON) {
			__builtin_prefetch((const uint8_t *)poly.ptr + 64);
		}
		if (pf < poly.ptr + PREF_AHEAD) {
			// step 26
			__builtin_prefetch(pf);
			pf += 32;
			if (pf < poly.ptr + PREF_AHEAD) {
				__builtin_prefetch(pf);
				pf += 32;
			}
		}

		if (type < PRM_TYPE_F3 || type > PRM_TYPE_GT4) {
			final_cull = true;
			if (type != PRM_TYPE_TSPR && type != PRM_TYPE_BSPR) {
				break; // as in object_draw(): an unknown type ends the object
			}
			emplace_ssp(poly.ptr, mat, object->vertices);
			poly.spr += 1;
			continue;
		}

		const int16_t *c = poly.sptr + 2; // vertex indices come right after type and flag
		const int quad = (type == PRM_TYPE_F4 || type == PRM_TYPE_FT4 || type == PRM_TYPE_G4 || type == PRM_TYPE_GT4);
		const bool single = flags_is(poly.primitive->flag, PRM_SINGLE_SIDED);
		final_cull = single;

		int all_front = 1;
		if (mixed) {
			all_front = front[c[0]] & front[c[1]] & front[c[2]];
			int any_front = front[c[0]] | front[c[1]] | front[c[2]];
			if (quad) {
				all_front &= front[c[3]];
				any_front |= front[c[3]];
			}
			if (!any_front) {
				// behind the near plane: as render_*_noxform()
				poly.ptr += prm_size[type];
				continue;
			}
		}

		// one copy of the loop: otherwise the compiler makes two, for objects
		// with and without strip pairs (twice the code, for a code cache of
		// 8 KB); this empty asm hides that pairs does not change
		__asm__("" : "+r"(pairs));
		if (pairs && pairs[i] && (!mixed || (gt3_in_front(poly.gt3, front) && gt3_in_front(poly.gt3 + 1, front)))) {
			// this triangle and the next one, as a strip
			const int done = strip_pair_draw(poly.gt3, pairs[i], single, vertex, codes, vs, send);
			if (done != PAIR_ONE_BY_ONE) {
				if (done == PAIR_SENT) {
					skipped_last = 0;
				} else if (done == PAIR_FACING_AWAY) {
					skipped_last = 1;
					skipped_texture = poly.gt3->texture;
				}
				poly.ptr += 2 * sizeof(GT3);
				i++;
				continue;
			}
		}

		// outside of one side of the view
		uint8_t inside = codes[c[0]] | codes[c[1]] | codes[c[2]];
		if (quad) {
			inside |= codes[c[3]];
		}
		if (inside != 0x1f) {
			poly.ptr += prm_size[type];
			continue;
		}

		uint16_t texture;
		const uint32_t *argb; // colors of the vertices (argb[0]: the first one)
		int argb_step = 1;    // 0: one color for all the vertices
		const float *u = uv_none; // texture coordinates (step 18b)
		const float *v = uv_none;
		uint32_t oargb0;      // offset color of the first vertex (step 18b)
		switch (type) {
		case PRM_TYPE_F3:  texture = RENDER_NO_TEXTURE; argb = &poly.f3->color; argb_step = 0; oargb0 = 0; break;
		case PRM_TYPE_FT3: texture = poly.ft3->texture; argb = &poly.ft3->color; argb_step = 0; u = poly.ft3->u; v = poly.ft3->v; oargb0 = (poly.ft3->pad1 == 1000 ? poly.ft3->color : 0); break;
		case PRM_TYPE_F4:  texture = RENDER_NO_TEXTURE; argb = &poly.f4->color; argb_step = 0; oargb0 = 0; break;
		case PRM_TYPE_FT4: texture = poly.ft4->texture; argb = &poly.ft4->color; argb_step = 0; u = poly.ft4->u; v = poly.ft4->v; oargb0 = 0; break;
		case PRM_TYPE_G3:  texture = RENDER_NO_TEXTURE; argb = poly.g3->color; oargb0 = 1; break;
		case PRM_TYPE_GT3: texture = poly.gt3->texture; argb = poly.gt3->color; u = poly.gt3->u; v = poly.gt3->v; oargb0 = (poly.gt3->pad1 == 1000 ? poly.gt3->color[0] : 1); break;
		case PRM_TYPE_G4:  texture = RENDER_NO_TEXTURE; argb = poly.g4->color; oargb0 = 1; break;
		default:           texture = poly.gt4->texture; argb = poly.gt4->color; u = poly.gt4->u; v = poly.gt4->v; oargb0 = 1; break;
		}
		const uint32_t argb0 = argb[0]; // color of the first vertex

		if (!quad && all_front) {
			// as render_tri_noxform_noclip() (render_tri_noxform() does it itself)
			if ((argb0 & 0xff000000) < 0xff000000) {
				if ((argb0 & 0xff000000) != 0x60000000)
					set_blend(RENDER_BLEND_BRIGHTBRIGHT, send);
				else
					set_blend(RENDER_BLEND_NORMAL, send);
			} else {
				set_blend(RENDER_BLEND_NORMAL, send);
			}
		}

		if (single && all_front) {
			// screen area of the triangle (0, 1, 2); a quad is a strip of
			// 2 triangles, (0, 1, 2) and (2, 1, 3): both must face away
			const vector_t *p0 = &vertex[c[0]];
			const vector_t *p1 = &vertex[c[1]];
			const vector_t *p2 = &vertex[c[2]];
			// (render_area_sign: -1 in mirror mode, where the areas change sign)
			int away = render_area_sign * ((p1->x - p0->x) * (p2->y - p0->y) - (p2->x - p0->x) * (p1->y - p0->y)) < -BACK_FACE_MARGIN;
			if (away && quad) {
				const vector_t *p3 = &vertex[c[3]];
				away = render_area_sign * ((p1->x - p2->x) * (p3->y - p2->y) - (p3->x - p2->x) * (p1->y - p2->y)) < -BACK_FACE_MARGIN;
			}
			if (away) {
				skipped_last = 1;
				skipped_texture = texture;
				poly.ptr += prm_size[type];
				continue;
			}
		}

		set_cull(single, send);

		if (VERTICES_DIRECT && all_front) {
			// step 18b: the header, then the vertices written straight into
			// the store queues (vs[] untouched)
			send_header(texture);
			send_polygon_direct(vertex, c, quad, u, v, argb, argb_step, oargb0);
			skipped_last = 0;
			poly.ptr += prm_size[type];
			continue;
		}

		// the same vertex attributes as in object_draw(); a polygon that
		// crosses the near plane keeps its clip coordinates
		const vector_t *pos = all_front ? vertex : xform;
		set_position(&vs[0], &pos[c[0]]);
		set_position(&vs[1], &pos[c[1]]);
		set_position(&vs[2], &pos[c[2]]);
		if (quad) {
			set_position(&vs[3], &pos[c[3]]);
			vs[2].flags = PVR_CMD_VERTEX;
			vs[3].flags = PVR_CMD_VERTEX_EOL;
		} else {
			vs[2].flags = PVR_CMD_VERTEX_EOL;
		}

		switch (type) {
		case PRM_TYPE_GT3:
			for (int k = 0; k < 3; k++) {
				vs[k].u = poly.gt3->u[k];
				vs[k].v = poly.gt3->v[k];
				vs[k].argb = poly.gt3->color[k];
			}
			vs[0].oargb = (poly.gt3->pad1 == 1000 ? poly.gt3->color[0] : 1);
			break;
		case PRM_TYPE_GT4:
			for (int k = 0; k < 4; k++) {
				vs[k].u = poly.gt4->u[k];
				vs[k].v = poly.gt4->v[k];
				vs[k].argb = poly.gt4->color[k];
			}
			vs[0].oargb = 1;
			break;
		case PRM_TYPE_FT3:
			for (int k = 0; k < 3; k++) {
				vs[k].u = poly.ft3->u[k];
				vs[k].v = poly.ft3->v[k];
				vs[k].argb = poly.ft3->color;
			}
			vs[0].oargb = (poly.ft3->pad1 == 1000 ? poly.ft3->color : 0);
			break;
		case PRM_TYPE_FT4:
			for (int k = 0; k < 4; k++) {
				vs[k].u = poly.ft4->u[k];
				vs[k].v = poly.ft4->v[k];
				vs[k].argb = poly.ft4->color;
			}
			vs[0].oargb = 0;
			break;
		case PRM_TYPE_G3:
			for (int k = 0; k < 3; k++) {
				vs[k].argb = poly.g3->color[k];
			}
			vs[0].oargb = 1;
			break;
		case PRM_TYPE_G4:
			for (int k = 0; k < 4; k++) {
				vs[k].argb = poly.g4->color[k];
			}
			vs[0].oargb = 1;
			break;
		case PRM_TYPE_F3:
			for (int k = 0; k < 3; k++) {
				vs[k].argb = poly.f3->color;
			}
			vs[0].oargb = 0;
			break;
		default: // PRM_TYPE_F4
			for (int k = 0; k < 4; k++) {
				vs[k].argb = poly.f4->color;
			}
			vs[0].oargb = 0;
			break;
		}

		if (!all_front) {
			// crosses the near plane: clipped, as before
			float *w = vars.ws;
			w[0] = xform[c[0]].w;
			w[1] = xform[c[1]].w;
			w[2] = xform[c[2]].w;
			if (quad) {
				w[3] = xform[c[3]].w;
				render_quad_noxform(texture, w);
			} else {
				render_tri_noxform(texture, w);
			}
		} else {
			SEND_POLYGON(texture, quad ? 4 : 3);
		}
		skipped_last = 0;
		poly.ptr += prm_size[type];
	}

	if (skipped_last) {
		render_set_cull_backface(true);
		render_header_only(skipped_texture);
	}
	render_set_cull_backface(final_cull);
}

static void __attribute__((noinline)) CODE_PROJ object_draw_projected(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 0, 2);
}

static void __attribute__((noinline)) CODE_CLIP object_draw_mixed(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 1, 2);
}

// -----------------------------------------------------------------------------
// Step 27: the polygons of the scenery in a compact format. A polygon of the
// scenery is 60 (GT3) or 76 (GT4) bytes long in object->primitives, with its
// texture coordinates twice (bytes and floats) and fields that the split screen
// path does not read; a pair of triangles sent as a strip (strip_pairs) is
// 120 bytes. object_draw_projected() also tests each polygon's type, its
// flags, its pair, and reads the clip codes in a separate array. For each
// object of the scenery whose polygons never change (all but the start booms
// and the red lights, whose colors change), object_compact_build() makes, when
// the circuit is loaded, a list of records (step 31: also for the models of the
// ships, when they are loaded, see ships_load):
//  - one header word: texture (bits 0-15), kind (bits 16-17: CP_TRI, CP_QUAD,
//    CP_PAIR, or CP_END at the end of the list), single sided (CP_SINGLE),
//    blend mode of a triangle or a pair (CP_BRIGHT: RENDER_BLEND_BRIGHTBRIGHT,
//    else RENDER_BLEND_NORMAL), offset color 1 on each vertex (CP_OARGB(k),
//    else 0), and for a pair the corner a of its first triangle that is v0
//    and the corner k of its second triangle that is v3 (see strip_pair_find);
//    CP_END: CP_SINGLE gives the backface culling state that the object leaves
//    (that of its last polygon, see object_final_cull);
//  - the place of each vertex in the transformed vertices (index * 16), as
//    16 bit numbers, then 0 or 2 bytes to align the next words;
//  - for each vertex: its texture coordinates (u in the high 16 bits, v in the
//    low 16 bits: the high halves of the floats, whose low halves are 0, checked
//    when the list is made), then its color.
// A triangle is 36 bytes, a quad or a pair 44. The values sent to the graphics
// chip, the order of the polygons, the headers and the states set are the same
// as in object_draw_projected(): object_draw_compact() is the same loop, with
// what can be worked out once (blend mode, offset colors, pairs whose two
// triangles always go together) worked out when the list is made. The clip
// codes are written in place of w by render_project_vertices_code().

#define CP_END 0u
#define CP_TRI 1u
#define CP_QUAD 2u
#define CP_PAIR 3u
#define CP_KIND(h) (((h) >> 16) & 3u)
#define CP_SINGLE (1u << 18)
#define CP_BRIGHT (1u << 19)
#define CP_OARGB(k) (1u << (20 + (k)))
#define CP_PAIR_A(h) (((h) >> 24) & 3u)
#define CP_PAIR_K(h) (((h) >> 26) & 3u)
#define CP_TRI_WORDS 9  // 1 + 2 (3 places, padding) + 3 * 2
#define CP_QUAD_WORDS 11 // 1 + 2 (4 places) + 4 * 2

#if MESURE_AUTO
int object_compact27 = 1; // measurements: 0 = as at step 26
#define COMPACT27 object_compact27
unsigned object_compact_objects, object_compact_refused, object_compact_bytes, object_compact_old_bytes;
#else
#define COMPACT27 1
#endif

// the vertices of a polygon of object->primitives, as object_draw_projected()
// reads them: number, indices, texture, colors, u and v, offset color of the
// first vertex (0 or 1). Returns 0 for anything that object_draw_compact()
// cannot draw the same way (sprites, glowing weapons).
typedef struct {
	int n;
	int16_t coords[4];
	uint16_t texture;
	uint32_t argb[4];
	float u[4], v[4];
	uint32_t oargb0;
	int single;
} cp_poly_t;

static int cp_poly_read(Prm poly, cp_poly_t *o) {
	const int16_t type = poly.primitive->type;
	if (type < PRM_TYPE_F3 || type > PRM_TYPE_GT4) {
		return 0;
	}
	const int quad = (type == PRM_TYPE_F4 || type == PRM_TYPE_FT4 || type == PRM_TYPE_G4 || type == PRM_TYPE_GT4);
	const int16_t *c = poly.sptr + 2;
	o->n = quad ? 4 : 3;
	o->single = flags_is(poly.primitive->flag, PRM_SINGLE_SIDED);
	for (int k = 0; k < o->n; k++) {
		o->coords[k] = c[k];
		o->u[k] = 0; // uv_none
		o->v[k] = 0;
	}
	switch (type) {
	case PRM_TYPE_F3:
		o->texture = RENDER_NO_TEXTURE; o->oargb0 = 0;
		for (int k = 0; k < 3; k++) o->argb[k] = poly.f3->color;
		break;
	case PRM_TYPE_FT3:
		if (poly.ft3->pad1 == 1000) return 0;
		o->texture = poly.ft3->texture; o->oargb0 = 0;
		for (int k = 0; k < 3; k++) { o->argb[k] = poly.ft3->color; o->u[k] = poly.ft3->u[k]; o->v[k] = poly.ft3->v[k]; }
		break;
	case PRM_TYPE_F4:
		o->texture = RENDER_NO_TEXTURE; o->oargb0 = 0;
		for (int k = 0; k < 4; k++) o->argb[k] = poly.f4->color;
		break;
	case PRM_TYPE_FT4:
		o->texture = poly.ft4->texture; o->oargb0 = 0;
		for (int k = 0; k < 4; k++) { o->argb[k] = poly.ft4->color; o->u[k] = poly.ft4->u[k]; o->v[k] = poly.ft4->v[k]; }
		break;
	case PRM_TYPE_G3:
		o->texture = RENDER_NO_TEXTURE; o->oargb0 = 1;
		for (int k = 0; k < 3; k++) o->argb[k] = poly.g3->color[k];
		break;
	case PRM_TYPE_GT3:
		if (poly.gt3->pad1 == 1000) return 0;
		o->texture = poly.gt3->texture; o->oargb0 = 1;
		for (int k = 0; k < 3; k++) { o->argb[k] = poly.gt3->color[k]; o->u[k] = poly.gt3->u[k]; o->v[k] = poly.gt3->v[k]; }
		break;
	case PRM_TYPE_G4:
		o->texture = RENDER_NO_TEXTURE; o->oargb0 = 1;
		for (int k = 0; k < 4; k++) o->argb[k] = poly.g4->color[k];
		break;
	default:
		o->texture = poly.gt4->texture; o->oargb0 = 1;
		for (int k = 0; k < 4; k++) { o->argb[k] = poly.gt4->color[k]; o->u[k] = poly.gt4->u[k]; o->v[k] = poly.gt4->v[k]; }
		break;
	}
	return 1;
}

// u and v in one word, 0 if their low halves are not 0
static int cp_uv(float u, float v, uint32_t *out) {
	uint32_t bu, bv;
	memcpy(&bu, &u, 4);
	memcpy(&bv, &v, 4);
	if ((bu & 0xffff) || (bv & 0xffff)) {
		return 0;
	}
	*out = bu | (bv >> 16);
	return 1;
}

// One record: header h, the vertices idx[0..n-1] of the polygon (place and
// data from p). out NULL: only checks. Returns the number of words, 0 if a
// texture coordinate does not fit.
static int cp_record(uint32_t *out, uint32_t h, int n, const int16_t *coords, const uint32_t *argb, const float *u, const float *v) {
	uint32_t uv[4];
	for (int k = 0; k < n; k++) {
		if (!cp_uv(u[k], v[k], &uv[k])) {
			return 0;
		}
	}
	if (out) {
		uint16_t *place = (uint16_t *)(out + 1);
		out[0] = h;
		out[1] = out[2] = 0;
		for (int k = 0; k < n; k++) {
			place[k] = (uint16_t)(coords[k] * sizeof(vector_t));
			out[3 + 2 * k] = uv[k];
			out[4 + 2 * k] = argb[k];
		}
	}
	return 3 + 2 * n;
}

// Makes the list into out (NULL: only counts). Returns its number of words,
// 0 if the object cannot have one.
static int cp_build(Object *object, uint32_t *out) {
	const uint8_t *pairs = object->strip_pairs;
	Prm poly = {.primitive = object->primitives};
	int words = 0;
	int single = 0;
	for (int i = 0; i < object->primitives_len; i++) {
		cp_poly_t a;
		if (!cp_poly_read(poly, &a)) {
			return 0;
		}
		for (int k = 0; k < a.n; k++) {
			if (a.coords[k] < 0 || a.coords[k] >= object->vertices_len) {
				return 0;
			}
		}
		single = a.single;
		uint32_t h = a.texture | (a.single ? CP_SINGLE : 0) | (blend_is_bright(a.argb[0]) ? CP_BRIGHT : 0);
		if (pairs && pairs[i] && i + 1 < object->primitives_len) {
			// a pair (two GT3, see strip_pair_find): one record when its two
			// triangles always go together, else two triangles (the colors of
			// the scenery do not change: the tests of strip_pair_draw() that
			// do not depend on the view are made here)
			const GT3 *t1 = poly.gt3;
			const GT3 *t2 = t1 + 1;
			const int pa = (pairs[i] >> 2) & 3;
			const int pb = corner_next[pa];
			const int pc = corner_prev[pa];
			const int pk = pairs[i] & 3;
			if (t1->color[pb] == t2->color[corner_prev[pk]] && t1->color[pc] == t2->color[corner_next[pk]]
			    && blend_is_bright(t1->color[0]) == blend_is_bright(t2->color[0])
			    && t1->pad1 != 1000 && t2->pad1 != 1000) {
				const int16_t coords[4] = {t1->coords[pa], t1->coords[pb], t1->coords[pc], t2->coords[pk]};
				const uint32_t argb[4] = {t1->color[pa], t1->color[pb], t1->color[pc], t2->color[pk]};
				const float u[4] = {t1->u[pa], t1->u[pb], t1->u[pc], t2->u[pk]};
				const float v[4] = {t1->v[pa], t1->v[pb], t1->v[pc], t2->v[pk]};
				uint32_t hp = (h & ~(3u << 16)) | (CP_PAIR << 16) | ((uint32_t)pa << 24) | ((uint32_t)pk << 26)
					| (pa == 0 ? CP_OARGB(0) : 0) | (pb == 0 ? CP_OARGB(1) : 0) | (pc == 0 ? CP_OARGB(2) : 0) | (pk == 0 ? CP_OARGB(3) : 0);
				for (int k = 0; k < 4; k++) {
					if (coords[k] < 0 || coords[k] >= object->vertices_len) {
						return 0;
					}
				}
				const int w = cp_record(out ? out + words : NULL, hp, 4, coords, argb, u, v);
				if (!w) {
					return 0;
				}
				words += w;
				single = flags_is(t2->flag, PRM_SINGLE_SIDED);
				poly.ptr += 2 * sizeof(GT3);
				i++;
				continue;
			}
		}
		h |= ((a.n == 4 ? CP_QUAD : CP_TRI) << 16) | (a.oargb0 ? CP_OARGB(0) : 0);
		const int w = cp_record(out ? out + words : NULL, h, a.n, a.coords, a.argb, a.u, a.v);
		if (!w) {
			return 0;
		}
		words += w;
		poly.ptr += prm_size[poly.primitive->type];
	}
	if (out) {
		out[words] = (CP_END << 16) | (single ? CP_SINGLE : 0);
	}
	return words + 1;
}

void object_compact_build(Object *object) {
	// keeps the empty space before object_draw_projected() in .sub5
	// (platform_dc.c), which the link would otherwise remove (unused section)
	extern char object_proj_pad[];
	__asm__ __volatile__("" : : "r"(object_proj_pad));
	object->compact = NULL;
	if (object->primitives_len <= 0 || object->vertices_len > PROJECTED_MAX_VERTICES) {
#if MESURE_AUTO
		object_compact_refused++;
#endif
		return;
	}
	const int words = cp_build(object, NULL);
	if (!words) {
#if MESURE_AUTO
		object_compact_refused++;
#endif
		return;
	}
	void *m = mem_bump(words * 4 + 32);
	object->compact = (uint32_t *)(((uintptr_t)m + 31) & ~(uintptr_t)31);
	cp_build(object, object->compact);
#if MESURE_AUTO
	object_compact_objects++;
	object_compact_bytes += words * 4;
	Prm poly = {.primitive = object->primitives};
	for (int i = 0; i < object->primitives_len; i++) {
		object_compact_old_bytes += prm_size[poly.primitive->type];
		poly.ptr += prm_size[poly.primitive->type];
	}
#endif
}

// Step 34: a simplified copy of a model, for the distant ships (split screen).
// The polygons are reduced to target_percent % of their number by
// lod_simplify() (lod_simplify.h: edges collapsed, one vertex moving onto
// another, so each corner keeps its texture coordinates and its color). The
// vertices listed in keep (the tips of the exhaust plume, which move) are never
// merged; their index in the copy goes to keep_out (-1 if no polygon uses them
// any more). The engine polygons (PRM_SHIP_ENGINE: the exhaust plume) are not
// counted and are kept whole as far as possible. A quad that keeps 3 corners becomes a triangle. Used vertices
// only, in the order of their first use.
#include "lod_simplify.h"

static void lod_tri_from_quad(Prm out, Prm in, const int k[3], const int16_t c[3]) {
	switch (in.primitive->type) {
	case PRM_TYPE_F4:
		out.f3->type = PRM_TYPE_F3;
		out.f3->flag = in.f4->flag;
		out.f3->pad1 = 0;
		out.f3->color = in.f4->color;
		break;
	case PRM_TYPE_FT4: {
		const uint8_t uv[4][2] = {{in.ft4->u0, in.ft4->v0}, {in.ft4->u1, in.ft4->v1}, {in.ft4->u2, in.ft4->v2}, {in.ft4->u3, in.ft4->v3}};
		out.ft3->type = PRM_TYPE_FT3;
		out.ft3->flag = in.ft4->flag;
		out.ft3->texture = in.ft4->texture;
		out.ft3->cba = in.ft4->cba;
		out.ft3->tsb = in.ft4->tsb;
		out.ft3->u0 = uv[k[0]][0]; out.ft3->v0 = uv[k[0]][1];
		out.ft3->u1 = uv[k[1]][0]; out.ft3->v1 = uv[k[1]][1];
		out.ft3->u2 = uv[k[2]][0]; out.ft3->v2 = uv[k[2]][1];
		out.ft3->pad1 = 0;
		out.ft3->color = in.ft4->color;
		for (int j = 0; j < 3; j++) {
			out.ft3->u[j] = in.ft4->u[k[j]];
			out.ft3->v[j] = in.ft4->v[k[j]];
		}
		break;
	}
	case PRM_TYPE_G4:
		out.g3->type = PRM_TYPE_G3;
		out.g3->flag = in.g4->flag;
		out.g3->pad1 = 0;
		for (int j = 0; j < 3; j++) {
			out.g3->color[j] = in.g4->color[k[j]];
		}
		break;
	default: { // PRM_TYPE_GT4
		const uint8_t uv[4][2] = {{in.gt4->u0, in.gt4->v0}, {in.gt4->u1, in.gt4->v1}, {in.gt4->u2, in.gt4->v2}, {in.gt4->u3, in.gt4->v3}};
		out.gt3->type = PRM_TYPE_GT3;
		out.gt3->flag = in.gt4->flag;
		out.gt3->texture = in.gt4->texture;
		out.gt3->cba = in.gt4->cba;
		out.gt3->tsb = in.gt4->tsb;
		out.gt3->u0 = uv[k[0]][0]; out.gt3->v0 = uv[k[0]][1];
		out.gt3->u1 = uv[k[1]][0]; out.gt3->v1 = uv[k[1]][1];
		out.gt3->u2 = uv[k[2]][0]; out.gt3->v2 = uv[k[2]][1];
		out.gt3->pad1 = 0;
		for (int j = 0; j < 3; j++) {
			out.gt3->color[j] = in.gt4->color[k[j]];
			out.gt3->u[j] = in.gt4->u[k[j]];
			out.gt3->v[j] = in.gt4->v[k[j]];
		}
		break;
	}
	}
	for (int j = 0; j < 3; j++) {
		out.sptr[2 + j] = c[j];
	}
}

Object *object_lod_build(Object *src, int target_percent, const int16_t *keep, int nkeep, int16_t *keep_out) {
	const int nv = src->vertices_len;
	const int np = src->primitives_len;
	if (nv <= 0 || nv > LOD_MAX_V || np <= 0 || np > LOD_MAX_P) {
		return NULL;
	}
	static float pos[LOD_MAX_V][3];
	static uint8_t locked[LOD_MAX_V];
	static lod_poly_t poly[LOD_MAX_P];
	static int16_t index_of[LOD_MAX_V];
	for (int i = 0; i < nv; i++) {
		pos[i][0] = src->vertices[i].x;
		pos[i][1] = src->vertices[i].y;
		pos[i][2] = src->vertices[i].z;
		locked[i] = 0;
		index_of[i] = -1;
	}
	for (int j = 0; j < nkeep; j++) {
		if (keep[j] >= 0 && keep[j] < nv) {
			locked[keep[j]] = 1;
		}
	}
	int src_bytes = 0;
	Prm poly_in = {.primitive = src->primitives};
	for (int i = 0; i < np; i++) {
		const int16_t type = poly_in.primitive->type;
		if (type < PRM_TYPE_F3 || type > PRM_TYPE_GT4) {
			return NULL; // (no sprite in the models of the ships)
		}
		const int quad = (type == PRM_TYPE_F4 || type == PRM_TYPE_FT4 || type == PRM_TYPE_G4 || type == PRM_TYPE_GT4);
		poly[i].n = quad ? 4 : 3;
		for (int k = 0; k < poly[i].n; k++) {
			poly[i].v[k] = poly_in.sptr[2 + k];
			if (poly[i].v[k] < 0 || poly[i].v[k] >= nv) {
				return NULL;
			}
		}
		// the exhaust plume follows the collapses of the rest, kept whole
		// as far as possible (see lod_simplify.h)
		poly[i].passive = flags_is(poly_in.primitive->flag, PRM_SHIP_ENGINE);
		src_bytes += prm_size[type];
		poly_in.ptr += prm_size[type];
	}

	const int left = lod_simplify(nv, (const float (*)[3])pos, np, poly, locked, (np * target_percent + 50) / 100);
	if (left <= 0) {
		return NULL;
	}

	uint8_t *prims = mem_bump(src_bytes + 32);
	Prm out = {.ptr = prims};
	poly_in.primitive = src->primitives;
	int kept_polys = 0;
	int nvo = 0;
	for (int i = 0; i < np; poly_in.ptr += prm_size[poly_in.primitive->type], i++) {
		const int16_t type = poly_in.primitive->type;
		int k[4];
		const int n = lod_poly_corners(&poly[i], k);
		if (!n) {
			continue;
		}
		int16_t nc[4];
		for (int j = 0; j < n; j++) {
			const int v = poly[i].v[k[j]];
			if (index_of[v] < 0) {
				index_of[v] = nvo++;
			}
			nc[j] = index_of[v];
		}
		if (n == 3 && poly[i].n == 4) {
			lod_tri_from_quad(out, poly_in, k, nc);
			out.ptr += prm_size[out.primitive->type];
		}
		else {
			memcpy(out.ptr, poly_in.ptr, prm_size[type]);
			for (int j = 0; j < n; j++) {
				out.sptr[2 + j] = nc[j];
			}
			out.ptr += prm_size[type];
		}
		kept_polys++;
	}

	void *o = mem_bump(sizeof(Object) + 32);
	Object *lod = (Object *)(((uintptr_t)o + 31) & ~31);
	*lod = *src;
	lod->next = NULL;
	lod->primitives = (Primitive *)prims;
	lod->primitives_len = kept_polys;
	lod->vertices_len = nvo;
	void *ov = mem_bump(nvo * sizeof(vector_t) + 32);
	lod->vertices = (vector_t *)(((uintptr_t)ov + 31) & ~31);
	void *ox = mem_bump(nvo * sizeof(vector_t) + 32);
	lod->xform = (vector_t *)(((uintptr_t)ox + 31) & ~31);
	for (int i = 0; i < nv; i++) {
		const int16_t ni = index_of[i];
		if (ni >= 0) {
			lod->vertices[ni] = src->vertices[i];
		}
	}
	for (int j = 0; j < nkeep; j++) {
		keep_out[j] = (keep[j] >= 0 && keep[j] < nv) ? index_of[keep[j]] : -1;
	}
	lod->strip_pairs = NULL;
	object_find_strip_pairs(lod);
	object_compact_build(lod);
	return lod;
}

// The vertices of the triangle drawn alone when only one of the two triangles
// of a pair is in the view, in the order of its own corners (v0..v3 of the
// strip): the first triangle, for its corner a that is v0; the second one, for
// its corner k that is v3.
static const uint8_t cp_t1_order[3][3] = {{0, 1, 2}, {2, 0, 1}, {1, 2, 0}};
static const uint8_t cp_t2_order[3][3] = {{3, 2, 1}, {1, 3, 2}, {2, 1, 3}};

typedef struct {
	float x, y, z;
	uint32_t code; // clip code (render_project_vertices_code)
} cp_vertex_t;

// one vertex into a store queue, as send_vertex()
static inline __attribute__((always_inline)) void cp_send(pvr_dr_state_t *st, uint32_t flags, const cp_vertex_t *p, const uint32_t *cd, uint32_t oargb) {
	uint32_t *d = (uint32_t *)pvr_dr_target(*st);
	float *f = (float *)d;
	const uint32_t uv = cd[0];
	d[0] = flags;
	f[1] = p->x;
	f[2] = p->y;
	f[3] = p->z;
	d[4] = uv & 0xffff0000u;
	d[5] = uv << 16;
	d[6] = cd[1];
	d[7] = oargb;
	sq_commit(d);
}

// screen area of the triangle (p0, p1, p2) below -BACK_FACE_MARGIN, as in
// object_draw_projected_body()
static inline __attribute__((always_inline)) int cp_away(const cp_vertex_t *p0, const cp_vertex_t *p1, const cp_vertex_t *p2) {
	return render_area_sign * ((p1->x - p0->x) * (p2->y - p0->y) - (p2->x - p0->x) * (p1->y - p0->y)) < -BACK_FACE_MARGIN;
}

// second triangle (2, 1, 3) of a quad or a strip, as there
static inline __attribute__((always_inline)) int cp_away2(const cp_vertex_t *p1, const cp_vertex_t *p2, const cp_vertex_t *p3) {
	return render_area_sign * ((p1->x - p2->x) * (p3->y - p2->y) - (p3->x - p2->x) * (p1->y - p2->y)) < -BACK_FACE_MARGIN;
}

static void __attribute__((noinline)) CODE_DRAW object_draw_compact(Object *object, vector_t *xform) {
	const uint8_t *vb = (const uint8_t *)xform;
	const uint32_t *r = object->compact;
	int skipped_last = 0; // the last polygon in the view was a skipped back face
	uint32_t skipped_texture = 0;
	// next line of the list to ask in advance (the first two were asked by
	// object_draw), as at step 26
	const uint8_t *pf = PREF26
		? (const uint8_t *)(((uintptr_t)r & ~(uintptr_t)31) + 64)
		: (const uint8_t *)UINTPTR_MAX;
	uint32_t h;

	render_project_vertices_code(xform, object->vertices_len);

	while (CP_KIND(h = r[0]) != CP_END) {
		if (pf < (const uint8_t *)r + PREF_AHEAD) {
			__builtin_prefetch(pf);
			pf += 32;
			if (pf < (const uint8_t *)r + PREF_AHEAD) {
				__builtin_prefetch(pf);
				pf += 32;
			}
		}

		const uint16_t *place = (const uint16_t *)(r + 1);
		const uint32_t *cd = r + 3;
		const cp_vertex_t *p0 = (const cp_vertex_t *)(vb + place[0]);
		const cp_vertex_t *p1 = (const cp_vertex_t *)(vb + place[1]);
		const cp_vertex_t *p2 = (const cp_vertex_t *)(vb + place[2]);
		const uint32_t single = h & CP_SINGLE;
		const uint32_t texture = h & 0xffff;
		// the triangle to draw: its vertices, their data, the offset color of
		// the first one
		const cp_vertex_t *q0, *q1, *q2;
		const uint32_t *e0, *e1, *e2;
		uint32_t o0;

		if (CP_KIND(h) == CP_TRI) {
			r += CP_TRI_WORDS;
			if ((p0->code | p1->code | p2->code) != 0x1f) {
				continue; // outside of one side of the view
			}
			q0 = p0; q1 = p1; q2 = p2;
			e0 = cd; e1 = cd + 2; e2 = cd + 4;
			o0 = (h >> 20) & 1;
		} else {
			const cp_vertex_t *p3 = (const cp_vertex_t *)(vb + place[3]);
			r += CP_QUAD_WORDS;
			if (CP_KIND(h) == CP_QUAD) {
				if ((p0->code | p1->code | p2->code | p3->code) != 0x1f) {
					continue;
				}
				if (single && cp_away(p0, p1, p2) && cp_away2(p1, p2, p3)) {
					skipped_last = 1;
					skipped_texture = texture;
					continue;
				}
				set_cull(single, 2);
				send_header(texture);
				pvr_dr_state_t st = dr_state;
				cp_send(&st, PVR_CMD_VERTEX, p0, cd, (h >> 20) & 1);
				cp_send(&st, PVR_CMD_VERTEX, p1, cd + 2, 0);
				cp_send(&st, PVR_CMD_VERTEX, p2, cd + 4, 0);
				cp_send(&st, PVR_CMD_VERTEX_EOL, p3, cd + 6, 0);
				dr_state = st;
				skipped_last = 0;
				continue;
			}
			// a pair of triangles (see strip_pair_draw)
			const uint32_t in1 = p0->code | p1->code | p2->code;
			const uint32_t in2 = p1->code | p2->code | p3->code;
			if (in1 == 0x1f && in2 == 0x1f) {
				set_blend((h & CP_BRIGHT) ? RENDER_BLEND_BRIGHTBRIGHT : RENDER_BLEND_NORMAL, 2);
				if (single && cp_away(p0, p1, p2) && cp_away2(p1, p2, p3)) {
					skipped_last = 1;
					skipped_texture = texture;
					continue;
				}
				set_cull(single, 2);
				send_header(texture);
				pvr_dr_state_t st = dr_state;
				cp_send(&st, PVR_CMD_VERTEX, p0, cd, (h >> 20) & 1);
				cp_send(&st, PVR_CMD_VERTEX, p1, cd + 2, (h >> 21) & 1);
				cp_send(&st, PVR_CMD_VERTEX, p2, cd + 4, (h >> 22) & 1);
				cp_send(&st, PVR_CMD_VERTEX_EOL, p3, cd + 6, (h >> 23) & 1);
				dr_state = st;
				skipped_last = 0;
				continue;
			}
			if (in1 != 0x1f && in2 != 0x1f) {
				continue; // both outside of the view
			}
			// only one of them in the view: drawn alone, as a triangle
			const uint8_t *order = (in1 == 0x1f) ? cp_t1_order[CP_PAIR_A(h)] : cp_t2_order[CP_PAIR_K(h)];
			const cp_vertex_t *p[4] = {p0, p1, p2, p3};
			q0 = p[order[0]]; q1 = p[order[1]]; q2 = p[order[2]];
			e0 = cd + 2 * order[0]; e1 = cd + 2 * order[1]; e2 = cd + 2 * order[2];
			o0 = 1; // GT3
		}

		// a triangle, as in object_draw_projected_body()
		set_blend((h & CP_BRIGHT) ? RENDER_BLEND_BRIGHTBRIGHT : RENDER_BLEND_NORMAL, 2);
		if (single && cp_away(q0, q1, q2)) {
			skipped_last = 1;
			skipped_texture = texture;
			continue;
		}
		set_cull(single, 2);
		send_header(texture);
		pvr_dr_state_t st = dr_state;
		cp_send(&st, PVR_CMD_VERTEX, q0, e0, o0);
		cp_send(&st, PVR_CMD_VERTEX, q1, e1, 0);
		cp_send(&st, PVR_CMD_VERTEX_EOL, q2, e2, 0);
		dr_state = st;
		skipped_last = 0;
	}

	if (skipped_last) {
		render_set_cull_backface(true);
		render_header_only(skipped_texture);
	}
	render_set_cull_backface(h & CP_SINGLE);
}

#if MESURE_AUTO
// Measurements (MESURE_AUTO, defined by the measurement patches): object_send
// = 0 draws as at step 17, 1 as at step 18a, 2 as the game, to compare them.
// Each way has its own functions: their code is the same as in a game that
// only has that way (a test in the loop would mix the three ways in the 8 KB
// code cache of the SH4).
int object_send = 2;

static void __attribute__((noinline)) object_draw_projected_17(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 0, 0);
}

static void __attribute__((noinline)) object_draw_mixed_17(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 1, 0);
}

static void __attribute__((noinline)) object_draw_projected_18a(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 0, 1);
}

static void __attribute__((noinline)) object_draw_mixed_18a(Object *object, mat4_t *mat, vector_t *xform) {
	object_draw_projected_body(object, mat, xform, 1, 1);
}
#define DRAW_SPLIT(name, object, mat, xform) do { \
	if (object_send == 0) { \
		name##_17(object, mat, xform); \
	} else if (object_send == 1) { \
		name##_18a(object, mat, xform); \
	} else { \
		name(object, mat, xform); \
	} \
} while (0)
#else
#define DRAW_SPLIT(name, object, mat, xform) name(object, mat, xform)
#endif

// The drawing of one player, of the CLASSIC path and of the objects with too
// many vertices: apart from object_draw() (step 19), so that the part of
// object_draw() run for every object in split screen stays small in the code
// cache.
static void __attribute__((noinline)) object_draw_classic(Object *object, mat4_t *mat, vector_t *xform, int wtest) {
	vector_t *vertex = xform;
	Prm poly = {.primitive = object->primitives};
	int primitives_len = object->primitives_len;

	// scope-local redefinitions
	float *w = vars.ws;
	pvr_vertex_t *vs = vars.evs;

	if (wtest) {
		quadfunc = render_quad_noxform_noclip;
		trifunc = render_tri_noxform_noclip;
	} else {
		quadfunc = render_quad_noxform;
		trifunc = render_tri_noxform;
	}

	for (int i = 0; i < primitives_len; i++) {
		int coord0;
		int coord1;
		int coord2;
		int coord3;
		uint32_t argb;
		int16_t type = poly.primitive->type;

		if (type && type < 9) {
			if (flags_is(poly.primitive->flag, PRM_SINGLE_SIDED)) {
				render_set_cull_backface(true);
			} else {
				render_set_cull_backface(false);
			}
		} else {
			render_set_cull_backface(true);
		}

		switch (type) {
		case PRM_TYPE_GT3:
			coord0 = poly.gt3->coords[0];
			coord1 = poly.gt3->coords[1];
			coord2 = poly.gt3->coords[2];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].u = poly.gt3->u[0];
			vs[0].v = poly.gt3->v[0];
			vs[0].argb = poly.gt3->color[0];
			vs[0].oargb = (poly.gt3->pad1 == 1000 ? poly.gt3->color[0] : 1);

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].u = poly.gt3->u[1];
			vs[1].v = poly.gt3->v[1];
			vs[1].argb = poly.gt3->color[1];
			//vs[1].oargb = (poly.gt3->pad1 ? poly.gt3->color[1] : 1);

			vs[2].flags = PVR_CMD_VERTEX_EOL;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].u = poly.gt3->u[2];
			vs[2].v = poly.gt3->v[2];
			vs[2].argb = poly.gt3->color[2];
			//vs[2].oargb = (poly.gt3->pad1 ? poly.gt3->color[2] : 1);

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;

			trifunc(poly.gt3->texture, w);
			poly.gt3 += 1;
			break;

		case PRM_TYPE_GT4:
			coord0 = poly.gt4->coords[0];
			coord1 = poly.gt4->coords[1];
			coord2 = poly.gt4->coords[2];
			coord3 = poly.gt4->coords[3];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].u = poly.gt4->u[0];
			vs[0].v = poly.gt4->v[0];
			vs[0].argb = poly.gt4->color[0];
			vs[0].oargb = 1;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].u = poly.gt4->u[1];
			vs[1].v = poly.gt4->v[1];
			vs[1].argb = poly.gt4->color[1];
			//vs[1].oargb = 1;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].u = poly.gt4->u[2];
			vs[2].v = poly.gt4->v[2];
			vs[2].argb = poly.gt4->color[2];
			//vs[2].oargb = 1;

			vs[3].flags = PVR_CMD_VERTEX_EOL;
			vs[3].x = vertex[coord3].x;
			vs[3].y = vertex[coord3].y;
			vs[3].z = vertex[coord3].z;
			vs[3].u = poly.gt4->u[3];
			vs[3].v = poly.gt4->v[3];
			vs[3].argb = poly.gt4->color[3];
			//vs[3].oargb = 1;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;
			w[3] = xform[coord3].w;

			quadfunc(poly.gt4->texture, w);

			poly.gt4 += 1;
			break;

		case PRM_TYPE_FT3:
			argb = poly.ft3->color;

			coord0 = poly.ft3->coords[0];
			coord1 = poly.ft3->coords[1];
			coord2 = poly.ft3->coords[2];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].u = poly.ft3->u[0];
			vs[0].v = poly.ft3->v[0];
			vs[0].argb = argb;
			vs[0].oargb = (poly.ft3->pad1 == 1000 ? poly.ft3->color : 0);

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].u = poly.ft3->u[1];
			vs[1].v = poly.ft3->v[1];
			vs[1].argb = argb;
			//vs[1].oargb = oargb;

			vs[2].flags = PVR_CMD_VERTEX_EOL;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].u = poly.ft3->u[2];
			vs[2].v = poly.ft3->v[2];
			vs[2].argb = argb;
			//vs[2].oargb = oargb;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;

			trifunc(poly.ft3->texture, w);

			poly.ft3 += 1;
			break;

		case PRM_TYPE_FT4:
			argb = poly.ft4->color;

			coord0 = poly.ft4->coords[0];
			coord1 = poly.ft4->coords[1];
			coord2 = poly.ft4->coords[2];
			coord3 = poly.ft4->coords[3];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].u = poly.ft4->u[0];
			vs[0].v = poly.ft4->v[0];
			vs[0].argb = argb;
			vs[0].oargb = 0;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].u = poly.ft4->u[1];
			vs[1].v = poly.ft4->v[1];
			vs[1].argb = argb;
			//vs[1].oargb = 0;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].u = poly.ft4->u[2];
			vs[2].v = poly.ft4->v[2];
			vs[2].argb = argb;
			//vs[2].oargb = 0;

			vs[3].flags = PVR_CMD_VERTEX_EOL;
			vs[3].x = vertex[coord3].x;
			vs[3].y = vertex[coord3].y;
			vs[3].z = vertex[coord3].z;
			vs[3].u = poly.ft4->u[3];
			vs[3].v = poly.ft4->v[3];
			vs[3].argb = argb;
			//vs[3].oargb = 0;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;
			w[3] = xform[coord3].w;

			quadfunc(poly.ft4->texture, w);

			poly.ft4 += 1;
			break;

		case PRM_TYPE_G3:
			coord0 = poly.g3->coords[0];
			coord1 = poly.g3->coords[1];
			coord2 = poly.g3->coords[2];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].argb = poly.g3->color[0];
			vs[0].oargb = 1;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].argb = poly.g3->color[1];
			//vs[1].oargb = 1;

			vs[2].flags = PVR_CMD_VERTEX_EOL;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].argb = poly.g3->color[2];
			//vs[2].oargb = 1;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;

			trifunc(RENDER_NO_TEXTURE, w);

			poly.g3 += 1;
			break;

		case PRM_TYPE_G4:
			coord0 = poly.g4->coords[0];
			coord1 = poly.g4->coords[1];
			coord2 = poly.g4->coords[2];
			coord3 = poly.g4->coords[3];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].argb = poly.g4->color[0];
			vs[0].oargb = 1;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].argb = poly.g4->color[1];
			//vs[1].oargb = 1;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].argb = poly.g4->color[2];
			//vs[2].oargb = 1;

			vs[3].flags = PVR_CMD_VERTEX_EOL;
			vs[3].x = vertex[coord3].x;
			vs[3].y = vertex[coord3].y;
			vs[3].z = vertex[coord3].z;
			vs[3].argb = poly.g4->color[3];
			//vs[3].oargb = 1;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;
			w[3] = xform[coord3].w;

			quadfunc(RENDER_NO_TEXTURE, w);

			poly.g4 += 1;
			break;

		case PRM_TYPE_F3:
			argb = poly.f3->color;
			coord0 = poly.f3->coords[0];
			coord1 = poly.f3->coords[1];
			coord2 = poly.f3->coords[2];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].argb = argb;
			vs[0].oargb = 0;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].argb = argb;
			//vs[1].oargb = 0;

			vs[2].flags = PVR_CMD_VERTEX_EOL;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].argb = argb;
			//vs[2].oargb = 0;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;

			trifunc(RENDER_NO_TEXTURE, w);

			poly.f3 += 1;
			break;

		case PRM_TYPE_F4:
			argb = poly.f4->color;
			coord0 = poly.f4->coords[0];
			coord1 = poly.f4->coords[1];
			coord2 = poly.f4->coords[2];
			coord3 = poly.f4->coords[3];

			//vs[0].flags = PVR_CMD_VERTEX;
			vs[0].x = vertex[coord0].x;
			vs[0].y = vertex[coord0].y;
			vs[0].z = vertex[coord0].z;
			vs[0].argb = argb;
			vs[0].oargb = 0;

			//vs[1].flags = PVR_CMD_VERTEX;
			vs[1].x = vertex[coord1].x;
			vs[1].y = vertex[coord1].y;
			vs[1].z = vertex[coord1].z;
			vs[1].argb = argb;
			//vs[1].oargb = 0;

			vs[2].flags = PVR_CMD_VERTEX;
			vs[2].x = vertex[coord2].x;
			vs[2].y = vertex[coord2].y;
			vs[2].z = vertex[coord2].z;
			vs[2].argb = argb;
			//vs[2].oargb = 0;

			vs[3].flags = PVR_CMD_VERTEX_EOL;
			vs[3].x = vertex[coord3].x;
			vs[3].y = vertex[coord3].y;
			vs[3].z = vertex[coord3].z;
			vs[3].argb = argb;
			//vs[3].oargb = 0;

			w[0] = xform[coord0].w;
			w[1] = xform[coord1].w;
			w[2] = xform[coord2].w;
			w[3] = xform[coord3].w;

			quadfunc(RENDER_NO_TEXTURE, w);

			poly.f4 += 1;
			break;

		case PRM_TYPE_TSPR:
		case PRM_TYPE_BSPR:
			emplace_ssp(poly.ptr, mat, object->vertices);
			poly.spr += 1;
			break;

		default:
			break;
		}
	}
}

// Step 25: in split screen, the vertices of every object are transformed into
// the same array, xform_scratch, which stays in the data cache from one object
// to the next. Before, each object had its own array (object->xform): writing
// it first loaded it from memory (the pref of xform_all_verts), then it went
// back to memory, for every object drawn, in every view (one cache line per 2
// vertices, both ways). The values are the same. The drawing of one player
// and the CLASSIC path keep object->xform.
static vector_t xform_scratch[PROJECTED_MAX_VERTICES] __attribute__((aligned(32)));
#if MESURE_AUTO
int object_xform_own = 0; // measurements: 1 = object->xform, as before step 25
#define SPLIT_XFORM(object) (object_xform_own ? (object)->xform : xform_scratch)
#else
#define SPLIT_XFORM(object) xform_scratch
#endif

void CODE_DRAW object_draw(Object *object, mat4_t *mat) {
	render_set_model_mat(mat);
	const int split = g.num_players > 1 && !render_classic_path() && object->vertices_len <= PROJECTED_MAX_VERTICES;
	vector_t *xform = split ? SPLIT_XFORM(object) : object->xform;
	// step 27: the compact list of the polygons, when the object has one
	const int compact = split && COMPACT27 && object->compact;
	if (split && PREF26) {
		// step 26: the first polygons, read once the vertices are transformed
		const uint8_t *first = compact ? (const uint8_t *)object->compact : (const uint8_t *)object->primitives;
		__builtin_prefetch(first);
		__builtin_prefetch(first + 32);
	}
	int wtest = xform_all_verts(xform, object->vertices, object->vertices_len);
	if (split) {
		if (wtest && compact) {
			object_draw_compact(object, xform);
			return;
		}
		if (wtest) {
			// split screen: vertices projected once each (see object_draw_projected)
			DRAW_SPLIT(object_draw_projected, object, mat, xform);
			return;
		}
		if (!object_mixed_off) {
			// split screen, object crossing the near plane (see object_draw_mixed)
			DRAW_SPLIT(object_draw_mixed, object, mat, xform);
			return;
		}
	}
	object_draw_classic(object, mat, xform, wtest);
}
