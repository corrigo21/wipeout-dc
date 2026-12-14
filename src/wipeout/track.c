#include "../mem.h"
#include "../utils.h"
#include "../render.h"
#include "../system.h"
#include "../platform.h"
#include "../render_stats.h"

#include "object.h"
#include "track.h"
#include "camera.h"
#include "object.h"
#include "game.h"

static void track_build_groups(void);

void track_load(const char *base_path) {
	// Load and assemble high res track tiles

	g.track.textures.start = render_textures_len();
	g.track.textures.len = 0;

	ttf_t *ttf = track_load_tile_format(get_path(base_path, "library.ttf"));
	cmp_t *cmp = image_load_compressed(get_path(base_path, "library.cmp"));

	image_t *temp_tile = image_alloc(128, 128);
	for (int i = 0; i < ttf->len; i++) {
		for (int tx = 0; tx < 4; tx++) {
			for (int ty = 0; ty < 4; ty++) {
				uint32_t sub_tile_index = ttf->tiles[i].near[ty * 4 + tx];
				image_t *sub_tile = image_load_from_bytes(cmp->entries[sub_tile_index], false);
				image_copy(sub_tile, temp_tile, 0, 0, 32, 32, tx * 32, ty * 32);
				mem_temp_free(sub_tile);
			}
		}
		render_texture_create(temp_tile->width, temp_tile->height, temp_tile->pixels);
		g.track.textures.len++;
	}

	mem_temp_free(temp_tile);
	mem_temp_free(cmp);
	mem_temp_free(ttf);

	vec3_t *vertices = track_load_vertices(get_path(base_path, "track.trv"));
	track_load_faces(get_path(base_path, "track.trf"), vertices);
	mem_temp_free(vertices);

	track_load_sections(get_path(base_path, "track.trs"));

	g.track.pickups_len = 0;
	section_t *s = g.track.sections;
	section_t *j = NULL;

	// Nummerate all sections; take care to give both stretches at a junction
	// the same numbers.
	int num = 0;
	do {
		s->num = num++;
		if (s->junction) { // start junction
			j = s->junction;
			do {
				j->num = num++;
				j = j->next;
			} while (!j->junction); // end junction
			num = s->num;
		}
		s = s->next;
	} while (s != g.track.sections);
	g.track.total_section_nums = num;

	g.track.pickups = mem_mark();
	for (int i = 0; i < g.track.section_count; i++) {
		track_face_t *face = track_section_get_base_face(&g.track.sections[i]);

		for (int f = 0; f < 2; f++) {
			if (flags_any(face->flags, FACE_PICKUP_RIGHT | FACE_PICKUP_LEFT)) {
				mem_bump(sizeof(track_pickup_t));
				g.track.pickups[g.track.pickups_len].face = face;
				g.track.pickups[g.track.pickups_len].cooldown_timer = 0;
				g.track.pickups_len++;
			}

			if (flags_is(face->flags, FACE_BOOST)) {
				track_face_set_color(face, 0, 0, 255);
			}
			face++;
		}
	}

	track_build_groups();
}

ttf_t *track_load_tile_format(char *ttf_name) {
	uint32_t ttf_size;
	uint8_t *ttf_bytes = platform_load_asset(ttf_name, &ttf_size);

	uint32_t p = 0;
	uint32_t num_tiles = ttf_size / 42;

	ttf_t *ttf = mem_temp_alloc(sizeof(ttf_t) + sizeof(ttf_tile_t) * num_tiles);
	ttf->len = num_tiles;

	for (int t = 0; t < num_tiles; t++) {
		for (int i = 0; i < 16; i++) {
			ttf->tiles[t].near[i] = get_i16(ttf_bytes, &p);
		}
		for (int i = 0; i < 4; i++) {
			ttf->tiles[t].med[i] = get_i16(ttf_bytes, &p);
		}
		ttf->tiles[t].far = get_i16(ttf_bytes, &p);
	}
	mem_temp_free(ttf_bytes);

	return ttf;
}

bool track_collect_pickups(track_face_t *face) {
	if (flags_is(face->flags, FACE_PICKUP_ACTIVE)) {
		flags_rm(face->flags, FACE_PICKUP_ACTIVE);
		flags_add(face->flags, FACE_PICKUP_COLLECTED);
		track_face_set_color(face, 255, 255, 255);
		return true;
	}
	else {
		return false;
	}
}

