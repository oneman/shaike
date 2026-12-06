// data.c -- read Quake game data: .pak archives, BSP edges, MDL frames, WAV.
// Same formats tools/quake_extract/quakex.py converts; this is a C port of
// the parts the viewer needs (geometry as line segments, sounds as PCM).
#include "qp.h"
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct { char name[56]; int pos, len; int pak; } pakfile_t;
static pakfile_t *files;
static int nfiles;
static FILE *paks[10];
static char basedir[512];

static int32_t rd32(const uint8_t *p){ return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24; }
static int rd16(const uint8_t *p){ return (int16_t)(p[0]|p[1]<<8); }
static float rdf(const uint8_t *p){ int32_t l = rd32(p); float f; memcpy(&f, &l, 4); return f; }

static FILE *open_ci(const char *dir, const char *name)
{ // case-insensitive lookup of name in dir
	DIR *d = opendir(dir);
	if(!d) return NULL;
	struct dirent *de;
	FILE *f = NULL;
	while((de = readdir(d))){
		if(strcasecmp(de->d_name, name)) continue;
		char p[1024];
		snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
		f = fopen(p, "rb");
		break;
	}
	closedir(d);
	return f;
}

int data_exists_dir(const char *dir)
{
	FILE *f = open_ci(dir, "pak0.pak");
	if(f) fclose(f);
	return f != NULL;
}

int data_init(const char *dir)
{
	snprintf(basedir, sizeof basedir, "%s", dir);
	for(int p = 0; p < 10; p++){
		char n[16];
		snprintf(n, sizeof n, "pak%d.pak", p);
		FILE *f = open_ci(dir, n);
		if(!f) continue;
		uint8_t h[12];
		if(fread(h, 1, 12, f) != 12 || memcmp(h, "PACK", 4)){
			fclose(f);
			continue;
		}
		int ofs = rd32(h + 4), len = rd32(h + 8), n_ = len / 64;
		uint8_t *dirb = malloc(len);
		fseek(f, ofs, SEEK_SET);
		if(fread(dirb, 1, len, f) != (size_t)len){
			free(dirb); fclose(f); continue;
		}
		files = realloc(files, (nfiles + n_) * sizeof *files);
		for(int i = 0; i < n_; i++){
			pakfile_t *pf = &files[nfiles++];
			memcpy(pf->name, dirb + i * 64, 56);
			pf->name[55] = 0;
			pf->pos = rd32(dirb + i * 64 + 56);
			pf->len = rd32(dirb + i * 64 + 60);
			pf->pak = p;
		}
		free(dirb);
		paks[p] = f;
	}
	return nfiles;
}

void *data_load(const char *name, int *len)
{
	// loose files first, like the engine's search path
	char p[1024];
	snprintf(p, sizeof p, "%s/%s", basedir, name);
	FILE *f = fopen(p, "rb");
	if(f){
		fseek(f, 0, SEEK_END);
		long l = ftell(f);
		fseek(f, 0, SEEK_SET);
		void *b = malloc(l + 1);
		if(fread(b, 1, l, f) != (size_t)l){ free(b); fclose(f); return NULL; }
		fclose(f);
		if(len) *len = l;
		return b;
	}
	for(int i = nfiles - 1; i >= 0; i--){ // later paks override earlier ones
		if(strcasecmp(files[i].name, name)) continue;
		uint8_t *b = malloc(files[i].len + 1);
		fseek(paks[files[i].pak], files[i].pos, SEEK_SET);
		if(fread(b, 1, files[i].len, paks[files[i].pak])
				!= (size_t)files[i].len){
			free(b);
			return NULL;
		}
		if(len) *len = files[i].len;
		return b;
	}
	return NULL;
}

// ---- BSP (version 29): every face edge, per submodel, as 3D segments ----

