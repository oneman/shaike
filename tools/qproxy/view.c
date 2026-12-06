// view.c -- X11 (Xlib) view of the shared entity state: a map of the level
// with every entity animated from the wire, and panels that list the state
// and highlight the fields each update changed.
#include "qp.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static Display *dpy;
static Window win;
static Pixmap buf;
static GC gc;
static XFontStruct *font;
static Atom wm_delete;
static int W_, H_, fh, fw, fasc;
static unsigned long rmask, gmask, bmask;
static int rshift, gshift, bshift, rbits, gbits, bbits;

#define PANEL_W 640
#define MAPW (W_ - PANEL_W)

// view settings
static int proj = 3;          // 0 top, 1 front, 2 side, 3 angled
static float yawcam = 30;     // rotation of the angled view
static float zoom = 0.35f;    // pixels per world unit
static float pan[2];          // screen-space offset in world units
static int follow = 1, labels = 1, trails = 1, show_statics = 1;
static int show_all = 0, muted = 0, scroll = 0, selected = -1;
static int dragging, dragx, dragy;
static float freecam[3];      // camera when not following
static bspgeo_t geo;
static int have_geo;
static char geo_name[64];

// ---- colors ----

static int mask_shift(unsigned long m, int *bits)
{
	int s = 0, b = 0;
	while(m && !(m & 1)){ m >>= 1; s++; }
	while(m & 1){ m >>= 1; b++; }
	*bits = b;
	return s;
}

static unsigned long rgb(int r, int g, int b)
{
	r = r < 0 ? 0 : r > 255 ? 255 : r;
	g = g < 0 ? 0 : g > 255 ? 255 : g;
	b = b < 0 ? 0 : b > 255 ? 255 : b;
	return ((unsigned long)(r >> (8 - rbits)) << rshift)
		| ((unsigned long)(g >> (8 - gbits)) << gshift)
		| ((unsigned long)(b >> (8 - bbits)) << bshift);
}
static void color(int r, int g, int b){ XSetForeground(dpy, gc, rgb(r, g, b)); }

static void mixc(const int a[3], const int b[3], float t, int out[3])
{
	if(t < 0) t = 0;
	if(t > 1) t = 1;
	for(int i = 0; i < 3; i++) out[i] = a[i] + (b[i] - a[i]) * t;
}

// ---- text ----

static void text(int x, int y, const char *s)
{ // y is the top of the line
	XDrawString(dpy, buf, gc, x, y + fasc, s, strlen(s));
}
static void textf(int x, int y, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));
static void textf(int x, int y, const char *fmt, ...)
{
	char s[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof s, fmt, ap);
	va_end(ap);
	text(x, y, s);
}
static void rect(int x, int y, int w, int h){ XFillRectangle(dpy, buf, gc, x, y, w, h); }

// ---- projection ----

static float cam[3];

static void project(const float v[3], float *sx, float *sy, float *depth)
{
	float x = v[0] - cam[0], y = v[1] - cam[1], z = v[2] - cam[2];
	float u, w, d;
	switch(proj){
	case 0: u = x; w = y; d = z; break;
	case 1: u = x; w = z; d = -y; break;
	case 2: u = -y; w = z; d = x; break;
	default: {
		float a = yawcam * (float)M_PI / 180, c = cosf(a), s = sinf(a);
		float rx = x * c - y * s, ry = x * s + y * c;
		u = rx;
		w = ry * 0.5f + z * 0.866f;
		d = -ry * 0.866f + z * 0.5f;
	}}
	*sx = MAPW / 2.0f + (u + pan[0]) * zoom;
	*sy = H_ / 2.0f - (w + pan[1]) * zoom;
	if(depth) *depth = d;
}

static int seg_ok(float a, float b, float c, float d)
{
	const float L = 30000;
	return a > -L && a < L && b > -L && b < L && c > -L && c < L
		&& d > -L && d < L;
}

// ---- level geometry ----

void view_newmap(void)
{
	const char *name = W.nummodels > 1 ? W.models[1] : "";
	if(have_geo && !strcmp(name, geo_name)) return;
	if(have_geo) bsp_free(&geo);
	have_geo = bsp_load(name, &geo);
	snprintf(geo_name, sizeof geo_name, "%s", name);
	if(have_geo){
		wlog(2, "loaded %s: %d edges, %d submodels", name, geo.nsegs,
				geo.nsubs);
		for(int i = 0; i < 3; i++)
			freecam[i] = (geo.mins[i] + geo.maxs[i]) / 2;
	}else wlog(2, "no geometry for %s (missing game data?)", name);
	selected = -1;
}

#define NSHADE 10
static XSegment *shadeseg[NSHADE];
static int shaden[NSHADE], shadecap[NSHADE];

static void add_shade_seg(int b, float x0, float y0, float x1, float y1)
{
	if(shaden[b] == shadecap[b]){
		shadecap[b] = shadecap[b] ? shadecap[b] * 2 : 4096;
		shadeseg[b] = realloc(shadeseg[b], shadecap[b] * sizeof(XSegment));
	}
	XSegment *s = &shadeseg[b][shaden[b]++];
	s->x1 = x0; s->y1 = y0; s->x2 = x1; s->y2 = y1;
}

static void draw_world(void)
{
	if(!have_geo || !geo.nsubs) return;
	memset(shaden, 0, sizeof shaden);
	submodel_t *s = &geo.subs[0];
	for(int i = s->firstseg; i < s->firstseg + s->numsegs; i++){
		float x0, y0, x1, y1, d0, d1;
		project(geo.segs[i].v[0], &x0, &y0, &d0);
		project(geo.segs[i].v[1], &x1, &y1, &d1);
		if(!seg_ok(x0, y0, x1, y1)) continue;
		if((x0 < 0 && x1 < 0) || (x0 > MAPW && x1 > MAPW)
				|| (y0 < 0 && y1 < 0) || (y0 > H_ && y1 > H_))
			continue;
		float d = (d0 + d1) / 2; // brighter when nearer the camera height
		int b = (int)((d + 700) / 1400 * NSHADE);
		b = b < 0 ? 0 : b >= NSHADE ? NSHADE - 1 : b;
		add_shade_seg(b, x0, y0, x1, y1);
	}
	for(int b = 0; b < NSHADE; b++){
		float t = (float)b / (NSHADE - 1);
		color(30 + 60 * t, 42 + 78 * t, 60 + 100 * t);
		if(shaden[b]) XDrawSegments(dpy, buf, gc, shadeseg[b], shaden[b]);
	}
}

