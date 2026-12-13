// Step 34: simplification of a model for the distant ships (see
// object_lod_build() in object.c). Plain C on simple arrays, also compiled on
// the PC by outils/lod_test.c (check of the shapes, no game code needed).
//
// Edge collapse with quadric errors (Garland and Heckbert): each vertex
// carries the sum of the squared distances to the planes of its polygons (and,
// along the open edges, to a plane across the edge, which keeps the outline of
// the open parts); the edge whose collapse costs least is merged, one vertex
// moving onto the other (no new position: each corner keeps its texture
// coordinates and its color). Until the model has `target` polygons or less.
// A collapse that would turn a triangle over is refused. Locked vertices (the
// tips of the exhaust plume, which move) are never merged. Passive polygons
// (the plume) follow the collapses of the others; a collapse that would remove
// one of them is made only if no other is possible.
//
// Polygons: n = 3 or 4 corners, in the order of the game (a quad is the strip
// 0 1 2 / 2 1 3). After the collapses, lod_poly_corners() gives the corners
// that stay: 4 (quad), 3 (triangle: from a triangle, or the first triangle of
// the strip of a quad that keeps 3 corners) or 0 (polygon gone).
#ifndef LOD_SIMPLIFY_H
#define LOD_SIMPLIFY_H

#include <math.h>
#include <stdint.h>

#define LOD_MAX_V 256
#define LOD_MAX_P 256
#ifndef LOD_LENGTH_WEIGHT
#define LOD_LENGTH_WEIGHT 1.0f // short edges first: + weight * length^4
#endif
#ifndef LOD_AREA_WEIGHT
#define LOD_AREA_WEIGHT 10.0f // + weight * (area lost)^2
#endif
#ifndef LOD_OPEN_WEIGHT
#define LOD_OPEN_WEIGHT 100.0f // weight of the planes across the open edges
#endif

typedef struct {
	int n;      // 3 or 4
	int16_t v[4]; // vertex of each corner (changes with the collapses)
	int passive;  // 1 = follows the collapses only (the exhaust plume): not
	              // counted, no plane, no edge to collapse (but never turned over)
} lod_poly_t;

// corners kept (indices 0..3 in the polygon), returns their number (0, 3, 4)
static int lod_poly_corners(const lod_poly_t *p, int k[4]) {
	const int16_t *v = p->v;
	if (p->n == 3) {
		if (v[0] == v[1] || v[1] == v[2] || v[0] == v[2]) {
			return 0;
		}
		k[0] = 0; k[1] = 1; k[2] = 2;
		return 3;
	}
	if (!(v[0] == v[1] || v[0] == v[2] || v[0] == v[3] || v[1] == v[2] || v[1] == v[3] || v[2] == v[3])) {
		k[0] = 0; k[1] = 1; k[2] = 2; k[3] = 3;
		return 4;
	}
	if (v[0] != v[1] && v[1] != v[2] && v[0] != v[2]) {
		k[0] = 0; k[1] = 1; k[2] = 2;
		return 3;
	}
	if (v[2] != v[1] && v[1] != v[3] && v[2] != v[3]) {
		k[0] = 2; k[1] = 1; k[2] = 3;
		return 3;
	}
	return 0;
}

// triangles of the corners kept (as vertex indices), returns their number
static int lod_poly_tris(const lod_poly_t *p, int t[2][3]) {
	int k[4];
	const int n = lod_poly_corners(p, k);
	if (n == 3) {
		for (int j = 0; j < 3; j++) t[0][j] = p->v[k[j]];
		return 1;
	}
	if (n == 4) {
		t[0][0] = p->v[0]; t[0][1] = p->v[1]; t[0][2] = p->v[2];
		t[1][0] = p->v[2]; t[1][1] = p->v[1]; t[1][2] = p->v[3];
		return 2;
	}
	return 0;
}

// open edges of the polygon (outline): quad 0-1, 1-3, 3-2, 2-0
static int lod_poly_edges(const lod_poly_t *p, int e[4][2]) {
	if (p->n == 3) {
		e[0][0] = 0; e[0][1] = 1; e[1][0] = 1; e[1][1] = 2; e[2][0] = 2; e[2][1] = 0;
		return 3;
	}
	e[0][0] = 0; e[0][1] = 1; e[1][0] = 1; e[1][1] = 3; e[2][0] = 3; e[2][1] = 2; e[3][0] = 2; e[3][1] = 0;
	return 4;
}

static void lod_cross(const float *a, const float *b, float *o) {
	o[0] = a[1] * b[2] - a[2] * b[1];
	o[1] = a[2] * b[0] - a[0] * b[2];
	o[2] = a[0] * b[1] - a[1] * b[0];
}

