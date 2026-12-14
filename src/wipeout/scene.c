#include "../mem.h"
#include "../utils.h"
#include "../system.h"

#include "object.h"
#include "track.h"
#include "ship.h"
#include "weapon.h"
#include "scene.h"
#include "droid.h"
#include "camera.h"
#include "object.h"
#include "game.h"


#define SCENE_START_BOOMS_MAX 4
#define SCENE_OIL_PUMPS_MAX 2
#define SCENE_RED_LIGHTS_MAX 4
#define SCENE_STANDS_MAX 20

static Object *scene_objects;
static void scene_find_opaque_objects(void);
static void scene_build_cells(void);
static Object *sky_object;
static vec3_t sky_offset;

static Object *start_booms[SCENE_START_BOOMS_MAX];
static int start_booms_len;

static Object *oil_pumps[SCENE_OIL_PUMPS_MAX];
static int oil_pumps_len;

static Object *red_lights[SCENE_RED_LIGHTS_MAX];
static int red_lights_len;

typedef struct {
	sfx_t *sfx;
	vec3_t pos;
} scene_stand_t;
static scene_stand_t stands[SCENE_STANDS_MAX];
static int stands_len;

static struct {
	bool enabled;
	GT4	*primitives[80];
	int16_t *coords[80];
	int16_t grey_coords[80];
} aurora_borealis;

void scene_pulsate_red_light(Object *obj);
void scene_move_oil_pump(Object *obj);
void scene_update_aurora_borealis(void);

extern global_render_state_t render_state;
pvr_poly_hdr_t sky_hdr;

void scene_load(const char *base_path, float sky_y_offset) {
	texture_list_t scene_textures = image_get_compressed_textures(get_path(base_path, "scene.cmp"));
	scene_objects = objects_load(get_path(base_path, "scene.prm"), scene_textures);

	render_state.load_OP = 1;
	texture_list_t sky_textures = image_get_compressed_textures(get_path(base_path, "sky.cmp"));
	render_state.load_OP = 0;
	sky_object = objects_load(get_path(base_path, "sky.prm") , sky_textures);
	scene_find_opaque_objects();
	scene_build_cells();
	sky_offset = vec3(0, sky_y_offset, 0);

	// Collect all objects that need to be updated each frame
	start_booms_len = 0;
	oil_pumps_len = 0;
	red_lights_len = 0;
	stands_len = 0;

	Object *obj = scene_objects;
	while (obj) {
		mat4_set_translation(obj->mat, obj->origin);
		// step 27: the polygons in the compact format (split screen), except
		// for the objects whose colors change (scene_set_start_booms,
		// scene_pulsate_red_light)
		if (obj->extent != OBJNAME_START && obj->extent != OBJNAME_REDL) {
			object_compact_build(obj);
		}

		if (obj->extent == OBJNAME_START) {
			error_if(start_booms_len >= SCENE_START_BOOMS_MAX, "SCENE_START_BOOMS_MAX reached");
			start_booms[start_booms_len++] = obj;
		}
		else if (obj->extent == OBJNAME_REDL) {
			error_if(red_lights_len >= SCENE_RED_LIGHTS_MAX, "SCENE_RED_LIGHTS_MAX reached");
			red_lights[red_lights_len++] = obj;
		}
		else if (obj->extent == OBJNAME_DONKEY) {
			error_if(oil_pumps_len >= SCENE_OIL_PUMPS_MAX, "SCENE_OIL_PUMPS_MAX reached");
			oil_pumps[oil_pumps_len++] = obj;
		}
		else if (obj->extent == OBJNAME_LOSTAD || obj->extent == OBJNAME_STAD_ || obj->extent == OBJNAME_NEWSTAD_) {
			error_if(stands_len >= SCENE_STANDS_MAX, "SCENE_STANDS_MAX reached");
			stands[stands_len++] = (scene_stand_t){.sfx = NULL, .pos = obj->origin};
		}
		obj = obj->next;
	}

	aurora_borealis.enabled = false;
}

void scene_init(void) {
	scene_set_start_booms(0);
	for (int i = 0; i < stands_len; i++) {
		stands[i].sfx = sfx_reserve_loop(SFX_CROWD);
	}
}

void scene_update(void) {
	for (int i = 0; i < red_lights_len; i++) {
		scene_pulsate_red_light(red_lights[i]);
	}
	for (int i = 0; i < oil_pumps_len; i++) {
		scene_move_oil_pump(oil_pumps[i]);
	}

	for (int i = 0; i < stands_len; i++) {
		sfx_set_position(stands[i].sfx, stands[i].pos, vec3(0, 0, 0), 0.4);
	}

	if (aurora_borealis.enabled) {
		scene_update_aurora_borealis();
	}
}