static int submodel_of(int mi)
{
	if(mi <= 0 || mi >= W.nummodels || W.models[mi][0] != '*') return -1;
	int n = atoi(W.models[mi] + 1);
	return have_geo && n > 0 && n < geo.nsubs ? n : -1;
}

// ---- entities ----

enum { K_PLAYER, K_MONSTER, K_ITEM, K_MISSILE, K_GIB, K_BRUSH, K_SPRITE,
	K_OTHER };
static const int kind_color[][3] = {
	{ 80, 230, 255 }, { 255, 90, 80 }, { 250, 220, 90 }, { 255, 160, 40 },
	{ 170, 60, 60 }, { 220, 150, 90 }, { 230, 230, 230 }, { 120, 220, 120 }
};

static int kind_of(int mi)
{
	if(mi <= 0 || mi >= W.nummodels) return K_OTHER;
	const char *n = W.models[mi];
	if(n[0] == '*') return K_BRUSH;
	if(strstr(n, ".spr")) return K_SPRITE;
	if(strstr(n, "player")) return K_PLAYER;
	static const char *missiles[] = { "missile", "spike", "grenade",
		"laser", "lavaball", "bolt", "w_spike", "k_spike", "v_spike",
		"zom_gib", "teleport", NULL };
	static const char *items[] = { "/b_", "/g_", "/w_", "armor",
		"backpack", "/i_", "invul", "invis", "quaddama", "suit",
		"end", "/v_", NULL };
	static const char *gibs[] = { "gib", "/h_", NULL };
	for(int i = 0; gibs[i]; i++) if(strstr(n, gibs[i])) return K_GIB;
	for(int i = 0; missiles[i]; i++) if(strstr(n, missiles[i])) return K_MISSILE;
	for(int i = 0; items[i]; i++) if(strstr(n, items[i])) return K_ITEM;
	if(strstr(n, "flame") || strstr(n, "torch")) return K_OTHER;
	return K_MONSTER;
}

static XSegment *mseg;
static int mcap;

static void draw_mdl(mdlgeo_t *m, int frame, int oldframe, float lerp,
		const float org[3], const float ang[3])
{
	if(frame < 0 || frame >= m->numframes) frame = 0;
	if(oldframe < 0 || oldframe >= m->numframes) oldframe = frame;
	float y = ang[1] * (float)M_PI / 180, p = ang[0] * (float)M_PI / 180;
	float cy = cosf(y), sy = sinf(y), cp = cosf(p), sp = sinf(p);
	static float (*pts)[2];
	static int ptcap;
	if(m->numverts > ptcap){
		ptcap = m->numverts;
		pts = realloc(pts, ptcap * sizeof *pts);
	}
	const float (*a)[3] = m->verts + frame * m->numverts;
	const float (*b)[3] = m->verts + oldframe * m->numverts;
	for(int i = 0; i < m->numverts; i++){
		float v[3];
		for(int k = 0; k < 3; k++) v[k] = b[i][k] + (a[i][k] - b[i][k]) * lerp;
		float x1 = v[0] * cp - v[2] * sp, z1 = v[0] * sp + v[2] * cp;
		float w[3] = { org[0] + x1 * cy - v[1] * sy,
			org[1] + x1 * sy + v[1] * cy, org[2] + z1 };
		project(w, &pts[i][0], &pts[i][1], NULL);
	}
	if(m->numtris * 3 > mcap){
		mcap = m->numtris * 3;
		mseg = realloc(mseg, mcap * sizeof *mseg);
	}
	int n = 0;
	for(int t = 0; t < m->numtris; t++)
		for(int k = 0; k < 3; k++){
			int i0 = m->tris[t][k], i1 = m->tris[t][(k + 1) % 3];
			if(i0 > i1) continue; // most edges are shared; halve them
			if(!seg_ok(pts[i0][0], pts[i0][1], pts[i1][0], pts[i1][1]))
				continue;
			mseg[n].x1 = pts[i0][0]; mseg[n].y1 = pts[i0][1];
			mseg[n].x2 = pts[i1][0]; mseg[n].y2 = pts[i1][1];
			n++;
		}
	if(n) XDrawSegments(dpy, buf, gc, mseg, n);
}

static bspgeo_t *item_bsp(int mi)
{ // ammo boxes and health packs are small .bsp files of their own
	static struct { char name[64]; bspgeo_t g; int ok; } c[64];
	static int n;
	if(mi <= 0 || mi >= W.nummodels || !strstr(W.models[mi], ".bsp")
			|| mi == 1)
		return NULL;
	for(int i = 0; i < n; i++)
		if(!strcmp(c[i].name, W.models[mi])) return c[i].ok ? &c[i].g : NULL;
	if(n == 64) return NULL;
	snprintf(c[n].name, 64, "%s", W.models[mi]);
	c[n].ok = bsp_load(W.models[mi], &c[n].g);
	return c[n].ok ? &c[n++].g : (n++, NULL);
}

static void draw_brush(bspgeo_t *g, int sub, const float org[3])
{
	submodel_t *s = &g->subs[sub];
	if(s->numsegs > mcap){
		mcap = s->numsegs;
		mseg = realloc(mseg, mcap * sizeof *mseg);
	}
	int n = 0;
	for(int i = s->firstseg; i < s->firstseg + s->numsegs; i++){
		float a[3], b[3], x0, y0, x1, y1;
		for(int k = 0; k < 3; k++){
			a[k] = g->segs[i].v[0][k] + org[k];
			b[k] = g->segs[i].v[1][k] + org[k];
		}
		project(a, &x0, &y0, NULL);
		project(b, &x1, &y1, NULL);
		if(!seg_ok(x0, y0, x1, y1)) continue;
		mseg[n].x1 = x0; mseg[n].y1 = y0; mseg[n].x2 = x1; mseg[n].y2 = y1;
		n++;
	}
	if(n) XDrawSegments(dpy, buf, gc, mseg, n);
}