vec3_t *track_load_vertices(char *file_name) {
	uint32_t size;
	uint8_t *bytes = platform_load_asset(file_name, &size);

	g.track.vertex_count = size / 16; // VECTOR_SIZE
	vec3_t *vertices = mem_temp_alloc(sizeof(vec3_t) * g.track.vertex_count);

	uint32_t p = 0;
	for (int i = 0; i < g.track.vertex_count; i++) {
		vertices[i].x = get_i32(bytes, &p);
		vertices[i].y = get_i32(bytes, &p);
		vertices[i].z = get_i32(bytes, &p);
		p += 4; // padding
	}

	mem_temp_free(bytes);
	return vertices;
}

static const vec2_t track_uv[2][4] = {
	{{1, 0}, {  0, 0}, {  0, 1}, {1, 1}},
	{{  0, 0}, {1, 0}, {1, 1}, {  0, 1}}
};

void track_load_faces(char *file_name, vec3_t *vertices) {
	uint32_t size;
	uint8_t *bytes = platform_load_asset(file_name, &size);

	g.track.face_count = size / 20; // TRACK_FACE_DATA_SIZE
	g.track.faces = mem_bump(sizeof(track_face_t) * g.track.face_count);
	void *trackpvr = mem_bump((sizeof(pvr_vertex_t) * 4 * g.track.face_count) + 32);
	g.track.apvr = (pvr_vertex_t *)(((uintptr_t)trackpvr + 31) & ~31);

	// the vertices are kept (render_track_init), every face remembers which
	// ones it uses (step 25: in its record, g.track.draw_faces)
	render_track_init(vertices, g.track.vertex_count);
	void *df = mem_bump(sizeof(render_track_face_t) * g.track.face_count + 32);
	g.track.draw_faces = (render_track_face_t *)(((uintptr_t)df + 31) & ~31);
#if MESURE_AUTO
	// measurements: the arrays of step 24
	g.track.shared_vertices = mem_bump(sizeof(vec3_t) * g.track.vertex_count);
	for (int i = 0; i < g.track.vertex_count; i++) {
		g.track.shared_vertices[i] = vertices[i];
	}
	g.track.face_vidx = mem_bump(sizeof(uint16_t) * 4 * g.track.face_count);
	render_track_init_24(g.track.vertex_count);
#endif

	uint32_t p = 0;
	track_face_t *tf = g.track.faces;
	int later_count = 0; // step 29: faces kept in the transparent list

	for (int i = 0; i < g.track.face_count; i++) {
		int vi0 = get_i16(bytes, &p);
		int vi1 = get_i16(bytes, &p);
		int vi2 = get_i16(bytes, &p);
		int vi3 = get_i16(bytes, &p);
		vec3_t v0 = vertices[vi0];
		vec3_t v1 = vertices[vi1];
		vec3_t v2 = vertices[vi2];
		vec3_t v3 = vertices[vi3];
		// same order as tf_verts below
		render_track_face_t *df = &g.track.draw_faces[i];
		df->vidx[0] = vi3;
		df->vidx[1] = vi2;
		df->vidx[2] = vi0;
		df->vidx[3] = vi1;
#if MESURE_AUTO
		g.track.face_vidx[(i << 2) + 0] = vi3;
		g.track.face_vidx[(i << 2) + 1] = vi2;
		g.track.face_vidx[(i << 2) + 2] = vi0;
		g.track.face_vidx[(i << 2) + 3] = vi1;
#endif
		tf->normal.x = (float)get_i16(bytes, &p) / 4096.0f;
		tf->normal.y = (float)get_i16(bytes, &p) / 4096.0f;
		tf->normal.z = (float)get_i16(bytes, &p) / 4096.0f;

		tf->texture = get_u8(bytes, &p);
		tf->flags = get_i8(bytes, &p);

		uint32_t lcol = argb_from_u32(get_u32(bytes, &p));

		const vec2_t *uv = track_uv[flags_is(tf->flags, FACE_FLIP_TEXTURE) ? 1 : 0];
		pvr_vertex_t *tf_verts = &g.track.apvr[i<<2];
		tf->verts = tf_verts;

		// "bottom right"
		tf_verts[0] = (pvr_vertex_t){
				.flags = PVR_CMD_VERTEX,
				.x = v3.x,
				.y = v3.y,
				.z = v3.z,
				.u = uv[3].x,
				.v = uv[3].y,
				.argb = lcol,
				.oargb = 0,
				};
		// "bottom left"
		tf_verts[1] = (pvr_vertex_t){.flags = PVR_CMD_VERTEX,
				.x = v2.x,
				.y = v2.y,
				.z = v2.z,
				.u = uv[2].x,
				.v = uv[2].y,
				.argb = lcol,
				.oargb = 0,
				};
		// "top right"
		tf_verts[2] = (pvr_vertex_t){
				.flags = PVR_CMD_VERTEX,
				.x = v0.x,
				.y = v0.y,
				.z = v0.z,
				.u = uv[0].x,
				.v = uv[0].y,
				.argb = lcol,
				.oargb = 0,
				},
		// "top left"
		tf_verts[3] = (pvr_vertex_t){
				.flags = PVR_CMD_VERTEX_EOL,
				.x = v1.x,
				.y = v1.y,
				.z = v1.z,
				.u = uv[1].x,
				.v = uv[1].y,
				.argb = lcol,
				.oargb = 0,
				},

		// these look redundant but they are used for collision
		tf->tris[0] = (tris_t){
			.vertices = {
				{//.pos = v0, .uv = uv[0], .color = color, .spec = 0
				.flags = 0,
				.x = v0.x,
				.y = v0.y,
				.z = v0.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
				{//.pos = v1, .uv = uv[1], .color = color, .spec = 0
				.flags = 0,
				.x = v1.x,
				.y = v1.y,
				.z = v1.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
				{//.pos = v2, .uv = uv[2], .color = color, .spec = 0
				.flags = 0,
				.x = v2.x,
				.y = v2.y,
				.z = v2.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
			}
		};
		tf->tris[1] = (tris_t){
			.vertices = {
				{//.pos = v3, .uv = uv[3], .color = color, .spec = 0
				.flags = 0,
				.x = v3.x,
				.y = v3.y,
				.z = v3.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
				{//.pos = v0, .uv = uv[0], .color = color, .spec = 0
				.flags = 0,
				.x = v0.x,
				.y = v0.y,
				.z = v0.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
				{//.pos = v2, .uv = uv[2], .color = color, .spec = 0
				.flags = 0,
				.x = v2.x,
				.y = v2.y,
				.z = v2.z,
				.u = 0,
				.v = 0,
				.argb = 0,
				.oargb = 0,
				},
			}
		};

		// step 25: the rest of the record of the face, the same values as
		// tf_verts (the texture coordinates of render_track_u / _v)
		df->argb = lcol;
		df->texture = g.track.textures.start + tf->texture;
		df->flip = flags_is(tf->flags, FACE_FLIP_TEXTURE) ? 1 : 0;
		df->pad = tf_verts[0].oargb > 2;
		if (!df->pad && render_texture_has_transparency(df->texture)) {
			df->pad = 2; // step 29: stays in the transparent list
		}
		later_count += (df->pad != 0);
		for (int k = 0; k < 4; k++) {
			error_if(tf_verts[k].u != render_track_u[df->flip][k] || tf_verts[k].v != render_track_v[df->flip][k] || tf_verts[k].argb != df->argb,
				"track face %d: record differs from its vertices", i);
		}

		tf++;
	}
	// step 29: a view notes at most all of them (render_track_later_begin)
	error_if(later_count > RENDER_TRACK_LATER_MAX, "track: %d faces for the transparent list", later_count);

	mem_temp_free(bytes);
}

void track_load_sections(char *file_name) {
	uint32_t size;
	uint8_t *bytes = platform_load_asset(file_name, &size);

	g.track.section_count = size / 156; // SECTION_DATA_SIZE
	g.track.sections = mem_bump(sizeof(section_t) * g.track.section_count);

	uint32_t p = 0;
	section_t *ts = g.track.sections;
	for (int i = 0; i < g.track.section_count; i++) {
		// section-specific scenery and track surface draw distance init
#define DEFAULT_LOW_DISTSQ (float)(64000.0f * 64000.0f)
#define DEFAULT_MED_DISTSQ (float)(76000.0f * 76000.0f)
#define DEFAULT_HIGH_DISTSQ (float)(96000.0f * 96000.0f)
#define DEFAULT_XHIGH_DISTSQ (float)(120000.0f * 120000.0f)
#define DEFAULT_XXHIGH_DISTSQ (float)(256000.0f * 256000.0f)

		if (g.circut == CIRCUT_KARBONIS_V) {
			if (i >= 179 && i <= 219) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_TERRAMAX) {
			if (i >= 0 && i <= 32) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i == 318) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_KORODERA) {
			if (i >= 125 && i <= 147) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 318 && i <= 362) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 412 && i <= 436) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i >= 489 && i <= 515) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_ARRIDOS_IV) {
			if (i >= 172 && i <= 179) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i >= 181 && i <= 192) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 197 && i <= 220) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 256 && i <= 286) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 295 && i <= 308) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 427 && i <= 450) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_FIRESTAR) {
 			if (i >= 0 && i <= 75) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i >= 96 && i <= 115) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i >= 380 && i <= 386) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_SILVERSTREAM) {
			if (i == 1) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 155 && i <= 270) {
				ts->drawdist = DEFAULT_MED_DISTSQ;
			} else if (i == 0 || (i >= 335 && i <= 363)) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->drawdist = DEFAULT_HIGH_DISTSQ;
			}
		} else {
			ts->drawdist = DEFAULT_HIGH_DISTSQ;
		}

		ts->scenedist = ts->drawdist;

		if (g.circut == CIRCUT_ALTIMA_VII) {
			// i want to see whatever that weird thing that extends toward the sky
			// right before the tunnel at the end of the race
			// also right after stands at beginning
			if (i >= 38 && i <= 118) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
				ts->scenedist = DEFAULT_MED_DISTSQ;
			} else if (i >= 490 && i <= 540) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 541 && i <= 585) {
				ts->drawdist = DEFAULT_LOW_DISTSQ;
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			}
		} else if (g.circut == CIRCUT_KARBONIS_V) {
			if (i >= 0 && i <= 125) {
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 179 && i <= 219) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			}
		}else if (g.circut == CIRCUT_ARRIDOS_IV) {
			if (i >= 172 && i <= 179) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			} else if (i >= 181 && i <= 192) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			} else if (i >= 197 && i <= 220) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			} else if (i >= 256 && i <= 286) {
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 295 && i <= 308) {
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			} else if (i >= 427 && i <= 450) {
				ts->scenedist = DEFAULT_LOW_DISTSQ;
			} else {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_SILVERSTREAM) {
 			if (i >= 155 && i <= 270) {
				ts->scenedist = DEFAULT_MED_DISTSQ;
			} else if (i == 0 || (i >= 335 && i <= 363)) {
				ts->scenedist = DEFAULT_MED_DISTSQ;
			}
		} else if (g.circut == CIRCUT_TERRAMAX) {
			if (i >= 0 && i <= 32) {
				ts->scenedist = DEFAULT_XXHIGH_DISTSQ;
			} else if (i == 318) {
				ts->scenedist = DEFAULT_XXHIGH_DISTSQ;
			} else {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			}
		} else if (g.circut == CIRCUT_FIRESTAR) {
			if (i >= 0 && i <= 14) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			} else if (i >= 380 && i <= 386) {
				ts->scenedist = DEFAULT_HIGH_DISTSQ;
			}
		}

		if (g.is_attract_mode) {
			ts->drawdist = ts->scenedist = DEFAULT_LOW_DISTSQ;
		} else {
			if (platform_screen_size().y == 360) {
				ts->drawdist -= (0.15f * ts->drawdist);
				ts->scenedist -= (0.15f * ts->scenedist);
			} else {
				ts->drawdist -= (0.07f * ts->drawdist);
				ts->scenedist -= (0.07f * ts->scenedist);
			}
		}

		ts->base_face = NULL;
		int32_t junction_index = get_i32(bytes, &p);
		if (junction_index != -1) {
			ts->junction = g.track.sections + junction_index;
		}
		else {
			ts->junction = NULL;
		}

		ts->prev = g.track.sections + get_i32(bytes, &p);
		ts->next = g.track.sections + get_i32(bytes, &p);

		ts->center.x = get_i32(bytes, &p);
		ts->center.y = get_i32(bytes, &p);
		ts->center.z = get_i32(bytes, &p);

		int16_t version = get_i16(bytes, &p);
		error_if(version != TRACK_VERSION, "Convert track with track10: section: %d Track: %d\n", version, TRACK_VERSION);
		p += 2; // padding

		p += 4 + 4; // objects pointer, objectCount
		p += 5 * 3 * 4; // view section pointers
		p += 5 * 3 * 2; // view section counts

		p += 4 * 2; // high list
		p += 4 * 2; // med list

		// face start
		// face count
		// flags
		// num

		ts->face_start = get_i16(bytes, &p);
		ts->face_count = get_i16(bytes, &p);

		// JNMARTIN84: ADD BOUNDING RADIUS CALCULATION
		ts->radius = 0.0f;

		vec3_t v0,v1,v2,v3;
		for (int j=0;j<ts->face_count;j++) {
			track_face_t *tfc = &g.track.faces[ts->face_start + j];
			if (flags_any(tfc->flags, FACE_TRACK_BASE)) {
				ts->base_face = (track_face_t *)((uintptr_t)tfc - 0x100);
			}

// two different ways to compute a radius
#if 1
			v0.x = fabsf(tfc->verts[0].x - ts->center.x);
			v0.y = fabsf(tfc->verts[0].y - ts->center.y);
			v0.z = fabsf(tfc->verts[0].z - ts->center.z);

			if (v0.x > ts->radius) ts->radius = v0.x;
			if (v0.y > ts->radius) ts->radius = v0.y;
			if (v0.z > ts->radius) ts->radius = v0.z;

			v1.x = fabsf(tfc->verts[1].x - ts->center.x);
			v1.y = fabsf(tfc->verts[1].y - ts->center.y);
			v1.z = fabsf(tfc->verts[1].z - ts->center.z);

			if (v1.x > ts->radius) ts->radius = v1.x;
			if (v1.y > ts->radius) ts->radius = v1.y;
			if (v1.z > ts->radius) ts->radius = v1.z;

			v2.x = fabsf(tfc->verts[2].x - ts->center.x);
			v2.y = fabsf(tfc->verts[2].y - ts->center.y);
			v2.z = fabsf(tfc->verts[2].z - ts->center.z);

			if (v2.x > ts->radius) ts->radius = v2.x;
			if (v2.y > ts->radius) ts->radius = v2.y;
			if (v2.z > ts->radius) ts->radius = v2.z;

			v3.x = fabsf(tfc->verts[3].x - ts->center.x);
			v3.y = fabsf(tfc->verts[3].y - ts->center.y);
			v3.z = fabsf(tfc->verts[3].z - ts->center.z);

			if (v3.x > ts->radius) ts->radius = v3.x;
			if (v3.y > ts->radius) ts->radius = v3.y;
			if (v3.z > ts->radius) ts->radius = v3.z;
#else
			float r0,r1,r2,r3;
			r0 = vec3_len(vec3_sub(v0,ts->center));
			r1 = vec3_len(vec3_sub(v1,ts->center));
			r2 = vec3_len(vec3_sub(v2,ts->center));
			r3 = vec3_len(vec3_sub(v3,ts->center));
			if (r0 > ts->radius) ts->radius = r0;
			if (r1 > ts->radius) ts->radius = r1;
			if (r2 > ts->radius) ts->radius = r2;
			if (r3 > ts->radius) ts->radius = r3;
#endif
		}
		p += 2 * 2; // global/local radius

		ts->flags = get_i16(bytes, &p);
		ts->num = get_i16(bytes, &p);
		p += 2; // padding
		ts++;
	}

	// Step 35b: the HIGH scenery distance, made shorter as the sections' are
	// above: the farthest scenery distance in 3-4 player split screen (see
	// scene_drawdist)
	track_scene_high_distsq = DEFAULT_HIGH_DISTSQ;
	track_scene_high_distsq -= ((platform_screen_size().y == 360) ? 0.15f : 0.07f) * track_scene_high_distsq;

	mem_temp_free(bytes);
}