extern pvr_vertex_t vs[5];
extern pvr_dr_state_t dr_state;

void scene_draw_sky(camera_t *camera) {
	// Sky
	// get a ~5% boost in FPS by disabling interrupts around object draw
	// significantly fewer cache misses due to interrupt handlers
	render_set_depth_write(false);
	mat4_set_translation(sky_object->mat, vec3_add(camera->position, sky_offset));
	//irq_disable();
	object_draw(sky_object, sky_object->mat);
	//irq_enable();

	render_set_depth_write(true);
}

void scene_draw(camera_t *camera) {
	scene_draw_sky(camera);

	// sky rendering uses open OP list
	// close it and open TR for everything else
	pvr_list_finish();
 	pvr_list_begin(PVR_LIST_TR_POLY);
	pvr_dr_init(&dr_state);

	scene_draw_objects(camera);
}

// Step 22: an object of the scenery is opaque if it has no sprite and none of
// its textures has a transparent texel (the colors of the scenery are all
// opaque). 81 to 100 % of the polygons of the scenery, depending on the circuit.
static void scene_find_opaque_objects(void) {
	for (Object *o = scene_objects; o; o = o->next) {
		int opaque = 1;
		Prm poly = {.primitive = o->primitives};
		for (int i = 0; i < o->primitives_len && opaque; i++) {
			int16_t tex = -1;
			int size = 0;
			switch (poly.primitive->type) {
			case PRM_TYPE_F3:  size = sizeof(F3); break;
			case PRM_TYPE_F4:  size = sizeof(F4); break;
			case PRM_TYPE_G3:  size = sizeof(G3); break;
			case PRM_TYPE_G4:  size = sizeof(G4); break;
			case PRM_TYPE_FT3: size = sizeof(FT3); tex = poly.ft3->texture; break;
			case PRM_TYPE_FT4: size = sizeof(FT4); tex = poly.ft4->texture; break;
			case PRM_TYPE_GT3: size = sizeof(GT3); tex = poly.gt3->texture; break;
			case PRM_TYPE_GT4: size = sizeof(GT4); tex = poly.gt4->texture; break;
			default: opaque = 0; break; // sprites and anything else: transparent list
			}
			if (tex >= 0 && render_texture_has_transparency(tex)) {
				opaque = 0;
			}
			poly.ptr += size;
		}
		o->opaque = opaque;
	}
}

// Step 26: the structure of the next object asked from memory in advance
// (measurements: object_pref26 = 0, as at step 25; see object.c)
#if MESURE_AUTO
extern int object_pref26;
#define SCENE_PREF_NEXT object_pref26
#else
#define SCENE_PREF_NEXT 0 // step 32, see object.c
#endif

// Step 22: objects kept by pass 1 of scene_draw_objects_split for pass 2
#define SCENE_KEPT_MAX 512
static Object *scene_kept[4][SCENE_KEPT_MAX];
static int scene_kept_len[4];

// Step 23: the objects of the scenery are tested by cells of a grid in the
// horizontal plane (x, z), built when the circuit is loaded. A cell whose
// objects are all too far, all behind the camera or all outside the view is
// skipped at once; the objects of the other cells get the same tests as
// before, and the visible objects are drawn in the order of the list, as
// before. The positions and radii of the objects are copied into one small
// array (16 bytes each) instead of being read in the objects, spread in
// memory (two data cache misses per object and per view before).
#define SCENE_OBJECTS_MAX 1024
#define SCENE_CELLS_MAX 256
#define SCENE_CELL_SIZE 32768.0f

typedef struct {
	float x, y, z, r; // origin and radius of an object
} scene_sphere_t;

typedef struct {
	float x, y, z;   // center of the cell (middle of the origins of its objects)
	float spread;    // >= distance from the center to the origin of each object
	float reach;     // >= that distance + radius (test "behind the camera")
	float frustum_r; // >= that distance + 1.75 * radius (test "outside the view")
	uint16_t first;  // objects of the cell: scene_cell_objects[first .. first + len - 1],
	uint16_t len;    // in the order of the list
} scene_cell_t;

static scene_sphere_t __attribute__((aligned(32))) scene_spheres[SCENE_OBJECTS_MAX];
static Object *scene_object_at[SCENE_OBJECTS_MAX];
static uint16_t scene_cell_objects[SCENE_OBJECTS_MAX];
static scene_cell_t __attribute__((aligned(32))) scene_cells[SCENE_CELLS_MAX];
static int scene_cells_len;
static int scene_objects_len;
static uint8_t scene_visible[SCENE_OBJECTS_MAX]; // bit v: visible in view v (step 26)
// visible objects of the view, in list order, and the view of each (step 26:
// the opaque objects seen in all the views, object by object, see
// scene_pairs_build)
static Object *scene_seen[SCENE_OBJECTS_MAX * 4];
static uint8_t scene_seen_view[SCENE_OBJECTS_MAX * 4];
static int scene_pairs_len;