static void draw_model(int mi, int frame, int oldframe, float lerp,
		const float org[3], const float ang[3], float sx, float sy)
{
	int sub = submodel_of(mi);
	if(sub > 0){ draw_brush(&geo, sub, org); return; }
	bspgeo_t *bm = item_bsp(mi);
	if(bm && bm->nsubs && zoom > 0.25f){ draw_brush(bm, 0, org); return; }
	mdlgeo_t *m = mi > 0 && mi < W.nummodels && strstr(W.models[mi], ".mdl")
		? mdl_get(W.models[mi]) : NULL;
	if(m && m->radius * zoom > 3){
		draw_mdl(m, frame, oldframe, lerp, org, ang);
		return;
	}
	XFillArc(dpy, buf, gc, sx - 2, sy - 2, 5, 5, 0, 360 * 64);
}

static float age_fade(double t, double len)
{ // 1 right after t, 0 after len seconds
	double a = (W.now - t) / len;
	return a < 0 ? 1 : a > 1 ? 0 : 1 - a;
}

static double screen_pos[MAX_EDICTS][2];
static unsigned char on_screen[MAX_EDICTS];

static int ent_active(const ent_t *e)
{
	return e->known && e->msgtime == W.mtime[0];
}

static void draw_entities(void)
{
	memset(on_screen, 0, sizeof on_screen);
	// static entities (torches, flames...)
	if(show_statics){
		color(90, 80, 60);
		for(int i = 0; i < W.nstatics; i++){
			estate_t *s = &W.statics[i];
			float sx, sy;
			project(s->origin, &sx, &sy, NULL);
			if(sx < -50 || sx > MAPW + 50 || sy < -50 || sy > H_ + 50)
				continue;
			draw_model(s->model, s->frame, s->frame, 1, s->origin,
					s->angles, sx, sy);
		}
	}
	for(int i = 1; i < W.num_ents; i++){
		ent_t *e = &W.ents[i];
		if(!e->known) continue;
		int active = ent_active(e);
		if(!active && !show_all) continue;
		if(!active && i != selected && e->cur.model == 0) continue;
		float org[3], ang[3], sx, sy;
		ent_lerp(e, P.vtime, org, ang);
		project(org, &sx, &sy, NULL);
		screen_pos[i][0] = sx;
		screen_pos[i][1] = sy;
		on_screen[i] = 1;
		if(sx < -400 || sx > MAPW + 400 || sy < -400 || sy > H_ + 400)
			continue;
		int k = kind_of(e->cur.model);
		const int *kc = kind_color[k];
		if(i == W.viewentity) kc = kind_color[K_PLAYER];
		// trail
		if(trails && e->trail_n > 1){
			XPoint pts[TRAIL_LEN + 1];
			int n = 0;
			for(int t = e->trail_n - 1; t >= 0; t--){
				int idx = (e->trail_i - t + TRAIL_LEN) % TRAIL_LEN;
				float x, y;
				project(e->trail[idx], &x, &y, NULL);
				if(!seg_ok(x, y, 0, 0)) continue;
				pts[n].x = x; pts[n].y = y; n++;
			}
			pts[n].x = sx; pts[n].y = sy; n++;
			color(kc[0] / 3, kc[1] / 3, kc[2] / 3);
			XDrawLines(dpy, buf, gc, pts, n, CoordModeOrigin);
		}
		// body, flashing white on a frame or model change
		float ff = age_fade(e->fchanged[F_FRAME] > e->fchanged[F_MODEL] ?
				e->fchanged[F_FRAME] : e->fchanged[F_MODEL], 0.25);
		int c[3];
		static const int white[3] = { 255, 255, 255 };
		mixc(kc, white, ff * 0.6f, c);
		if(!active){ c[0] /= 3; c[1] /= 3; c[2] /= 3; }
		color(c[0], c[1], c[2]);
		float lerp = 1 - age_fade(e->fchanged[F_FRAME], 0.1);
		draw_model(e->cur.model, e->cur.frame, e->oldframe, lerp, org, ang,
				sx, sy);
		// facing arrow
		float yaw = (i == W.viewentity ? W.viewangles[1] : ang[1])
			* (float)M_PI / 180;
		float tip[3] = { org[0] + cosf(yaw) * 40, org[1] + sinf(yaw) * 40,
			org[2] };
		float tx, ty;
		project(tip, &tx, &ty, NULL);
		if(k != K_BRUSH && seg_ok(sx, sy, tx, ty)){
			float fa = age_fade(e->fchanged[F_ANG1], 0.5);
			color(c[0] / 2 + 100 * fa, c[1] / 2 + 100 * fa,
					c[2] / 2 + 127 * fa);
			XDrawLine(dpy, buf, gc, sx, sy, tx, ty);
		}
		// change rings: green origin, blue angles, magenta frame,
		// yellow model/skin/colormap/effects
		double tor = 0, tan_ = 0, tfr = e->fchanged[F_FRAME], tot = 0;
		for(int f = F_ORG0; f <= F_ORG2; f++)
			if(e->fchanged[f] > tor) tor = e->fchanged[f];
		for(int f = F_ANG0; f <= F_ANG2; f++)
			if(e->fchanged[f] > tan_) tan_ = e->fchanged[f];
		int others[] = { F_MODEL, F_SKIN, F_COLORMAP, F_EFFECTS, F_ALPHA,
			F_SCALE };
		for(int f = 0; f < 6; f++)
			if(e->fchanged[others[f]] > tot) tot = e->fchanged[others[f]];
		struct { double t; int c[3]; int r; } rings[4] = {
			{ tor, { 80, 255, 120 }, 9 }, { tan_, { 90, 150, 255 }, 12 },
			{ tfr, { 255, 90, 255 }, 15 }, { tot, { 255, 240, 60 }, 18 } };
		for(int r = 0; r < 4; r++){
			float a = age_fade(rings[r].t, 0.35);
			if(a <= 0 || !active) continue;
			color(rings[r].c[0] * a, rings[r].c[1] * a, rings[r].c[2] * a);
			int rad = rings[r].r + (1 - a) * 6;
			XDrawArc(dpy, buf, gc, sx - rad, sy - rad, rad * 2, rad * 2, 0,
					360 * 64);
		}
		if(i == selected){
			color(255, 255, 255);
			XDrawRectangle(dpy, buf, gc, sx - 22, sy - 22, 44, 44);
		}
		// labels
		if(labels >= 1 && (labels >= 2 || i == selected || i == W.viewentity
				|| W.now - e->lastupdate < 0.2 || k == K_MONSTER
				|| k == K_PLAYER)){
			color(c[0], c[1], c[2]);
			if(labels >= 2 || i == selected){
				char ch[96] = "";
				for(int f = 0; f < F_COUNT; f++)
					if(W.now - e->fchanged[f] < 0.5){
						strncat(ch, " ", sizeof ch - strlen(ch) - 1);
						strncat(ch, field_names[f],
							sizeof ch - strlen(ch) - 1);
					}
				textf(sx + 8, sy - fh, "#%d %s", i,
						model_short(e->cur.model));
				if(*ch){
					color(255, 240, 120);
					text(sx + 8, sy, ch + 1);
				}
			}else textf(sx + 8, sy - fh / 2, "%d", i);
		}
	}
}