float track_scene_high_distsq;

#include <kos.h>

extern pvr_vertex_t vs[5];

extern void memcpy32(const void *dst, const void *src, size_t s);

void track_draw_section(section_t *section) {
	STAT_INC(classic_sections);
	STAT_ADD(classic_faces, section->face_count);
	track_face_t *face = g.track.faces + section->face_start;
	int16_t face_count = section->face_count;
	int16_t tstart = g.track.textures.start;
	int16_t fc2 = section->face_count >> 1;
	int16_t leftover = face_count & 1;

	void *vp = (void *)face->verts;
 	for (int16_t j = 0; j < fc2; j++) {
		// this is about as good as it gets for setting up
		// one quad for rendering
		// memcpy32 of size 128 completes in ~180 cycles
		// around 1.4 cycles per byte
		memcpy32(vs, vp, 128);

		vp = vp + 128;

		render_quad(tstart + face++->texture);

		memcpy32(vs, vp, 128);

		vp = vp + 128;

		render_quad(tstart + face++->texture);
	}

	if (leftover) {
		memcpy32(vs, vp, 128);
		render_quad(tstart + face->texture);
	}
}

#if MESURE_AUTO
// Measurements: as at step 24. The faces use the shared vertices of the
// track (see render_track_quad); the 128 bytes of the next face and its 4
// shared vertices are asked from memory while this one is drawn.
void track_draw_section_shared(section_t *section) {
	track_face_t *face = g.track.faces + section->face_start;
	const uint16_t *vidx = g.track.face_vidx + (section->face_start << 2);
	int16_t tstart = g.track.textures.start;

	int16_t count = section->face_count;
	for (int16_t j = 0; j < count; j++) {
		render_track_quad(tstart + face->texture, face->verts, vidx, j + 1 < count);
		face++;
		vidx += 4;
	}
}
#endif