int bsp_load(const char *name, bspgeo_t *g)
{
	memset(g, 0, sizeof *g);
	int len;
	uint8_t *b = data_load(name, &len);
	if(!b) return 0;
	if(len < 124 || rd32(b) != 29){
		fprintf(stderr, "%s: not a version 29 BSP\n", name);
		free(b);
		return 0;
	}
#define LUMP(i, o, l) int o = rd32(b + 4 + (i) * 8), l = rd32(b + 8 + (i) * 8)
	LUMP(3, vofs, vlen); LUMP(7, fofs, flen); LUMP(12, eofs, elen);
	LUMP(13, sofs, slen); LUMP(14, mofs, mlen);
#undef LUMP
	int nverts = vlen / 12, nfaces = flen / 20, nedges = elen / 4;
	int nsurf = slen / 4, nmodels = mlen / 64;
	uint8_t *seen = calloc(nedges, 1);
	g->subs = calloc(nmodels, sizeof *g->subs);
	g->nsubs = nmodels;
	int cap = 1024;
	g->segs = malloc(cap * sizeof *g->segs);
	for(int mi = 0; mi < nmodels; mi++){
		const uint8_t *mp = b + mofs + mi * 64;
		submodel_t *s = &g->subs[mi];
		for(int k = 0; k < 3; k++){
			s->mins[k] = rdf(mp + k * 4);
			s->maxs[k] = rdf(mp + 12 + k * 4);
		}
		int firstface = rd32(mp + 56), numfaces = rd32(mp + 60);
		s->firstseg = g->nsegs;
		for(int fi = firstface; fi < firstface + numfaces && fi < nfaces; fi++){
			const uint8_t *fp = b + fofs + fi * 20;
			int firstedge = rd32(fp + 4), numedges = rd16(fp + 8);
			for(int k = 0; k < numedges; k++){
				if(firstedge + k >= nsurf) break;
				int se = rd32(b + sofs + (firstedge + k) * 4);
				int ei = se < 0 ? -se : se;
				if(ei >= nedges || seen[ei]) continue;
				seen[ei] = 1;
				int v0 = (uint16_t)rd16(b + eofs + ei * 4);
				int v1 = (uint16_t)rd16(b + eofs + ei * 4 + 2);
				if(v0 >= nverts || v1 >= nverts) continue;
				if(g->nsegs == cap){
					cap *= 2;
					g->segs = realloc(g->segs, cap * sizeof *g->segs);
				}
				seg_t *sg = &g->segs[g->nsegs++];
				for(int a = 0; a < 3; a++){
					sg->v[0][a] = rdf(b + vofs + v0 * 12 + a * 4);
					sg->v[1][a] = rdf(b + vofs + v1 * 12 + a * 4);
				}
			}
		}
		s->numsegs = g->nsegs - s->firstseg;
	}
	if(nmodels){
		memcpy(g->mins, g->subs[0].mins, sizeof g->mins);
		memcpy(g->maxs, g->subs[0].maxs, sizeof g->maxs);
	}
	free(seen);
	free(b);
	return 1;
}

void bsp_free(bspgeo_t *g)
{
	free(g->segs);
	free(g->subs);
	memset(g, 0, sizeof *g);
}

// ---- MDL (IDPO version 6): triangles and every frame's vertices ----

typedef struct { char name[64]; void *p; } cache_t;
static cache_t mcache[512], wcache[1024];
static int nmcache, nwcache;

static void *cache_find(cache_t *c, int n, const char *name, int *found)
{
	for(int i = 0; i < n; i++)
		if(!strcmp(c[i].name, name)){ *found = 1; return c[i].p; }
	*found = 0;
	return NULL;
}