static const char *palette_note(int c)
{ // particle colors: blood is 73, the rest are mostly gray or fire
	return c == 73 || c == 225 ? "blood" : "";
}

static void draw_events(void)
{
	for(int n = 0; n < MAX_EVENTS && n < W.nevents_total; n++){
		event_t *e = &W.events[(W.nevents_total - 1 - n) % MAX_EVENTS];
		double age = W.now - e->t;
		if(age > 1.2 || age < 0) continue;
		float x, y, x2, y2;
		project(e->pos, &x, &y, NULL);
		if(!seg_ok(x, y, 0, 0)) continue;
		float a = 1 - age / 1.2;
		switch(e->type){
		case EV_TEMPENT: {
			int c[3] = { 220, 220, 220 };
			int big = 0;
			if(e->sub == TE_EXPLOSION || e->sub == TE_EXPLOSION2
					|| e->sub == TE_TAREXPLOSION){
				c[0] = 255; c[1] = 140; c[2] = 30; big = 1;
			}else if(e->sub == TE_LAVASPLASH){
				c[0] = 255; c[1] = 60; c[2] = 20; big = 1;
			}else if(e->sub == TE_TELEPORT){
				c[0] = 200; c[1] = 200; c[2] = 255; big = 1;
			}else if(e->sub == TE_GUNSHOT){ c[0] = 255; c[1] = 230; c[2] = 120; }
			float r = (big ? 6 + age * 70 : 2 + age * 14) * (zoom > 0.6 ? 1.5 : 1);
			color(c[0] * a, c[1] * a, c[2] * a);
			if(big) XFillArc(dpy, buf, gc, x - r / 3, y - r / 3, r / 1.5,
					r / 1.5, 0, 360 * 64);
			XDrawArc(dpy, buf, gc, x - r, y - r, r * 2, r * 2, 0, 360 * 64);
			if(labels >= 1 && age < 0.6) text(x + r + 2, y - fh / 2, e->label);
			break; }
		case EV_BEAM:
			if(age > 0.25) break;
			project(e->pos2, &x2, &y2, NULL);
			if(!seg_ok(x, y, x2, y2)) break;
			color(150, 200, 255);
			XSetLineAttributes(dpy, gc, 2, LineSolid, CapRound, JoinRound);
			XDrawLine(dpy, buf, gc, x, y, x2, y2);
			XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
			break;
		case EV_SOUND:
			if(age > 0.8) break;
			a = 1 - age / 0.8;
			color(60 * a, 200 * a, 140 * a);
			for(int k = 0; k < 2; k++){
				float r = 5 + age * 50 + k * 8;
				XDrawArc(dpy, buf, gc, x - r, y - r, r * 2, r * 2,
						20 * 64, 140 * 64);
				XDrawArc(dpy, buf, gc, x - r, y - r, r * 2, r * 2,
						200 * 64, 140 * 64);
			}
			if(labels >= 2 && age < 0.5){
				color(90 * a + 40, 210 * a + 40, 160 * a + 40);
				text(x + 10, y + 4, e->label);
			}
			break;
		case EV_PARTICLE:
			if(*palette_note(e->sub)) color(200 * a, 20, 20);
			else color(180 * a, 180 * a, 160 * a);
			for(int k = 0; k < 6; k++){
				float d = age * 30;
				XDrawPoint(dpy, buf, gc, x + cosf(k) * d, y + sinf(k) * d);
			}
			break;
		case EV_DAMAGE: {
			ent_t *v = &W.ents[W.viewentity];
			float org[3], ang[3];
			ent_lerp(v, P.vtime, org, ang);
			project(org, &x2, &y2, NULL);
			color(255 * a, 30, 30);
			if(seg_ok(x, y, x2, y2)) XDrawLine(dpy, buf, gc, x, y, x2, y2);
			text(x2 + 10, y2 + 8, e->label);
			break; }
		}
	}
}