// Step 24: the sections of the track are tested by groups of 16 sections that
// follow each other (close to each other along the track), built when the
// track is loaded. A group whose sections are all too far, all behind the
// camera or all outside the view is skipped at once; the sections of the other
// groups get the same tests as before, in the same order (backwards). The
// centers and radii of the sections are copied into one small array (16
// bytes each) instead of being read in the sections (48 bytes each, more than
// the data cache for a whole track: read again from memory for each view).
#define TRACK_SECTIONS_MAX 1024
#define TRACK_GROUP_LEN 16
#define TRACK_GROUPS_MAX (TRACK_SECTIONS_MAX / TRACK_GROUP_LEN)

typedef struct {
	float x, y, z, r; // center and radius of a section
} track_sphere_t;

typedef struct {
	float x, y, z;   // center of the group (middle of the centers of its sections)
	float spread;    // >= distance from the center to the center of each section
	float reach;     // >= that distance + radius (test "behind the camera")
	float frustum_r; // >= that distance + 1.75 * radius (test "outside the view")
	int16_t first;   // sections first .. last
	int16_t last;
} track_group_t;

static track_sphere_t __attribute__((aligned(32))) track_spheres[TRACK_SECTIONS_MAX];
static track_group_t __attribute__((aligned(32))) track_groups[TRACK_GROUPS_MAX];
static int track_groups_len;
static int16_t track_seen[TRACK_SECTIONS_MAX];       // sections to draw for this view, in order
static uint8_t track_seen_inside[TRACK_SECTIONS_MAX]; // 1 = completely inside of the view

