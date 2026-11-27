#ifndef RENDER_STATS_H
#define RENDER_STATS_H

// -----------------------------------------------------------------------------
// TEMPORARY DIAGNOSTIC INSTRUMENTATION - it does not change how anything is
// drawn. It counts events and measures the time spent in track_draw() for
// each view, to compare the classic and the optimized drawing.
//
// RENDER_STATS selects what is compiled in:
//   0  nothing at all (default): the game is exactly the same as without this file
//   1  event counters only
//   2  timers only (the least intrusive way to measure the time)
//   3  counters and timers
//
// After changing this value, run "make clean" then "make".
// -----------------------------------------------------------------------------
#ifndef RENDER_STATS
#define RENDER_STATS 0
#endif

#if RENDER_STATS

#include <stdint.h>

#define RENDER_STATS_VIEWS 4

typedef struct {
	// ---- optimized path: shared vertices (render_dc.c)
	uint32_t vtx_requests;      // track_vertex(): vertices asked by the faces
	uint32_t vtx_hits;          // ... found in the cache
	uint32_t vtx_misses;        // ... not in the cache (transformed)
	uint32_t xform_shared;      // real transformations done by the shared path
	uint32_t faces_in;          // render_track_quad(): faces processed
	uint32_t faces_rejected;    // ... rejected: completely outside of the view
	uint32_t faces_fallback;    // ... given to render_quad() (near plane)
	uint32_t faces_sent;        // ... sent with quad_send() by the shared path

	// ---- sections (track.c)
	uint32_t sections_culled;   // rejected by the frustum culling
	uint32_t sections_partial;  // drawn, crossing the border of the view
	uint32_t sections_inside;   // drawn, completely inside (no clipping tests)
	uint32_t classic_sections;  // drawn by the classic path
	uint32_t classic_faces;     // faces of these sections

	// ---- render_quad() / quad_send() while the track is drawn (render_dc.c)
	uint32_t quad_calls;        // render_quad() calls
	uint32_t quad_rejected;     // ... rejected by its clipping tests
	uint32_t xform_classic;     // real transformations in render_quad() (4 per call)
	uint32_t quads_to_pvr;      // quad_send() calls: quads sent to the PowerVR
} render_stats_t;

extern render_stats_t render_stats;

#define STAT_FIELDS (sizeof(render_stats_t) / sizeof(uint32_t))

#if RENDER_STATS & 1
#define STAT_INC(field) (render_stats.field++)
#define STAT_ADD(field, n) (render_stats.field += (n))
#else
#define STAT_INC(field) ((void)0)
#define STAT_ADD(field, n) ((void)0)
#endif

// Tells render_quad() / quad_send() that the track is being drawn, and times
// track_draw() for the view of g.render_pilot.
uint64_t render_stats_track_begin(void);
void render_stats_track_end(uint64_t start, int view);

// Once per frame, after everything is drawn: averages over 60 frames.
void render_stats_frame_end(void);
void render_stats_reset(void);   // forgets the averages (the mode has changed)
int render_stats_ready(void);    // 1 once a full 60 frames average is available
const render_stats_t *render_stats_average(void);
uint32_t render_stats_view_us(int view);

#define STAT_TRACK_BEGIN() uint64_t stat_track_start = render_stats_track_begin()
#define STAT_TRACK_END(view) render_stats_track_end(stat_track_start, (view))

#else // !RENDER_STATS

#define STAT_INC(field) ((void)0)
#define STAT_ADD(field, n) ((void)0)
#define STAT_TRACK_BEGIN() ((void)0)
#define STAT_TRACK_END(view) ((void)0)

#endif // RENDER_STATS

#endif