static void draw_selected_detail(void)
{
	if(selected <= 0 || selected >= W.num_ents) return;
	ent_t *e = &W.ents[selected];
	int x = 8, y = H_ - (F_COUNT + 6) * fh - 30, w = 380;
	color(10, 12, 18);
	rect(x - 4, y - 4, w, (F_COUNT + 5) * fh + 8);
	color(90, 100, 130);
	XDrawRectangle(dpy, buf, gc, x - 4, y - 4, w, (F_COUNT + 5) * fh + 8);
	color(255, 255, 255);
	textf(x, y, "entity %d  %s", selected,
		e->cur.model > 0 && e->cur.model < W.nummodels ?
		W.models[e->cur.model] : "(no model)");
	y += fh;
	color(170, 170, 190);
	textf(x, y, "%u updates, last %.2fs ago, %s", e->nupdates,
		W.now - e->lastupdate, ent_active(e) ? "in last message" :
		"not in last message");
	y += fh;
	char bits[160] = "";
	static const char *bn[] = { "MOREBITS", "ORIGIN1", "ORIGIN2",
		"ORIGIN3", "ANGLE2", "STEP", "FRAME", "SIGNAL", "ANGLE1",
		"ANGLE3", "MODEL", "COLORMAP", "SKIN", "EFFECTS", "LONGENTITY",
		"EXTEND1", "ALPHA", "FRAME2", "MODEL2", "LERPFINISH", "SCALE" };
	for(int b = 0; b < 21; b++)
		if(e->bits & 1u << b && b != 7 && b != 0){
			strncat(bits, bn[b], sizeof bits - strlen(bits) - 2);
			strcat(bits, " ");
		}
	textf(x, y, "U_ %s", bits);
	y += fh + 4;
	color(130, 130, 150);
	textf(x, y, "%-10s %10s %10s  %s", "field", "baseline", "current", "");
	y += fh;
	for(int f = 0; f < F_COUNT; f++){
		float bv, cv;
		const estate_t *b = &e->base, *c = &e->cur;
		switch(f){
		case F_MODEL: bv = b->model; cv = c->model; break;
		case F_FRAME: bv = b->frame; cv = c->frame; break;
		case F_COLORMAP: bv = b->colormap; cv = c->colormap; break;
		case F_SKIN: bv = b->skin; cv = c->skin; break;
		case F_EFFECTS: bv = b->effects; cv = c->effects; break;
		case F_ALPHA: bv = b->alpha; cv = c->alpha; break;
		case F_SCALE: bv = b->scale; cv = c->scale; break;
		default:
			if(f <= F_ORG2){ bv = b->origin[f - F_ORG0];
				cv = c->origin[f - F_ORG0]; }
			else{ bv = b->angles[f - F_ANG0]; cv = c->angles[f - F_ANG0]; }
		}
		float a = age_fade(e->fchanged[f], 1.5);
		int sent = e->sentmask & 1u << f;
		int base[3] = { 160, 160, 170 }, hot[3] = { 255, 240, 60 }, col[3];
		if(sent){ base[0] = 120; base[1] = 220; base[2] = 255; }
		mixc(base, hot, a, col);
		color(col[0], col[1], col[2]);
		textf(x, y, "%-10s %10.1f %10.1f  %s%s", field_names[f], bv, cv,
			sent ? "sent" : "baseline",
			e->changedmask & 1u << f ? ", changed" : "");
		y += fh;
	}
}

// ---- right panel ----

static void cell(int x, int y, int w, double changed, int sent,
		const char *s)
{
	float a = age_fade(changed, 1.5);
	if(a > 0){
		color(110 * a, 95 * a, 0);
		rect(x - 2, y, w, fh);
	}
	int base[3] = { 190, 190, 200 }, hot[3] = { 255, 255, 140 }, c[3];
	if(sent == 0){ base[0] = 110; base[1] = 110; base[2] = 120; }
	mixc(base, hot, a, c);
	color(c[0], c[1], c[2]);
	text(x, y, s);
}

static int table_y0, table_rows, table_first;
static int row_ent[512];