// Step 33: the box of the vertices of each object (center and half sizes, in
// world space), for the test "outside the view" of scene_cull(). The sphere of
// that test (radius 1.75 x the largest coordinate of a vertex) is about 1.5
// times larger than the object: objects near the sides of a view passed it
// with no polygon in the view, their vertices transformed for nothing (study
// on the cameras recorded at step 28: 6 to 13 % of the vertices of the
// scenery). An object whose box is completely outside one side of the view
// has all its vertices outside of that side: none of its polygons would be
// drawn (each one is skipped by its clip code), the image is the same.
typedef struct {
	float x, y, z, pad0;
	float ex, ey, ez, pad1;
} scene_box_t;
static scene_box_t __attribute__((aligned(32))) scene_boxes[SCENE_OBJECTS_MAX];
// margin of the test, in world units (rounding of the planes and of the clip
// codes computed from the transformed vertices)
#define SCENE_BOX_MARGIN 16.0f

#if MESURE_AUTO
int scene_box33 = 1; // measurements: 0 = without the test of the boxes, as at step 32
#else
#define scene_box33 1
#endif

static void scene_box_build(scene_box_t *b, const Object *o) {
	*b = (scene_box_t){o->origin.x, o->origin.y, o->origin.z, 0, 0, 0, 0, 0};
	// sprites (trees...) are bigger than their vertex: no box, only the sphere
	Prm poly = {.primitive = o->primitives};
	for (int i = 0; i < o->primitives_len; i++) {
		int size = 0;
		switch (poly.primitive->type) {
		case PRM_TYPE_F3:  size = sizeof(F3); break;
		case PRM_TYPE_F4:  size = sizeof(F4); break;
		case PRM_TYPE_G3:  size = sizeof(G3); break;
		case PRM_TYPE_G4:  size = sizeof(G4); break;
		case PRM_TYPE_FT3: size = sizeof(FT3); break;
		case PRM_TYPE_FT4: size = sizeof(FT4); break;
		case PRM_TYPE_GT3: size = sizeof(GT3); break;
		case PRM_TYPE_GT4: size = sizeof(GT4); break;
		default:
			b->ex = b->ey = b->ez = 1e30f;
			return;
		}
		poly.ptr += size;
	}
	if (o->vertices_len <= 0) {
		return;
	}
	if (o->extent == OBJNAME_DONKEY) {
		// the oil pumps turn (scene_move_oil_pump): a cube that holds the
		// sphere of the vertices around the origin, in any position
		float r = 0;
		for (int i = 0; i < o->vertices_len; i++) {
			const vector_t *v = &o->vertices[i];
			float d = sqrtf(v->x * v->x + v->y * v->y + v->z * v->z);
			if (d > r) r = d;
		}
		b->ex = b->ey = b->ez = r;
		return;
	}
	float lo_x = o->vertices[0].x, hi_x = lo_x;
	float lo_y = o->vertices[0].y, hi_y = lo_y;
	float lo_z = o->vertices[0].z, hi_z = lo_z;
	for (int i = 1; i < o->vertices_len; i++) {
		const vector_t *v = &o->vertices[i];
		if (v->x < lo_x) lo_x = v->x;
		if (v->x > hi_x) hi_x = v->x;
		if (v->y < lo_y) lo_y = v->y;
		if (v->y > hi_y) hi_y = v->y;
		if (v->z < lo_z) lo_z = v->z;
		if (v->z > hi_z) hi_z = v->z;
	}
	b->x += (lo_x + hi_x) * 0.5f;
	b->y += (lo_y + hi_y) * 0.5f;
	b->z += (lo_z + hi_z) * 0.5f;
	b->ex = (hi_x - lo_x) * 0.5f;
	b->ey = (hi_y - lo_y) * 0.5f;
	b->ez = (hi_z - lo_z) * 0.5f;
}

// 0 = the box is completely outside of one side of the view (an: absolute
// values of the normals of the planes)
static inline __attribute__((always_inline)) int scene_box_in_view(const float (*planes)[4], const float (*an)[3], const scene_box_t *b) {
	for (int i = 0; i < 6; i++) {
		float d =
			planes[i][0] * b->x +
			planes[i][1] * b->y +
			planes[i][2] * b->z +
			planes[i][3];
		float e = an[i][0] * b->ex + an[i][1] * b->ey + an[i][2] * b->ez;
		if (d < -e - SCENE_BOX_MARGIN) {
			return 0;
		}
	}
	return 1;
}