static void lod_normal(const float (*pos)[3], int a, int b, int c, float *n) {
	float u[3], w[3];
	for (int j = 0; j < 3; j++) {
		u[j] = pos[b][j] - pos[a][j];
		w[j] = pos[c][j] - pos[a][j];
	}
	lod_cross(u, w, n);
}

// adds w * plane (n unit, through p) to the quadric q (10 terms)
static void lod_q_add(float *q, const float *n, const float *p, float w) {
	const float d = -(n[0] * p[0] + n[1] * p[1] + n[2] * p[2]);
	const float a[4] = {n[0], n[1], n[2], d};
	int k = 0;
	for (int i = 0; i < 4; i++) {
		for (int j = i; j < 4; j++) {
			q[k++] += w * a[i] * a[j];
		}
	}
}

static float lod_q_eval(const float *q, const float *qb, const float *p) {
	const float a[4] = {p[0], p[1], p[2], 1};
	float s = 0;
	int k = 0;
	for (int i = 0; i < 4; i++) {
		for (int j = i; j < 4; j++) {
			const float t = (q[k] + qb[k]) * a[i] * a[j];
			s += (i == j) ? t : 2 * t;
			k++;
		}
	}
	return s;
}

static int lod_count(const lod_poly_t *poly, int np) {
	int n = 0;
	for (int i = 0; i < np; i++) {
		int k[4];
		if (!poly[i].passive && lod_poly_corners(&poly[i], k)) n++;
	}
	return n;
}

// 1 if moving vertex a onto b turns over no triangle of the polygons of a;
// *lost = area of the polygons lost by the collapse (if lost is not NULL)
static int lod_collapse_ok(const float (*pos)[3], const lod_poly_t *poly, int np, int a, int b, float *lost) {
	float before = 0, after = 0;
	for (int i = 0; i < np; i++) {
		int t[2][3];
		const int nt = lod_poly_tris(&poly[i], t);
		for (int k = 0; k < nt; k++) {
			const int *tr = t[k];
			if (tr[0] != a && tr[1] != a && tr[2] != a) continue;
			float n0[3], n1[3];
			lod_normal(pos, tr[0], tr[1], tr[2], n0);
			const float l0 = sqrtf(n0[0] * n0[0] + n0[1] * n0[1] + n0[2] * n0[2]);
			before += 0.5f * l0;
			if (tr[0] == b || tr[1] == b || tr[2] == b) continue; // goes away
			const int r0 = tr[0] == a ? b : tr[0], r1 = tr[1] == a ? b : tr[1], r2 = tr[2] == a ? b : tr[2];
			lod_normal(pos, r0, r1, r2, n1);
			const float l1 = sqrtf(n1[0] * n1[0] + n1[1] * n1[1] + n1[2] * n1[2]);
			after += 0.5f * l1;
			const float d = n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2];
			if (d <= 0.2f * l0 * l1) return 0;
		}
	}
	if (lost) *lost = before - after;
	return 1;
}