static void draw_panel(void)
{
	int x0 = MAPW, x = x0 + 10, y = 6;
	color(14, 16, 22);
	rect(x0, 0, PANEL_W, H_);
	color(60, 66, 80);
	XDrawLine(dpy, buf, gc, x0, 0, x0, H_);
	color(255, 255, 255);
	textf(x, y, "qproxy  %s", P.source);
	y += fh;
	color(180, 190, 210);
	textf(x, y, "%s  \"%.40s\"  protocol %d", W.nummodels > 1 ? W.models[1]
			: "(no map yet)", W.levelname, W.protocol);
	y += fh;
	int active = 0, known = 0;
	for(int i = 1; i < W.num_ents; i++){
		if(W.ents[i].known) known++;
		if(ent_active(&W.ents[i])) active++;
	}
	textf(x, y, "server time %.2f  view %.2f  lerp %.2f  ents %d/%d  "
		"statics %d", W.mtime[0], P.vtime, world_frac(P.vtime), active,
		known, W.nstatics);
	y += fh;
	textf(x, y, "S>C %lu msgs %lu KB   C>S %lu msgs %lu KB   updates %lu",
		W.msgs_s2c, W.bytes_s2c / 1024, W.msgs_c2s, W.bytes_c2s / 1024,
		W.updates_total);
	y += fh;
	if(P.mode == 0) textf(x, y, "demo: %s%.2gx  %lu blocks%s   audio %s%s",
		P.paused ? "PAUSED  " : "", P.speed, P.demo_blocks,
		P.demo_eof ? "  END" : "", audio_backend(), muted ? " (muted)" : "");
	else textf(x, y, "%s   audio %s%s", P.status, audio_backend(),
		muted ? " (muted)" : "");
	y += fh + 6;

	// client data
	clientdata_t *c = &W.cd;
	color(120, 200, 255);
	textf(x, y, "clientdata (view entity %d)", W.viewentity);
	y += fh;
	struct { const char *n; int f, v; } cds[] = {
		{ "health", CD_HEALTH, c->health }, { "armor", CD_ARMOR, c->armor },
		{ "ammo", CD_AMMO, c->ammo }, { "shells", CD_SHELLS, c->shells },
		{ "nails", CD_NAILS, c->nails }, { "rockets", CD_ROCKETS, c->rockets },
		{ "cells", CD_CELLS, c->cells }, { "weapon", CD_WEAPON, -1 },
		{ "active", CD_ACTIVEWEAPON, c->activeweapon },
		{ "wframe", CD_WEAPONFRAME, c->weaponframe },
		{ "vheight", CD_VIEWHEIGHT, c->viewheight },
		{ "ground", CD_ONGROUND, c->onground },
		{ "water", CD_INWATER, c->inwater },
		{ "ipitch", CD_IDEALPITCH, c->idealpitch } };
	int n = sizeof cds / sizeof *cds;
	for(int i = 0; i < n; i++){
		char s[32];
		if(cds[i].v == -1) snprintf(s, sizeof s, "%.15s",
				model_short(c->weapon));
		else snprintf(s, sizeof s, "%s %d", cds[i].n, cds[i].v);
		cell(x + (i % 5) * 122, y + (i / 5) * fh, 118,
				c->changed[cds[i].f], 1, s);
	}
	y += ((n + 4) / 5) * fh;
	char s[160];
	snprintf(s, sizeof s, "velocity %.0f %.0f %.0f", c->velocity[0],
			c->velocity[1], c->velocity[2]);
	cell(x, y, 240, c->changed[CD_VELOCITY], 1, s);
	snprintf(s, sizeof s, "items %08x", c->items);
	cell(x + 244, y, 130, c->changed[CD_ITEMS], 1, s);
	snprintf(s, sizeof s, "punch %d %d %d", c->punch[0], c->punch[1],
			c->punch[2]);
	cell(x + 378, y, 130, c->changed[CD_PUNCH], 1, s);
	y += fh;
	color(150, 160, 180);
	if(W.move.count)
		textf(x, y, "client move #%u: angles %.0f %.0f  fwd %d side %d up %d"
			"  btn %d imp %d", W.move.count, W.move.angles[0],
			W.move.angles[1], W.move.forward, W.move.side, W.move.up,
			W.move.buttons, W.move.impulse);
	else textf(x, y, "view angles %.0f %.0f %.0f  (no client moves seen)",
		W.viewangles[0], W.viewangles[1], W.viewangles[2]);
	y += fh + 6;

	// entity table
	color(120, 200, 255);
	textf(x, y, "entities (%s; wheel scrolls, click selects)",
		show_all ? "all known" : "in the last message");
	y += fh;
	color(130, 130, 150);
	int cx[] = { 0, 40, 160, 220, 280, 340, 390, 440, 480, 518, 552, 584 };
	const char *hdr[] = { "#", "model", "x", "y", "z", "pitch", "yaw",
		"frame", "skin", "cmap", "eff", "upd" };
	for(int i = 0; i < 12; i++) text(x + cx[i], y, hdr[i]);
	y += fh;
	int log_lines = 12;
	int bottom = H_ - log_lines * fh - 14;
	table_y0 = y;
	table_rows = (bottom - y) / fh;
	if(table_rows > 512) table_rows = 512;
	int rows = 0, skipped = 0;
	for(int i = 1; i < W.num_ents && rows < table_rows; i++){
		ent_t *e = &W.ents[i];
		if(!e->known || (!show_all && !ent_active(e))) continue;
		if(skipped++ < scroll) continue;
		int ry = y + rows * fh;
		row_ent[rows++] = i;
		if(i == selected){
			color(40, 50, 80);
			rect(x - 4, ry, PANEL_W - 12, fh);
		}
		int act = ent_active(e);
		char v[32];
		snprintf(v, sizeof v, "%d", i);
		cell(x + cx[0], ry, 38, 0, act, v);
		snprintf(v, sizeof v, "%.15s", model_short(e->cur.model));
		cell(x + cx[1], ry, 118, e->fchanged[F_MODEL],
				e->sentmask & 1 << F_MODEL, v);
		for(int k = 0; k < 3; k++){
			snprintf(v, sizeof v, "%6.0f", e->cur.origin[k]);
			cell(x + cx[2 + k], ry, 58, e->fchanged[F_ORG0 + k],
					e->sentmask & 1 << (F_ORG0 + k), v);
		}
		snprintf(v, sizeof v, "%4.0f", e->cur.angles[0]);
		cell(x + cx[5], ry, 48, e->fchanged[F_ANG0],
				e->sentmask & 1 << F_ANG0, v);
		snprintf(v, sizeof v, "%4.0f", e->cur.angles[1]);
		cell(x + cx[6], ry, 48, e->fchanged[F_ANG1],
				e->sentmask & 1 << F_ANG1, v);
		snprintf(v, sizeof v, "%3d", e->cur.frame);
		cell(x + cx[7], ry, 38, e->fchanged[F_FRAME],
				e->sentmask & 1 << F_FRAME, v);
		snprintf(v, sizeof v, "%d", e->cur.skin);
		cell(x + cx[8], ry, 36, e->fchanged[F_SKIN],
				e->sentmask & 1 << F_SKIN, v);
		snprintf(v, sizeof v, "%d", e->cur.colormap);
		cell(x + cx[9], ry, 32, e->fchanged[F_COLORMAP],
				e->sentmask & 1 << F_COLORMAP, v);
		snprintf(v, sizeof v, "%d", e->cur.effects);
		cell(x + cx[10], ry, 30, e->fchanged[F_EFFECTS],
				e->sentmask & 1 << F_EFFECTS, v);
		snprintf(v, sizeof v, "%u", e->nupdates);
		cell(x + cx[11], ry, 50, 0, act, v);
	}
	table_first = scroll;
	for(int r = rows; r < 512; r++) row_ent[r] = 0;

	// log
	y = H_ - log_lines * fh - 8;
	color(60, 66, 80);
	XDrawLine(dpy, buf, gc, x0, y - 4, W_, y - 4);
	for(int i = 0; i < log_lines; i++){
		int idx = W.nlog_total - log_lines + i;
		if(idx < 0 || idx < W.nlog_total - MAX_LOG) continue;
		logline_t *l = &W.log[idx % MAX_LOG];
		float a = age_fade(l->t, 3);
		if(l->dir == 0) color(170 + 85 * a, 170 + 85 * a, 175 + 80 * a);
		else if(l->dir == 1) color(90, 200 + 55 * a, 230);
		else color(230, 200, 90);
		textf(x, y + i * fh, "%s %.84s", l->dir == 0 ? "S>C" :
				l->dir == 1 ? "C>S" : "---", l->text);
	}
}