// Step 25: first face and number of faces of each section (4 bytes each,
// instead of reading them in the sections: 48 bytes each)
typedef struct {
	int16_t first;
	int16_t count;
} track_range_t;
static track_range_t track_ranges[TRACK_SECTIONS_MAX];

static void track_build_groups(void) {
	int n = g.track.section_count;
	error_if(n > TRACK_SECTIONS_MAX, "TRACK_SECTIONS_MAX reached");
	for (int i = 0; i < n; i++) {
		const section_t *s = &g.track.sections[i];
		track_spheres[i] = (track_sphere_t){s->center.x, s->center.y, s->center.z, s->radius};
		track_ranges[i] = (track_range_t){s->face_start, s->face_count};
	}

	track_groups_len = 0;
	for (int first = 0; first < n; first += TRACK_GROUP_LEN) {
		int last = first + TRACK_GROUP_LEN - 1;
		if (last >= n) {
			last = n - 1;
		}
		float lo_x = track_spheres[first].x, hi_x = lo_x;
		float lo_y = track_spheres[first].y, hi_y = lo_y;
		float lo_z = track_spheres[first].z, hi_z = lo_z;
		for (int i = first + 1; i <= last; i++) {
			const track_sphere_t *t = &track_spheres[i];
			if (t->x < lo_x) lo_x = t->x;
			if (t->x > hi_x) hi_x = t->x;
			if (t->y < lo_y) lo_y = t->y;
			if (t->y > hi_y) hi_y = t->y;
			if (t->z < lo_z) lo_z = t->z;
			if (t->z > hi_z) hi_z = t->z;
		}
		track_group_t *gr = &track_groups[track_groups_len++];
		gr->x = (lo_x + hi_x) * 0.5f;
		gr->y = (lo_y + hi_y) * 0.5f;
		gr->z = (lo_z + hi_z) * 0.5f;
		float spread = 0, reach = 0, frustum_r = 0;
		for (int i = first; i <= last; i++) {
			const track_sphere_t *t = &track_spheres[i];
			float dx = t->x - gr->x, dy = t->y - gr->y, dz = t->z - gr->z;
			float d = sqrtf(dx * dx + dy * dy + dz * dz);
			if (d > spread) spread = d;
			if (d + t->r > reach) reach = d + t->r;
			if (d + t->r * 1.75f > frustum_r) frustum_r = d + t->r * 1.75f;
		}
		// margins: the tests of the groups must never skip a section that its
		// own tests would keep (rounding, approximate square roots)
		gr->spread = spread * 1.01f + 64.0f;
		gr->reach = reach * 1.01f + 64.0f;
		gr->frustum_r = frustum_r * 1.01f + 64.0f;
		gr->first = first;
		gr->last = last;
	}
}