// simplifies poly[] in place, returns the number of polygons left
static int lod_simplify(int nv, const float (*pos)[3], int np, lod_poly_t *poly, const uint8_t *locked, int target) {
	static float q[LOD_MAX_V][10];
	if (nv > LOD_MAX_V || np > LOD_MAX_P) return -1;
	for (int i = 0; i < nv; i++) {
		for (int j = 0; j < 10; j++) q[i][j] = 0;
	}
	// planes of the polygons, weighted by their area
	for (int i = 0; i < np; i++) {
		int t[2][3];
		const int nt = poly[i].passive ? 0 : lod_poly_tris(&poly[i], t);
		for (int k = 0; k < nt; k++) {
			float n[3];
			lod_normal(pos, t[k][0], t[k][1], t[k][2], n);
			const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
			if (l <= 0) continue;
			for (int j = 0; j < 3; j++) n[j] /= l;
			for (int j = 0; j < 3; j++) lod_q_add(q[t[k][j]], n, pos[t[k][0]], 0.5f * l);
		}
	}
	// open edges (used by one polygon only): plane across the edge
	for (int i = 0; i < np; i++) {
		int e[4][2];
		const int ne = lod_poly_edges(&poly[i], e);
		int t[2][3];
		if (poly[i].passive || !lod_poly_tris(&poly[i], t)) continue;
		float fn[3];
		lod_normal(pos, t[0][0], t[0][1], t[0][2], fn);
		const float fl = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
		if (fl <= 0) continue;
		for (int k = 0; k < ne; k++) {
			const int a = poly[i].v[e[k][0]], b = poly[i].v[e[k][1]];
			int uses = 0;
			for (int i2 = 0; i2 < np; i2++) {
				if (poly[i2].passive) continue;
				int e2[4][2];
				const int ne2 = lod_poly_edges(&poly[i2], e2);
				for (int k2 = 0; k2 < ne2; k2++) {
					const int a2 = poly[i2].v[e2[k2][0]], b2 = poly[i2].v[e2[k2][1]];
					if ((a2 == a && b2 == b) || (a2 == b && b2 == a)) uses++;
				}
			}
			if (uses != 1) continue;
			float ed[3] = {pos[b][0] - pos[a][0], pos[b][1] - pos[a][1], pos[b][2] - pos[a][2]};
			float m[3];
			lod_cross(ed, fn, m);
			const float ml = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
			if (ml <= 0) continue;
			const float el2 = ed[0] * ed[0] + ed[1] * ed[1] + ed[2] * ed[2];
			for (int j = 0; j < 3; j++) m[j] /= ml;
			lod_q_add(q[a], m, pos[a], LOD_OPEN_WEIGHT * el2);
			lod_q_add(q[b], m, pos[a], LOD_OPEN_WEIGHT * el2);
		}
	}

	// mirror of each vertex (the ships are symmetric: x -> -x), -1 if none;
	// a collapse is made on both sides, so that the model stays symmetric
	static int16_t mirror[LOD_MAX_V];
	for (int i = 0; i < nv; i++) {
		mirror[i] = -1;
		for (int j = 0; j < nv; j++) {
			if (fabsf(pos[i][0] + pos[j][0]) < 1 && fabsf(pos[i][1] - pos[j][1]) < 1 && fabsf(pos[i][2] - pos[j][2]) < 1) {
				mirror[i] = j;
				break;
			}
		}
	}

	int left = lod_count(poly, np);
	while (left > target) {
		float best = 1e30f; // (1e29: removes a polygon of the plume)
		int ba = -1, bb = -1;
		for (int i = 0; i < np; i++) {
			int kk[4];
			if (poly[i].passive || !lod_poly_corners(&poly[i], kk)) continue;
			int e[4][2];
			const int ne = lod_poly_edges(&poly[i], e);
			for (int k = 0; k < ne; k++) {
				const int u = poly[i].v[e[k][0]], w = poly[i].v[e[k][1]];
				if (u == w) continue;
				for (int dir = 0; dir < 2; dir++) {
					const int a = dir ? w : u, b = dir ? u : w;
					if (locked[a] || locked[b]) continue;
					if (mirror[a] == b && b != a) continue; // (across the middle)
					const float dx = pos[a][0] - pos[b][0], dy = pos[a][1] - pos[b][1], dz = pos[a][2] - pos[b][2];
					const float l2 = dx * dx + dy * dy + dz * dz;
					float c = lod_q_eval(q[a], q[b], pos[b]) + LOD_LENGTH_WEIGHT * l2 * l2;
					float lost;
					if (c >= best || !lod_collapse_ok(pos, poly, np, a, b, &lost)) continue;
					c += LOD_AREA_WEIGHT * lost * lost;
					// the plume (passive polygons) goes last: a collapse that
					// would remove one of its triangles only if nothing else
					for (int i2 = 0; i2 < np && c < 1e29f; i2++) {
						if (!poly[i2].passive) continue;
						int a_in = 0, b_in = 0;
						for (int j = 0; j < poly[i2].n; j++) {
							a_in |= poly[i2].v[j] == a;
							b_in |= poly[i2].v[j] == b;
						}
						int kk2[4];
						if (a_in && b_in && lod_poly_corners(&poly[i2], kk2)) c = 1e29f;
					}
					if (c < best) {
						best = c;
						ba = a;
						bb = b;
					}
				}
			}
		}
		if (ba < 0) break;
		const int ma = mirror[ba], mb = mirror[bb];
		for (int i = 0; i < np; i++) {
			for (int k = 0; k < poly[i].n; k++) {
				if (poly[i].v[k] == ba) poly[i].v[k] = bb;
			}
		}
		for (int j = 0; j < 10; j++) q[bb][j] += q[ba][j];
		if (ma >= 0 && mb >= 0 && ma != ba && ma != bb && ma != mb && !locked[ma] && !locked[mb]
		    && lod_collapse_ok(pos, poly, np, ma, mb, NULL)) {
			for (int i = 0; i < np; i++) {
				for (int k = 0; k < poly[i].n; k++) {
					if (poly[i].v[k] == ma) poly[i].v[k] = mb;
				}
			}
			for (int j = 0; j < 10; j++) q[mb][j] += q[ma][j];
		}
		left = lod_count(poly, np);
	}
	return left;
}

#endif