static void draw_overlay(void)
{
	color(150, 150, 170);
	static const char *pn[] = { "top", "front", "side", "angled" };
	textf(8, 6, "%s view  zoom %.2f  %s  [h for keys]", pn[proj], zoom,
			follow ? "following view entity" : "free camera");
	if(*W.centerprint && W.now - W.centertime < 4){
		color(255, 220, 140);
		char line[256];
		snprintf(line, sizeof line, "%s", W.centerprint);
		int yy = 40;
		for(char *t = strtok(line, "\n"); t; t = strtok(NULL, "\n")){
			int w = XTextWidth(font, t, strlen(t));
			text(MAPW / 2 - w / 2, yy, t);
			yy += fh;
		}
	}
	if(W.intermission){
		color(255, 255, 255);
		text(MAPW / 2 - 40, 24, "INTERMISSION");
	}
	// legend
	int y = H_ - fh - 6, x = 8;
	static const char *kn[] = { "player", "monster", "item", "missile",
		"gib", "brush", "sprite", "other" };
	for(int k = 0; k < 8; k++){
		color(kind_color[k][0], kind_color[k][1], kind_color[k][2]);
		text(x, y, kn[k]);
		x += XTextWidth(font, kn[k], strlen(kn[k])) + 10;
	}
	x += 10;
	struct { const char *n; int c[3]; } rl[] = {
		{ "origin", { 80, 255, 120 } }, { "angles", { 90, 150, 255 } },
		{ "frame", { 255, 90, 255 } }, { "model/skin/fx", { 255, 240, 60 } } };
	color(140, 140, 150);
	text(x, y, "changed:");
	x += XTextWidth(font, "changed:", 8) + 6;
	for(int k = 0; k < 4; k++){
		color(rl[k].c[0], rl[k].c[1], rl[k].c[2]);
		XDrawArc(dpy, buf, gc, x, y + 2, fh - 4, fh - 4, 0, 360 * 64);
		text(x + fh, y, rl[k].n);
		x += fh + XTextWidth(font, rl[k].n, strlen(rl[k].n)) + 10;
	}
}

static int show_help;
static void draw_help(void)
{
	static const char *h[] = {
		"space   pause / resume the demo",
		"right   step one message (when paused)",
		"+ / -   demo speed",
		"r       restart the demo",
		"wheel   zoom the map, or scroll the table",
		"drag    pan the map (stops following)",
		"c       follow the view entity again",
		"v       top / front / side / angled view",
		"[ ]     turn the angled view",
		"l       labels: off / some / all with changed fields",
		"t       movement trails",
		"s       static entities",
		"a       list all known entities, or only the last message's",
		"click   select an entity (map or table); esc clears",
		"d       print the entity table to stdout",
		"m       mute sound",
		"q       quit",
	};
	int n = sizeof h / sizeof *h, w = 460, x = MAPW / 2 - w / 2, y = 60;
	color(8, 10, 16);
	rect(x - 10, y - 10, w + 20, n * fh + 20);
	color(90, 100, 130);
	XDrawRectangle(dpy, buf, gc, x - 10, y - 10, w + 20, n * fh + 20);
	color(220, 220, 230);
	for(int i = 0; i < n; i++) text(x, y + i * fh, h[i]);
}

void view_frame(void)
{
	// camera
	ent_t *v = &W.ents[W.viewentity];
	float vorg[3], vang[3];
	if(follow && v->known){
		ent_lerp(v, P.vtime, vorg, vang);
		vorg[2] += W.cd.viewheight;
		memcpy(cam, vorg, sizeof cam);
		memcpy(freecam, cam, sizeof cam);
	}else memcpy(cam, freecam, sizeof cam);
	if(v->known){
		ent_lerp(v, P.vtime, vorg, vang);
		vorg[2] += W.cd.viewheight;
		audio_listener(vorg, W.viewangles);
	}
	color(6, 8, 12);
	rect(0, 0, W_, H_);
	draw_world();
	draw_entities();
	draw_events();
	draw_selected_detail();
	draw_overlay();
	if(show_help) draw_help();
	draw_panel();
	XCopyArea(dpy, buf, win, gc, 0, 0, W_, H_, 0, 0);
	XFlush(dpy);
}

// ---- setup and input ----

int view_init(int w, int h)
{
	dpy = XOpenDisplay(NULL);
	if(!dpy) return 0;
	int scr = DefaultScreen(dpy);
	Visual *vis = DefaultVisual(dpy, scr);
	if(vis->class != TrueColor && vis->class != DirectColor){
		fprintf(stderr, "qproxy: needs a TrueColor visual\n");
		return 0;
	}
	rmask = vis->red_mask; gmask = vis->green_mask; bmask = vis->blue_mask;
	rshift = mask_shift(rmask, &rbits);
	gshift = mask_shift(gmask, &gbits);
	bshift = mask_shift(bmask, &bbits);
	W_ = w; H_ = h;
	win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, w, h, 0, 0, 0);
	XStoreName(dpy, win, "qproxy - Quake entity state");
	XSelectInput(dpy, win, ExposureMask | KeyPressMask | ButtonPressMask
		| ButtonReleaseMask | PointerMotionMask | StructureNotifyMask);
	wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	XSetWMProtocols(dpy, win, &wm_delete, 1);
	gc = XCreateGC(dpy, win, 0, NULL);
	const char *fonts[] = { "-misc-fixed-medium-r-semicondensed--13-*-*-*-*-*-iso8859-1",
		"-misc-fixed-medium-r-normal--13-*-*-*-*-*-*-*", "7x13", "6x13",
		"fixed", "-*-*-medium-r-normal--13-*-*-*-*-*-*-*", "*", NULL };
	for(int i = 0; fonts[i] && !font; i++) font = XLoadQueryFont(dpy, fonts[i]);
	if(!font){
		fprintf(stderr, "qproxy: no X core font found\n");
		return 0;
	}
	XSetFont(dpy, gc, font->fid);
	fh = font->ascent + font->descent;
	fasc = font->ascent;
	fw = font->max_bounds.width;
	buf = XCreatePixmap(dpy, win, w, h, DefaultDepth(dpy, scr));
	XMapWindow(dpy, win);
	XFlush(dpy);
	if(W.nummodels > 1) view_newmap();
	return 1;
}