static void scene_build_cells(void) {
	int n = 0;
	float min_x = 0, max_x = 0, min_z = 0, max_z = 0;
	for (Object *o = scene_objects; o; o = o->next) {
		error_if(n >= SCENE_OBJECTS_MAX, "SCENE_OBJECTS_MAX reached");
		scene_spheres[n] = (scene_sphere_t){o->origin.x, o->origin.y, o->origin.z, o->radius};
		scene_object_at[n] = o;
		scene_box_build(&scene_boxes[n], o);
		if (n == 0 || o->origin.x < min_x) min_x = o->origin.x;
		if (n == 0 || o->origin.x > max_x) max_x = o->origin.x;
		if (n == 0 || o->origin.z < min_z) min_z = o->origin.z;
		if (n == 0 || o->origin.z > max_z) max_z = o->origin.z;
		n++;
	}
	scene_objects_len = n;

	float size = SCENE_CELL_SIZE;
	int nx, nz;
	while (1) {
		nx = (int)((max_x - min_x) / size) + 1;
		nz = (int)((max_z - min_z) / size) + 1;
		if (nx * nz <= SCENE_CELLS_MAX) {
			break;
		}
		size *= 2.0f;
	}

	// cells in grid order, objects of each cell in list order
	scene_cells_len = 0;
	int k = 0;
	for (int c = 0; c < nx * nz; c++) {
		int first = k;
		float lo_x = 0, hi_x = 0, lo_y = 0, hi_y = 0, lo_z = 0, hi_z = 0;
		for (int i = 0; i < n; i++) {
			const scene_sphere_t *s = &scene_spheres[i];
			int cx = (int)((s->x - min_x) / size);
			int cz = (int)((s->z - min_z) / size);
			if (cx >= nx) cx = nx - 1;
			if (cz >= nz) cz = nz - 1;
			if (cz * nx + cx != c) {
				continue;
			}
			if (k == first || s->x < lo_x) lo_x = s->x;
			if (k == first || s->x > hi_x) hi_x = s->x;
			if (k == first || s->y < lo_y) lo_y = s->y;
			if (k == first || s->y > hi_y) hi_y = s->y;
			if (k == first || s->z < lo_z) lo_z = s->z;
			if (k == first || s->z > hi_z) hi_z = s->z;
			scene_cell_objects[k++] = i;
		}
		if (k == first) {
			continue;
		}
		scene_cell_t *cell = &scene_cells[scene_cells_len++];
		cell->x = (lo_x + hi_x) * 0.5f;
		cell->y = (lo_y + hi_y) * 0.5f;
		cell->z = (lo_z + hi_z) * 0.5f;
		float spread = 0, reach = 0, frustum_r = 0;
		for (int j = first; j < k; j++) {
			const scene_sphere_t *s = &scene_spheres[scene_cell_objects[j]];
			float dx = s->x - cell->x, dy = s->y - cell->y, dz = s->z - cell->z;
			float d = sqrtf(dx * dx + dy * dy + dz * dz);
			if (d > spread) spread = d;
			if (d + s->r > reach) reach = d + s->r;
			if (d + s->r * 1.75f > frustum_r) frustum_r = d + s->r * 1.75f;
		}
		// margins: the tests of the cells must never skip an object that
		// its own tests would keep (rounding, approximate square roots)
		cell->spread = spread * 1.01f + 64.0f;
		cell->reach = reach * 1.01f + 64.0f;
		cell->frustum_r = frustum_r * 1.01f + 64.0f;
		cell->first = first;
		cell->len = k - first;
	}
}

// Same test as render_sphere_frustum() (0 = completely outside of the view)
static inline __attribute__((always_inline)) int scene_sphere_in_view(const float (*planes)[4], vec3_t center, float radius) {
	for (int i = 0; i < 6; i++) {
		float d =
			planes[i][0] * center.x +
			planes[i][1] * center.y +
			planes[i][2] * center.z +
			planes[i][3];
		if (d < -radius) {
			return 0;
		}
	}
	return 1;
}

// Fills scene_seen[] with the objects seen from camera, in list order, and
// returns their number (view: the view of these objects in scene_seen_view[]).
// Called once per view before drawing: it runs alone, so it does not need a
// place in the code cache shared with the drawing code.
// Step 26, all_views = 1: only sets bit view of scene_visible[] for the
// objects seen (the bits of the other views are kept, and all are cleared for
// view 0); scene_pairs_build() then makes the list, once for all the views.
// Step 35b: distance from p to the box b, squared (0 inside it; 0 for a box of
// sprites, 1e30 wide)
static inline __attribute__((always_inline)) float scene_box_dist_sq(vec3_t p, const scene_box_t *b) {
	float dx = fmaxf(fabsf(p.x - b->x) - b->ex, 0.0f);
	float dy = fmaxf(fabsf(p.y - b->y) - b->ey, 0.0f);
	float dz = fmaxf(fabsf(p.z - b->z) - b->ez, 0.0f);
	return dx * dx + dy * dy + dz * dz;
}