// Same test as render_sphere_frustum(): 0 = completely outside of the view,
// 1 = crossing its border, 2 = completely inside
static inline __attribute__((always_inline)) int track_sphere_in_view(const float (*planes)[4], vec3_t center, float radius) {
	int result = 2;
	for (int i = 0; i < 6; i++) {
		float d =
			planes[i][0] * center.x +
			planes[i][1] * center.y +
			planes[i][2] * center.z +
			planes[i][3];
		if (d < -radius) {
			return 0;
		}
		if (d < radius) {
			result = 1;
		}
	}
	return result;
}

// Fills track_seen[] with the sections to draw, in drawing order (backwards,
// as before: fixes some of the depth order issues with transparent track
// surfaces), and returns their number. Called once per view before drawing:
// it runs alone, so it does not need a place in the code cache shared with the
// drawing code.
static int __attribute__((noinline)) track_cull(camera_t *camera, float drawdist, int frustum) {
	vec3_t cam_pos = camera->position;
	vec3_t cam_dir = camera_forward(camera);
	const float (*planes)[4] = render_frustum_planes();
	float maxdist = sqrtf(drawdist) * 1.01f + 64.0f;
	int seen = 0;

	for (int k = track_groups_len - 1; k >= 0; k--) {
		const track_group_t *gr = &track_groups[k];
		vec3_t center = vec3(gr->x, gr->y, gr->z);
		vec3_t diff = vec3_sub(cam_pos, center);
		if (vec3_dot(diff, cam_dir) >= gr->reach) {
			continue; // all behind the camera
		}
		if (sqrtf(vec_fipr(diff)) >= maxdist + gr->spread) {
			continue; // all too far
		}
		if (frustum && track_sphere_in_view(planes, center, gr->frustum_r) == 0) {
			continue; // all outside the view
		}
		for (int i = gr->last; i >= gr->first; i--) {
			const track_sphere_t *t = &track_spheres[i];
			vec3_t c = vec3(t->x, t->y, t->z);
			vec3_t d = vec3_sub(cam_pos, c);
			float cam_dot = vec3_dot(d, cam_dir);
			float dist_sq = vec_fipr(d);
			if (cam_dot < t->r && dist_sq < drawdist) {
				int in_view = 2;
				if (frustum) {
					in_view = track_sphere_in_view(planes, c, t->r * 1.75f);
					if (in_view == 0) {
						continue;
					}
				}
				track_seen[seen] = i;
				track_seen_inside[seen] = (in_view == 2);
				seen++;
			}
		}
	}
	return seen;
}