static mdlgeo_t *mdl_parse(const uint8_t *b, int len)
{
	if(len < 84 || memcmp(b, "IDPO", 4) || rd32(b + 4) != 6) return NULL;
	float scale[3], org[3];
	for(int i = 0; i < 3; i++){
		scale[i] = rdf(b + 8 + i * 4);
		org[i] = rdf(b + 20 + i * 4);
	}
	int numskins = rd32(b + 48), sw = rd32(b + 52), sh = rd32(b + 56);
	int nv = rd32(b + 60), nt = rd32(b + 64), nf = rd32(b + 68);
	if(nv <= 0 || nt <= 0 || nf <= 0 || nv > 4096 || nt > 8192) return NULL;
	const uint8_t *p = b + 84, *end = b + len;
	for(int s = 0; s < numskins; s++){
		if(p + 4 > end) return NULL;
		if(rd32(p) == 0) p += 4 + sw * sh;
		else{
			int nb = rd32(p + 4);
			p += 8 + nb * 4 + nb * sw * sh;
		}
	}
	p += nv * 12; // st verts
	if(p + nt * 16 > end) return NULL;
	mdlgeo_t *m = calloc(1, sizeof *m);
	m->numverts = nv; m->numtris = nt;
	m->tris = malloc(nt * sizeof *m->tris);
	for(int t = 0; t < nt; t++)
		for(int k = 0; k < 3; k++){
			int v = rd32(p + t * 16 + 4 + k * 4);
			m->tris[t][k] = v < 0 || v >= nv ? 0 : v;
		}
	p += nt * 16;
	// frames: groups are flattened, so frame numbers index the first
	// subframe of a group just as the engine's frame field does
	m->verts = malloc(nf * nv * sizeof *m->verts);
	m->framenames = calloc(nf, sizeof *m->framenames);
	int got = 0;
	for(int f = 0; f < nf; f++){
		if(p + 4 > end) break;
		int type = rd32(p);
		p += 4;
		int sub = 1;
		if(type){
			sub = rd32(p);
			p += 4 + 8 + sub * 4;
		}
		for(int s = 0; s < sub; s++){
			if(p + 24 + nv * 4 > end) goto done;
			if(s == 0){
				memcpy(m->framenames[f], p + 8, 16);
				m->framenames[f][15] = 0;
				for(int v = 0; v < nv; v++)
					for(int a = 0; a < 3; a++){
						float x = p[24 + v * 4 + a] * scale[a]
							+ org[a];
						m->verts[f * nv + v][a] = x;
						if(x > m->radius) m->radius = x;
						if(-x > m->radius) m->radius = -x;
					}
				got = f + 1;
			}
			p += 24 + nv * 4;
		}
	}
done:
	m->numframes = got;
	if(!got){ free(m->tris); free(m->verts); free(m->framenames); free(m);
		return NULL; }
	return m;
}

mdlgeo_t *mdl_get(const char *name)
{
	int found;
	mdlgeo_t *m = cache_find(mcache, nmcache, name, &found);
	if(found) return m;
	int len;
	uint8_t *b = data_load(name, &len);
	m = b ? mdl_parse(b, len) : NULL;
	free(b);
	if(nmcache < 512){
		snprintf(mcache[nmcache].name, 64, "%s", name);
		mcache[nmcache++].p = m;
	}
	return m;
}

// ---- WAV, converted to signed 16-bit mono ----

static wav_t *wav_parse(const uint8_t *b, int len)
{
	if(len < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4))
		return NULL;
	int rate = 11025, width = 1, chans = 1, loop = -1;
	const uint8_t *data = NULL;
	int dlen = 0;
	for(int p = 12; p + 8 <= len;){
		int cl = rd32(b + p + 4);
		if(cl < 0 || p + 8 + cl > len) cl = len - p - 8;
		const uint8_t *c = b + p + 8;
		if(!memcmp(b + p, "fmt ", 4) && cl >= 16){
			chans = rd16(c + 2);
			rate = rd32(c + 4);
			width = rd16(c + 14) / 8;
		}else if(!memcmp(b + p, "cue ", 4) && cl >= 28){
			loop = rd32(c + 24);
		}else if(!memcmp(b + p, "data", 4)){
			data = c;
			dlen = cl;
		}
		p += 8 + ((cl + 1) & ~1);
	}
	if(!data || width < 1 || width > 2 || chans < 1) return NULL;
	wav_t *w = calloc(1, sizeof *w);
	w->count = dlen / (width * chans);
	w->rate = rate;
	w->loopstart = loop >= w->count ? -1 : loop;
	w->samples = malloc((w->count + 1) * sizeof *w->samples);
	for(int i = 0; i < w->count; i++){
		const uint8_t *s = data + i * width * chans;
		w->samples[i] = width == 1 ? (s[0] - 128) << 8 : rd16(s);
	}
	return w;
}

wav_t *wav_get(const char *name)
{
	int found;
	wav_t *w = cache_find(wcache, nwcache, name, &found);
	if(found) return w;
	char p[128];
	snprintf(p, sizeof p, "sound/%s", name);
	int len;
	uint8_t *b = data_load(p, &len);
	w = b ? wav_parse(b, len) : NULL;
	free(b);
	if(nwcache < 1024){
		snprintf(wcache[nwcache].name, 64, "%s", name);
		wcache[nwcache++].p = w;
	}
	return w;
}