// drawdist: scenery distance, squared. near_sq (step 35b): an object farther
// than it (its origin) is drawn only if its box comes nearer than it; >=
// drawdist: no such test
static int __attribute__((noinline)) scene_cull(camera_t *camera, float drawdist, float near_sq, int frustum, int view, int all_views) {
	vec3_t cam_pos = camera->position;
	vec3_t cam_dir = camera_forward(camera);
	const float (*planes)[4] = render_frustum_planes();
	float maxdist = sqrtf(drawdist) * 1.01f + 64.0f;
	const uint8_t bit = 1 << view;
	float an[6][3];
	for (int i = 0; i < 6; i++) {
		an[i][0] = fabsf(planes[i][0]);
		an[i][1] = fabsf(planes[i][1]);
		an[i][2] = fabsf(planes[i][2]);
	}
	const int box = frustum && scene_box33;

	if (!all_views || view == 0) {
		memset(scene_visible, 0, scene_objects_len);
	}
	for (int c = 0; c < scene_cells_len; c++) {
		const scene_cell_t *cell = &scene_cells[c];
		vec3_t center = vec3(cell->x, cell->y, cell->z);
		vec3_t diff = vec3_sub(cam_pos, center);
		if (vec3_dot(diff, cam_dir) >= cell->reach) {
			continue; // all behind the camera
		}
		if (sqrtf(vec_fipr(diff)) >= maxdist + cell->spread) {
			continue; // all too far
		}
		if (frustum && !scene_sphere_in_view(planes, center, cell->frustum_r)) {
			continue; // all outside the view
		}
		const uint16_t *index = &scene_cell_objects[cell->first];
		for (int j = 0; j < cell->len; j++) {
			int i = index[j];
			const scene_sphere_t *s = &scene_spheres[i];
			vec3_t origin = vec3(s->x, s->y, s->z);
			vec3_t odiff = vec3_sub(cam_pos, origin);
			float cam_dot = vec3_dot(odiff, cam_dir);
			float dist_sq = vec_fipr(odiff);
			if (
				cam_dot < s->r &&
				dist_sq < drawdist &&
				(dist_sq < near_sq || scene_box_dist_sq(cam_pos, &scene_boxes[i]) < near_sq) &&
				(!frustum || scene_sphere_in_view(planes, origin, s->r * 1.75f)) &&
				(!box || scene_box_in_view(planes, (const float (*)[3])an, &scene_boxes[i]))
			) {
				scene_visible[i] |= bit;
			}
		}
	}
	if (all_views) {
		return 0;
	}

	int seen = 0;
	for (int i = 0; i < scene_objects_len; i++) {
		if (scene_visible[i]) {
			scene_seen_view[seen] = view;
			scene_seen[seen++] = scene_object_at[i];
		}
	}
	return seen;
}

// -----------------------------------------------------------------------------
// Step 35b: 3-4 player split screen. The image rate drops at the same places of
// each circuit (console measurements 24 and 25): there, the views hold 1.5 to
// 2.2 times more scenery than elsewhere. At these places, the scenery distance
// is SPLIT_HOT_DIST times the usual one. It changes over SPLIT_HOT_RAMP
// sections before and after a place: with the HIGH distance, it shrinks by
// about 1150 units a section, less than the length of a section (1500 to 1900
// units), so the objects ahead come nearer faster and do not disappear.
// A place is a range of positions along the lap of the ship of the view
// (0 = the section just after the start line, as in the measurements), for
// the Venom class (the Rapier class has other tracks).
// Everywhere, the reduced distance is at most the HIGH one: near its start
// line, TERRAMAX keeps a distance 2.7 times longer (256000, for 1 player).
// The reduced distance does not cut a big object near the camera: an object
// is left out only if its whole box is farther than it (scene_cull).
#define SPLIT_HOT_DIST 0.7f
#define SPLIT_HOT_RAMP 16
#define SPLIT_HOT_PLACES 3

#if MESURE_AUTO
int scene_hot35 = 1; // measurements: 0 = scenery distance as at step 35
float scene_hot35_dist = SPLIT_HOT_DIST; // verification: other factors
#define HOT35 scene_hot35
#define HOT35_DIST scene_hot35_dist
#else
#define HOT35 1
#define HOT35_DIST SPLIT_HOT_DIST
#endif