#if MESURE_AUTO
// Measurements: 1 = the faces drawn as at step 24
int track_step24 = 0;
#endif

void CODE_DRAW track_draw(camera_t *camera) {
	STAT_TRACK_BEGIN();
	render_set_model_ident();

	// Split screen: shared vertices, transformed once for this view
	int optimized = (g.num_players > 1) && !render_classic_path();
	if (optimized) {
		render_track_begin();
	}

	// track draw dist for player ship current section
	float drawdist = g.track.sections[g.ships[g.render_pilot].section_num].drawdist * draw_dist_factor_sq();


	// Split screen: the sections outside of the viewport are skipped, and the
	// polygons of the ones completely inside are not tested
	int seen = track_cull(camera, drawdist, optimized);
	for (int k = 0; k < seen; k++) {
		const int i = track_seen[k];
		if (optimized) {
			// step 25: the faces of the section, from their records; the
			// records of the next section are asked from memory in advance
			const track_range_t r = track_ranges[i];
			if (k + 1 < seen) {
				__builtin_prefetch(&g.track.draw_faces[track_ranges[track_seen[k + 1]].first]);
			}
			render_set_clip_free(track_seen_inside[k]);
#if MESURE_AUTO
			if (track_step24) {
				track_draw_section_shared(&g.track.sections[i]);
			} else
#endif
			render_track_faces(&g.track.draw_faces[r.first], &g.track.apvr[r.first << 2], r.count);
			render_set_clip_free(0);
		}
		else {
			track_draw_section(&g.track.sections[i]);
		}
	}
	STAT_TRACK_END(g.ships[g.render_pilot].player_index);
}

// Step 29: the faces of the track noted by track_draw() in the opaque list,
// drawn in the transparent list (same view)
void track_draw_later(int view) {
	STAT_TRACK_BEGIN();
	render_set_model_ident();
	render_track_later_draw(view);
	STAT_TRACK_END(g.ships[g.render_pilot].player_index);
}