int view_fd(void){ return ConnectionNumber(dpy); }

void view_option(const char *name, float v)
{
	if(!strcmp(name, "view")) proj = (int)v & 3;
	else if(!strcmp(name, "select")) selected = v;
	else if(!strcmp(name, "zoom")) zoom = v;
	else if(!strcmp(name, "labels")) labels = v;
}

static void resize(int w, int h)
{
	if(w == W_ && h == H_) return;
	W_ = w < PANEL_W + 200 ? PANEL_W + 200 : w;
	H_ = h < 400 ? 400 : h;
	XFreePixmap(dpy, buf);
	buf = XCreatePixmap(dpy, win, W_, H_,
			DefaultDepth(dpy, DefaultScreen(dpy)));
}

static void pick(int mx, int my)
{
	if(mx >= MAPW){ // table row
		int r = (my - table_y0) / fh;
		if(my >= table_y0 && r >= 0 && r < table_rows && row_ent[r])
			selected = row_ent[r];
		return;
	}
	int best = -1;
	double bd = 14 * 14;
	for(int i = 1; i < W.num_ents; i++){
		if(!on_screen[i]) continue;
		double dx = screen_pos[i][0] - mx, dy = screen_pos[i][1] - my;
		if(dx * dx + dy * dy < bd){ bd = dx * dx + dy * dy; best = i; }
	}
	selected = best;
}

static void print_table(void)
{
	printf("--- entities at server time %.2f ---\n", W.mtime[0]);
	for(int i = 1; i < W.num_ents; i++){
		ent_t *e = &W.ents[i];
		if(!e->known || (!show_all && !ent_active(e))) continue;
		printf("%5d %-20s %8.1f %8.1f %8.1f  ang %6.1f %6.1f %6.1f  "
			"frame %3d skin %d cmap %d fx %d  bits %06x\n", i,
			model_short(e->cur.model), e->cur.origin[0], e->cur.origin[1],
			e->cur.origin[2], e->cur.angles[0], e->cur.angles[1],
			e->cur.angles[2], e->cur.frame, e->cur.skin, e->cur.colormap,
			e->cur.effects, e->bits);
	}
	fflush(stdout);
}

int view_events(void)
{
	while(XPending(dpy)){
		XEvent ev;
		XNextEvent(dpy, &ev);
		switch(ev.type){
		case ClientMessage:
			if((Atom)ev.xclient.data.l[0] == wm_delete) return 0;
			break;
		case ConfigureNotify:
			resize(ev.xconfigure.width, ev.xconfigure.height);
			break;
		case ButtonPress:
			if(ev.xbutton.button == 4 || ev.xbutton.button == 5){
				int in = ev.xbutton.button == 4;
				if(ev.xbutton.x >= MAPW){
					scroll += in ? -3 : 3;
					if(scroll < 0) scroll = 0;
				}else zoom *= in ? 1.15f : 1 / 1.15f;
			}else if(ev.xbutton.button == 1){
				pick(ev.xbutton.x, ev.xbutton.y);
				if(ev.xbutton.x < MAPW){
					dragging = 1;
					dragx = ev.xbutton.x;
					dragy = ev.xbutton.y;
				}
			}
			break;
		case ButtonRelease:
			if(ev.xbutton.button == 1) dragging = 0;
			break;
		case MotionNotify:
			if(dragging){
				int dx = ev.xmotion.x - dragx, dy = ev.xmotion.y - dragy;
				if(abs(dx) + abs(dy) > 3) follow = 0;
				pan[0] += dx / zoom;
				pan[1] -= dy / zoom;
				dragx = ev.xmotion.x;
				dragy = ev.xmotion.y;
			}
			break;
		case KeyPress: {
			KeySym k = XLookupKeysym(&ev.xkey, 0);
			switch(k){
			case XK_q: case XK_Escape:
				if(k == XK_Escape && (selected > 0 || show_help)){
					selected = -1;
					show_help = 0;
				}else return 0;
				break;
			case XK_space: P.paused = !P.paused; break;
			case XK_Right: P.paused = 1; P.step = 1; break;
			case XK_plus: case XK_equal: case XK_KP_Add:
				P.speed *= 2; if(P.speed > 32) P.speed = 32; break;
			case XK_minus: case XK_KP_Subtract:
				P.speed /= 2; if(P.speed < 1.0 / 16) P.speed = 1.0 / 16;
				break;
			case XK_r: P.seek_restart = 1; break;
			case XK_v: proj = (proj + 1) % 4; break;
			case XK_bracketleft: yawcam -= 15; break;
			case XK_bracketright: yawcam += 15; break;
			case XK_c: case XK_f: follow = 1; pan[0] = pan[1] = 0; break;
			case XK_l: labels = (labels + 1) % 3; break;
			case XK_t: trails = !trails; break;
			case XK_s: show_statics = !show_statics; break;
			case XK_a: show_all = !show_all; scroll = 0; break;
			case XK_m: muted = !muted; audio_mute(muted); break;
			case XK_d: print_table(); break;
			case XK_h: case XK_question: show_help = !show_help; break;
			}
			break; }
		}
	}
	return 1;
}

int view_screenshot(const char *path)
{
	XImage *img = XGetImage(dpy, buf, 0, 0, W_, H_, AllPlanes, ZPixmap);
	if(!img) return 0;
	FILE *f = fopen(path, "wb");
	if(!f){ XDestroyImage(img); return 0; }
	fprintf(f, "P6\n%d %d\n255\n", W_, H_);
	for(int y = 0; y < H_; y++)
		for(int x = 0; x < W_; x++){
			unsigned long p = XGetPixel(img, x, y);
			unsigned char c[3] = {
				((p & rmask) >> rshift) << (8 - rbits),
				((p & gmask) >> gshift) << (8 - gbits),
				((p & bmask) >> bshift) << (8 - bbits) };
			fwrite(c, 1, 3, f);
		}
	fclose(f);
	XDestroyImage(img);
	return 1;
}