static const int16_t scene_hot_places[NUM_CIRCUTS][SPLIT_HOT_PLACES][2] = {
	[CIRCUT_ALTIMA_VII]   = {{180, 270}},
	[CIRCUT_KARBONIS_V]   = {{190, 210}},
	[CIRCUT_KORODERA]     = {{80, 110}, {400, 410}, {500, 530}},
	[CIRCUT_ARRIDOS_IV]   = {{290, 320}},
	[CIRCUT_SILVERSTREAM] = {{340, 363}},
	[CIRCUT_FIRESTAR]     = {{50, 70}, {230, 260}, {340, 370}},
};

// Factor of the squared scenery distance for a ship at section s
static float scene_hot_factor_sq(const section_t *s) {
	const int total = g.track.total_section_nums;
	if (g.race_class != RACE_CLASS_VENOM || g.circut < 0 || g.circut >= NUM_CIRCUTS || total <= 0) {
		return 1.0f;
	}
	const int line = def.circuts[g.circut].settings[g.race_class].start_line_pos;
	const int pos = ((s->num - line - 1) % total + total) % total;
	float f = 1.0f;
	for (int k = 0; k < SPLIT_HOT_PLACES; k++) {
		const int a = scene_hot_places[g.circut][k][0];
		const int b = scene_hot_places[g.circut][k][1];
		if (a == 0 && b == 0) {
			break;
		}
		const int into = ((pos - a) % total + total) % total;
		if (into <= b - a) {
			f = HOT35_DIST;
			break;
		}
		const int before = ((a - pos) % total + total) % total; // sections before the place
		const int after = into - (b - a);                       // sections after it
		const int d = before < after ? before : after;
		if (d <= SPLIT_HOT_RAMP) {
			float k_d = HOT35_DIST + (1.0f - HOT35_DIST) * (float)d / (float)(SPLIT_HOT_RAMP + 1);
			if (k_d < f) {
				f = k_d;
			}
		}
	}
	return f * f;
}

// scenery/object draw distance for the ship of the current viewport, squared;
// *near_sq: the reduced one of step 35b (scene_cull), drawdist if none. Not
// inlined: scene_draw_objects_split keeps its size in the code cache (CODE_DRAW)
static float __attribute__((noinline)) scene_drawdist(float *near_sq) {
	const section_t *s = &g.track.sections[g.ships[g.render_pilot].section_num];
	const float d = s->scenedist * draw_dist_factor_sq();
	float n = d;
	if (HOT35 && g.num_players >= 3 && !g.is_attract_mode) {
		n = s->scenedist;
		if (n > track_scene_high_distsq) {
			n = track_scene_high_distsq;
		}
		n *= scene_hot_factor_sq(s) * draw_dist_factor_sq();
	}
	*near_sq = n;
	return d;
}

// -----------------------------------------------------------------------------
// Step 26: in split screen, the opaque objects of the scenery are drawn for
// all the views, object by object, instead of view by view: an object seen in
// several views is read from memory once (its polygons, its vertices) and
// drawn for each of them while it is in the data cache. The image is the same:
// each tile of the screen belongs to one view only, and the polygons of a view
// reach the graphics chip in the same order as before (objects in list order,
// the sky of each view before its objects). Between two objects that are not
// drawn in the same view, render_view_select() changes the view.
// race_draw_split(): for each view, its sky, then scene_cull_view() and
// render_view_save(); then scene_pairs_build() and
// scene_draw_objects_split(camera, last view, 3).

// Objects seen from camera in view (bit view of scene_visible[])
void scene_cull_view(camera_t *camera, int view) {
	float near_sq;
	float drawdist = scene_drawdist(&near_sq);
	scene_cull(camera, drawdist, near_sq, 1, view, 1);
}

// The list of the pass 3: (object, view) of every opaque object seen. In each
// view, the objects come in list order, as before. An object seen in several
// views is drawn in all of them one after the other (it stays in the data
// cache). An object seen in one view only waits in scene_waiting[view] until
// an object seen in several views, including that one, comes (or the end of
// the list): the objects of a view are then drawn together, without a change
// of view between two of them. The objects that are not opaque are kept for
// pass 2 of their views, in list order, as by pass 1.
static Object *scene_waiting[4][SCENE_OBJECTS_MAX];
static int scene_waiting_len[4];

static inline int scene_pair_add(int n, Object *o, int v) {
	scene_seen[n] = o;
	scene_seen_view[n] = v;
	return n + 1;
}

// the objects waiting in view v, then none
static int scene_waiting_flush(int n, int v) {
	for (int k = 0; k < scene_waiting_len[v]; k++) {
		n = scene_pair_add(n, scene_waiting[v][k], v);
	}
	scene_waiting_len[v] = 0;
	return n;
}