void track_cycle_pickups(void) {
	float pickup_cycle_time = 1.5 * system_cycle_time();

	for (int i = 0; i < g.track.pickups_len; i++) {
		if (flags_is(g.track.pickups[i].face->flags, FACE_PICKUP_COLLECTED)) {
			flags_rm(g.track.pickups[i].face->flags, FACE_PICKUP_COLLECTED);
			g.track.pickups[i].cooldown_timer = TRACK_PICKUP_COOLDOWN_TIME;
		}
		else if (g.track.pickups[i].cooldown_timer <= 0) {
			flags_add(g.track.pickups[i].face->flags, FACE_PICKUP_ACTIVE);
			track_face_set_color(g.track.pickups[i].face,
				sinf( pickup_cycle_time + i) * 127 + 128,
				cosf( pickup_cycle_time + i) * 127 + 128,
				sinf(-pickup_cycle_time - i) * 127 + 128);
		}
		else{
			g.track.pickups[i].cooldown_timer -= system_tick();
		}
	}
}

// step 25: the record of a face (apart: track_face_set_color() has a
// parameter g, which hides the global g)
static render_track_face_t *track_draw_face_of(const track_face_t *face) {
	return &g.track.draw_faces[face - g.track.faces];
}

void track_face_set_color(track_face_t *face, uint8_t r, uint8_t g, uint8_t b) {
	uint32_t facecolor = 0xff000000 | (r<<16) | (g<<8) | b;

	face->verts[0].argb = facecolor;
	face->verts[1].argb = facecolor;
	face->verts[2].argb = facecolor;
	face->verts[3].argb = facecolor;

	// this tells `render_quad` to do special blending
	face->verts[0].oargb = facecolor;

	// step 25: the record of the face, which the split screen draws from
	render_track_face_t *df = track_draw_face_of(face);
	df->argb = facecolor;
	df->pad = facecolor > 2;
}

track_face_t *track_section_get_base_face(section_t *section) {
	return section->base_face;
}

section_t *track_nearest_section(vec3_t pos, section_t *section, float *distance) {
	// Start search several sections before current section

	for (int i = 0; i < TRACK_SEARCH_LOOK_BACK; i++) {
		section = section->prev;
	}

	// Find vector from ship center to track section under
	// consideration
	float shortest_distance = 1000000000.0;
	section_t *nearest_section = section;
	section_t *junction = NULL;
	for (int i = 0; i < TRACK_SEARCH_LOOK_AHEAD; i++) {
		if (section->junction) {
			junction = section->junction;
		}

		// Some callers of this function want to de-emphazise the .y component
		// of the difference, hence the multiplication with the bias vector.
		// For the real, exact difference bias should be vec3(1,1,1)
		float d = vec3_len(vec3_sub(pos, section->center));
		if (d < shortest_distance) {
			shortest_distance = d;
			nearest_section = section;
		}

		section = section->next;
	}

	if (junction) {
		section = junction;
		for (int i = 0; i < TRACK_SEARCH_LOOK_AHEAD; i++) {
			float d = vec3_len(vec3_sub(pos, section->center));
			if (d < shortest_distance) {
				shortest_distance = d;
				nearest_section = section;
			}

			if (flags_is(junction->flags, SECTION_JUNCTION_START)) {
				section = section->next;
			}
			else {
				section = section->prev;
			}
		}
	}

	if (distance != NULL) {
		*distance = shortest_distance;
	}
	return nearest_section;
}


section_t *track_nearest_section_qy(vec3_t pos, section_t *section, float *distance) {
	// Start search several sections before current section

	for (int i = 0; i < TRACK_SEARCH_LOOK_BACK; i++) {
		section = section->prev;
	}

	// Find vector from ship center to track section under
	// consideration
	float shortest_distance = 1000000000.0;
	section_t *nearest_section = section;
	section_t *junction = NULL;
	for (int i = 0; i < TRACK_SEARCH_LOOK_AHEAD; i++) {
		if (section->junction) {
			junction = section->junction;
		}

		// Some callers of this function want to de-emphazise the .y component
		// of the difference, hence the multiplication with the bias vector.
		// For the real, exact difference bias should be vec3(1,1,1)
		vec3_t possubcenter = vec3_sub(pos, section->center);
		possubcenter.y *= 0.25f;
		float d = vec3_len(possubcenter);
		if (d < shortest_distance) {
			shortest_distance = d;
			nearest_section = section;
		}

		section = section->next;
	}

	if (junction) {
		section = junction;
		for (int i = 0; i < TRACK_SEARCH_LOOK_AHEAD; i++) {
			vec3_t possubcenter = vec3_sub(pos, section->center);
			possubcenter.y *= 0.25f;
			float d = vec3_len(possubcenter);
			if (d < shortest_distance) {
				shortest_distance = d;
				nearest_section = section;
			}

			if (flags_is(junction->flags, SECTION_JUNCTION_START)) {
				section = section->next;
			}
			else {
				section = section->prev;
			}
		}
	}

	if (distance != NULL) {
		*distance = shortest_distance;
	}
	return nearest_section;
}
