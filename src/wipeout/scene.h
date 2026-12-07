#ifndef SCENE_H
#define SCENE_H

#include "image.h"
#include "camera.h"

void scene_load(const char *path, float sky_y_offset);
void scene_draw(camera_t *camera);
void scene_draw_sky(camera_t *camera);
void scene_draw_objects(camera_t *camera);
// pass 0: all the objects (scene_draw_objects); step 22, split screen: pass 1
// draws the opaque objects visible in viewport view and keeps the others,
// pass 2 draws the ones kept
void scene_draw_objects_split(camera_t *camera, int view, int pass);
// step 26: pass 3 draws the opaque objects of all the views, object by object:
// scene_cull_view() for each view, then scene_pairs_build() (see scene.c)
void scene_cull_view(camera_t *camera, int view);
void scene_pairs_build(int num_views);
void scene_init(void);
void scene_set_start_booms(int num_lights);
void scene_init_aurora_borealis(void);
void scene_update(void);

#endif