void scene_pairs_build(int num_views) {
	int n = 0;
	int cur = num_views - 1; // the view set when pass 3 begins
	for (int v = 0; v < num_views; v++) {
		scene_kept_len[v] = 0;
		scene_waiting_len[v] = 0;
	}
	for (int i = 0; i < scene_objects_len; i++) {
		unsigned m = scene_visible[i];
		if (!m) {
			continue;
		}
		Object *o = scene_object_at[i];
		if (!o->opaque) {
			for (int v = 0; v < num_views; v++) {
				if ((m >> v) & 1) {
					if (scene_kept_len[v] < SCENE_KEPT_MAX) {
						scene_kept[v][scene_kept_len[v]++] = o;
					}
				}
			}
			continue;
		}
		if ((m & (m - 1)) == 0) {
			// seen in one view only: waits
			int v = __builtin_ctz(m);
			scene_waiting[v][scene_waiting_len[v]++] = o;
			continue;
		}
		// seen in several views: first the objects waiting in these views
		// (the current view first), the last of them becoming the current view
		if (((m >> cur) & 1) && scene_waiting_len[cur]) {
			n = scene_waiting_flush(n, cur);
		}
		for (int v = 0; v < num_views; v++) {
			if (((m >> v) & 1) && scene_waiting_len[v]) {
				n = scene_waiting_flush(n, v);
				cur = v;
			}
		}
		// then this object in each of them, the current view first
		if ((m >> cur) & 1) {
			n = scene_pair_add(n, o, cur);
			m &= ~(1u << cur);
		}
		for (int v = 0; m; v++) {
			if ((m >> v) & 1) {
				n = scene_pair_add(n, o, v);
				m &= ~(1u << v);
				cur = v;
			}
		}
	}
	// the objects still waiting, the current view first
	n = scene_waiting_flush(n, cur);
	for (int v = 0; v < num_views; v++) {
		n = scene_waiting_flush(n, v);
	}
	scene_pairs_len = n;
}

#if MESURE_AUTO
// Measurements: 1 = the loop over all the objects, as before step 23. Only
// with MESURE_SCENE_OLD 1: it makes the drawing code bigger (code cache).
int scene_cull_old = 0;
#endif

// Draws the objects of the scenery seen from camera. Pass 0: all of them (one
// list). Split screen, step 22: pass 1 draws the opaque objects visible in
// viewport view and keeps the others, pass 2 draws the ones kept. Step 26:
// pass 3 draws the opaque objects of all the views, object by object (list of
// scene_pairs_build(); view: the view set when it begins), instead of pass 1.
// One function for all, so that the code of the scenery loop stays small in
// the instruction cache (CODE_DRAW).
void CODE_DRAW scene_draw_objects_split(camera_t *camera, int view, int pass) {
	if (pass == 2) {
		for (int i = 0; i < scene_kept_len[view]; i++) {
			Object *object = scene_kept[view][i];
			object_draw(object, object->mat);
		}
		return;
	}

	// scenery/object draw distance for the ship of the current viewport
	float near_sq;
	float drawdist = scene_drawdist(&near_sq);

	// In split screen, the objects outside the viewport are culled too.
	int frustum = pass || !(g.num_players < 2 || render_classic_path());
	int keep = pass; // passes 1 and 3: keep the objects that are not opaque
	int kept = 0;

#if MESURE_AUTO && MESURE_SCENE_OLD
	if (scene_cull_old) {
		vec3_t cam_pos = camera->position;
		vec3_t cam_dir = camera_forward(camera);
		for (Object *object = scene_objects; object; object = object->next) {
			__asm__("" : "+r"(frustum), "+r"(keep));
			vec3_t diff = vec3_sub(cam_pos, object->origin);
			float cam_dot = vec3_dot(diff, cam_dir);
			float dist_sq = vec_fipr(diff);
			if (
				cam_dot < object->radius &&
				dist_sq < drawdist &&
				(!frustum || render_sphere_frustum(object->origin, object->radius * 1.75f))
			) {
				if (!keep || object->opaque) {
					object_draw(object, object->mat);
				}
				else if (kept < SCENE_KEPT_MAX) {
					scene_kept[view][kept++] = object;
				}
			}
		}
		if (pass) {
			scene_kept_len[view] = kept;
		}
		return;
	}
#endif

	int seen = (pass == 3) ? scene_pairs_len : scene_cull(camera, drawdist, near_sq, frustum, view, 0);
	int cur = view;
	for (int i = 0; i < seen; i++) {
		// one loop for the passes: without this, the compiler would make a
		// copy of the loop for each value of keep (code cache)
		__asm__("" : "+r"(keep));
		Object *object = scene_seen[i];
		if (!keep || object->opaque) {
			const int v = scene_seen_view[i];
			if (v != cur) {
				// pass 3: the next object is drawn in another view
				cur = v;
				render_view_select(v);
			}
			if (SCENE_PREF_NEXT && i + 1 < seen) {
				// step 26: its object structure in the cache by the time it is drawn
				__builtin_prefetch(scene_seen[i + 1]);
			}
			object_draw(object, object->mat);
		}
		else if (kept < SCENE_KEPT_MAX) {
			scene_kept[view][kept++] = object;
		}
	}
	if (pass == 1) {
		scene_kept_len[view] = kept;
	}
}

void scene_draw_objects(camera_t *camera) {
	scene_draw_objects_split(camera, 0, 0);
}

void scene_set_start_booms(int light_index) {
int lights_len = 1;
//	rgba_t color = rgba(0, 0, 0, 0);
	uint32_t color = 0x00000000;

	if (light_index == 0) { // reset all 3
		lights_len = 3;
		color = 0xff202020;//rgba(0x20, 0x20, 0x20, 0xff);
	}
	else if (light_index == 1) {
		color = 0xffff0000;//rgba(0xff, 0x00, 0x00, 0xff);
	}
	else if (light_index == 2) {
		color = 0xffff8000;//rgba(0xff, 0x80, 0x00, 0xff);
	}
	else if (light_index == 3) {
		color = 0xff00ff00;//rgba(0x00, 0xff, 0x00, 0xff);
	}

	for (int i = 0; i < start_booms_len; i++) {
		Prm libPoly = {.primitive = start_booms[i]->primitives};

		for (int j = 1; j < light_index; j++) {
			libPoly.gt4 += 1;
		}

		for (int j = 0; j < lights_len; j++) {
			for (int v = 0; v < 4; v++) {
				libPoly.gt4->color[v] = color;
			}
			libPoly.gt4 += 1;
		}
	}
}


void scene_pulsate_red_light(Object *obj) {
	uint8_t r = clamp(sinf(system_cycle_time() * twopi_i754) * 128 + 128, 0, 255);
	Prm libPoly = {.primitive = obj->primitives};
	uint32_t color = 0xff000000 | (r << 16);

	for (int v = 0; v < 4; v++) {
		libPoly.gt4->color[v] = color;
	}
}

void scene_move_oil_pump(Object *pump) {
	mat4_set_yaw_pitch_roll(pump->mat, vec3(sinf(system_cycle_time() * 0.125 * twopi_i754), 0, 0));
}

void scene_init_aurora_borealis(void) {
	aurora_borealis.enabled = true;
	clear(aurora_borealis.grey_coords);

	int count = 0;
	int16_t *coords;
	float y;

	Prm poly = {.primitive = sky_object->primitives};
	for (int i = 0; i < sky_object->primitives_len; i++) {
		switch (poly.primitive->type) {
		case PRM_TYPE_GT3:
			poly.gt3 += 1;
			break;
		case PRM_TYPE_GT4:
			coords = poly.gt4->coords;
			y = sky_object->vertices[coords[0]].y;
			if (y < -6000) { // -8000
				aurora_borealis.primitives[count] = poly.gt4;
				if (y > -6800) {
					aurora_borealis.coords[count] = poly.gt4->coords;
					aurora_borealis.grey_coords[count] = -1;
				}
				else if (y < -11000) {
					aurora_borealis.coords[count] = poly.gt4->coords;
					aurora_borealis.grey_coords[count] = -2;
				}
				else {
					aurora_borealis.coords[count] = poly.gt4->coords;
				}
				count++;
			}
			poly.gt4 += 1;
			break;
		}
	}
}

#define packcol(rr,gg,bb,aa) (((aa) << 24) | ((rr) << 16) | ((gg) << 8) | (bb))

void scene_update_aurora_borealis(void) {
#define rN(n) (uint8_t)((sinf(coords[(n)] * phase) * 64.0f) + (190))
#define gN(n) (uint8_t)((sinf(coords[(n)] * (phase + 0.054f)) * 64.0f) + (190))
#define bN(n) (uint8_t)((sinf(coords[(n)] * (phase + 0.039f)) * 64.0f) + (190))

	float phase = system_time() / 30.0;
	for (int i = 0; i < 80; i++) {
		int16_t *coords = aurora_borealis.coords[i];

		if (aurora_borealis.grey_coords[i] != -2) {
			aurora_borealis.primitives[i]->color[0] = packcol(rN(0), gN(0), bN(0), 0xff);
		}
		if (aurora_borealis.grey_coords[i] != -2) {
			aurora_borealis.primitives[i]->color[1] = packcol(rN(1), gN(1), bN(1), 0xff);
		}
		if (aurora_borealis.grey_coords[i] != -1) {
			aurora_borealis.primitives[i]->color[2] = packcol(rN(2), gN(2), bN(2), 0xff);
		}

		if (aurora_borealis.grey_coords[i] != -1) {
			aurora_borealis.primitives[i]->color[3] = packcol(rN(3), gN(3), bN(3), 0xff);
		}
	}
}
