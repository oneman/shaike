// proto.c -- decode NetQuake (15), FitzQuake (666) and RMQ (999) messages and
// keep the entity state the server shares with its client.
// Message layouts follow src/cl_parse.c, src/cl_tent.c and src/sv_user.c.
#include "qp.h"
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

world_t W;

const char *field_names[F_COUNT] = {
	"model", "frame", "colormap", "skin", "effects",
	"origin.x", "origin.y", "origin.z", "pitch", "yaw", "roll",
	"alpha", "scale"
};

static const char *svc_names[] = {
	"bad", "nop", "disconnect", "updatestat", "version", "setview",
	"sound", "time", "print", "stufftext", "setangle", "serverinfo",
	"lightstyle", "updatename", "updatefrags", "clientdata", "stopsound",
	"updatecolors", "particle", "damage", "spawnstatic", "spawnbinary",
	"spawnbaseline", "temp_entity", "setpause", "signonnum", "centerprint",
	"killedmonster", "foundsecret", "spawnstaticsound", "intermission",
	"finale", "cdtrack", "sellscreen", "cutscene"
};

const char *svc_name(int cmd)
{
	static char buf[16];
	if(cmd >= 0 && cmd < (int)(sizeof svc_names / sizeof *svc_names))
		return svc_names[cmd];
	switch(cmd){
	case svc_skybox: return "skybox";
	case svc_bf: return "bf";
	case svc_fog: return "fog";
	case svc_spawnbaseline2: return "spawnbaseline2";
	case svc_spawnstatic2: return "spawnstatic2";
	case svc_spawnstaticsound2: return "spawnstaticsound2";
	case svc_achievement: return "achievement";
	case svc_localsound: return "localsound";
	case 128: return "entity update";
	}
	snprintf(buf, sizeof buf, "svc_%d", cmd);
	return buf;
}

const char *te_name(int t)
{
	static const char *n[] = { "spike", "superspike", "gunshot",
		"explosion", "tarexplosion", "lightning1", "lightning2",
		"wizspike", "knightspike", "lightning3", "lavasplash",
		"teleport", "explosion2", "beam" };
	return t >= 0 && t <= TE_BEAM ? n[t] : "te?";
}

// ---- message reader (little endian, like MSG_Read* in src/common.c) ----

void msg_init(msg_t *m, const void *data, int len)
{
	m->data = data; m->len = len; m->pos = 0; m->bad = 0;
}
static int need(msg_t *m, int n)
{
	if(m->pos + n > m->len){ m->bad = 1; m->pos = m->len; return 0; }
	return 1;
}
int msg_byte(msg_t *m){ return need(m, 1) ? m->data[m->pos++] : -1; }
int msg_char(msg_t *m){ return need(m, 1) ? (int8_t)m->data[m->pos++] : -1; }
int msg_short(msg_t *m)
{
	if(!need(m, 2)) return -1;
	int v = (int16_t)(m->data[m->pos] | m->data[m->pos+1] << 8);
	m->pos += 2;
	return v;
}
int32_t msg_long(msg_t *m)
{
	if(!need(m, 4)) return -1;
	uint32_t v = m->data[m->pos] | m->data[m->pos+1] << 8
		| m->data[m->pos+2] << 16 | (uint32_t)m->data[m->pos+3] << 24;
	m->pos += 4;
	return (int32_t)v;
}
float msg_float(msg_t *m)
{
	int32_t l = msg_long(m);
	float f;
	memcpy(&f, &l, 4);
	return f;
}
const char *msg_string(msg_t *m)
{
	static char s[2048];
	int l = 0;
	for(;;){
		int c = msg_byte(m);
		if(c <= 0) break;
		if(l < (int)sizeof s - 1) s[l++] = c;
	}
	s[l] = 0;
	return s;
}
float msg_coord(msg_t *m, unsigned f)
{
	if(f & PRFL_FLOATCOORD) return msg_float(m);
	if(f & PRFL_INT32COORD) return msg_long(m) / 16.0f;
	if(f & PRFL_24BITCOORD){
		int s = msg_short(m);
		return s + msg_byte(m) / 255.0f;
	}
	return msg_short(m) / 8.0f;
}
float msg_angle(msg_t *m, unsigned f)
{
	if(f & PRFL_FLOATANGLE) return msg_float(m);
	if(f & PRFL_SHORTANGLE) return msg_short(m) * (360.0f / 65536);
	return msg_char(m) * (360.0f / 256);
}
float msg_angle16(msg_t *m, unsigned f)
{
	if(f & PRFL_FLOATANGLE) return msg_float(m);
	return msg_short(m) * (360.0f / 65536);
}

// ---- log and events ----

void wlog(int dir, const char *fmt, ...)
{
	logline_t *l = &W.log[W.nlog_total++ % MAX_LOG];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(l->text, sizeof l->text, fmt, ap);
	va_end(ap);
	for(char *c = l->text; *c; c++) // quake strings carry color bits
		if((*c & 0x7f) < 32) *c = ' ';
		else *c &= 0x7f;
	l->t = W.now;
	l->dir = dir;
	if(W.trace) printf("%s %s\n", dir == 0 ? "S>C" : dir == 1 ? "C>S" :
			"---", l->text);
}

static event_t *new_event(int type)
{
	event_t *e = &W.events[W.nevents_total++ % MAX_EVENTS];
	memset(e, 0, sizeof *e);
	e->type = type;
	e->t = W.now;
	return e;
}

static void read_vec(msg_t *m, float v[3])
{
	for(int i = 0; i < 3; i++) v[i] = msg_coord(m, W.pflags);
}

const char *model_short(int mi)
{
	if(mi <= 0 || mi >= W.nummodels) return mi ? "?" : "-";
	const char *s = W.models[mi], *slash = strrchr(s, '/');
	return slash ? slash + 1 : s;
}

// ---- state ----

void world_init(void)
{
	ent_t *ents = W.ents;
	int trace = W.trace;
	memset(&W, 0, sizeof W);
	W.trace = trace;
	W.ents = ents ? ents : calloc(MAX_EDICTS, sizeof(ent_t));
	memset(W.ents, 0, MAX_EDICTS * sizeof(ent_t));
	W.protocol = PROTOCOL_NETQUAKE;
	W.viewentity = 1;
	W.now = now_seconds();
}

static void clear_level(void)
{
	memset(W.ents, 0, MAX_EDICTS * sizeof(ent_t));
	W.num_ents = 0;
	W.nstatics = W.nstaticsounds = 0;
	W.mtime[0] = W.mtime[1] = 0;
	W.nummodels = W.numsounds = 0;
	W.signon = 0;
	W.intermission = 0;
	memset(&W.cd, 0, sizeof W.cd);
	memset(W.stats, 0, sizeof W.stats);
	W.centerprint[0] = 0;
}

static ent_t *ent_num(int n)
{
	if(n < 0 || n >= MAX_EDICTS) return NULL;
	if(n >= W.num_ents) W.num_ents = n + 1;
	return &W.ents[n];
}

double world_frac(double t)
{
	double f = W.mtime[0] - W.mtime[1];
	if(f <= 0 || f > 0.1){ // like CL_LerpPoint: snap on big gaps
		return 1;
	}
	f = (t - W.mtime[1]) / f;
	return f < 0 ? 0 : f > 1 ? 1 : f;
}

void ent_lerp(const ent_t *e, double t, float org[3], float ang[3])
{
	double f = world_frac(t);
	for(int i = 0; i < 3; i++){
		float d = e->msg_origin[0][i] - e->msg_origin[1][i];
		if(d > 100 || d < -100) org[i] = e->msg_origin[0][i]; // teleport
		else org[i] = e->msg_origin[1][i] + f * d;
		float a = e->msg_angles[0][i] - e->msg_angles[1][i];
		if(a > 180) a -= 360;
		else if(a < -180) a += 360;
		ang[i] = e->msg_angles[1][i] + f * a;
	}
}

static void parse_baseline(msg_t *m, estate_t *b, int version)
{
	int bits = version == 2 ? msg_byte(m) : 0;
	memset(b, 0, sizeof *b);
	b->model = bits & B_LARGEMODEL ? (uint16_t)msg_short(m) : msg_byte(m);
	b->frame = bits & B_LARGEFRAME ? (uint16_t)msg_short(m) : msg_byte(m);
	b->colormap = msg_byte(m);
	b->skin = msg_byte(m);
	for(int i = 0; i < 3; i++){
		b->origin[i] = msg_coord(m, W.pflags);
		b->angles[i] = msg_angle(m, W.pflags);
	}
	b->alpha = bits & B_ALPHA ? msg_byte(m) : 0;
	b->scale = bits & B_SCALE ? msg_byte(m) : 16;
}

static void set_field(ent_t *e, int f, float oldv, float newv, int sent)
{
	if(sent) e->sentmask |= 1u << f;
	if(oldv != newv){
		e->changedmask |= 1u << f;
		e->fchanged[f] = W.now;
	}
}

static void parse_update(msg_t *m, int bits)
{
	if(bits & U_MOREBITS) bits |= msg_byte(m) << 8;
	int fitz = W.protocol == PROTOCOL_FITZQUAKE || W.protocol == PROTOCOL_RMQ;
	if(fitz){
		if(bits & U_EXTEND1) bits |= msg_byte(m) << 16;
		if(bits & U_EXTEND2) bits |= msg_byte(m) << 24;
	}
	int num = bits & U_LONGENTITY ? (uint16_t)msg_short(m) : msg_byte(m);
	ent_t *e = ent_num(num);
	if(!e || m->bad) return;
	W.updates_total++;
	estate_t *b = &e->base, old = e->cur, n;
	int forcelink = e->msgtime != W.mtime[1] || !e->known;
	n.model = bits & U_MODEL ? msg_byte(m) : b->model;
	n.frame = bits & U_FRAME ? msg_byte(m) : b->frame;
	n.colormap = bits & U_COLORMAP ? msg_byte(m) : b->colormap;
	n.skin = bits & U_SKIN ? msg_byte(m) : b->skin;
	n.effects = bits & U_EFFECTS ? msg_byte(m) : b->effects;
	n.origin[0] = bits & U_ORIGIN1 ? msg_coord(m, W.pflags) : b->origin[0];
	n.angles[0] = bits & U_ANGLE1 ? msg_angle(m, W.pflags) : b->angles[0];
	n.origin[1] = bits & U_ORIGIN2 ? msg_coord(m, W.pflags) : b->origin[1];
	n.angles[1] = bits & U_ANGLE2 ? msg_angle(m, W.pflags) : b->angles[1];
	n.origin[2] = bits & U_ORIGIN3 ? msg_coord(m, W.pflags) : b->origin[2];
	n.angles[2] = bits & U_ANGLE3 ? msg_angle(m, W.pflags) : b->angles[2];
	n.alpha = b->alpha;
	n.scale = b->scale;
	if(fitz){
		if(bits & U_ALPHA) n.alpha = msg_byte(m);
		if(bits & U_SCALE) n.scale = msg_byte(m);
		if(bits & U_FRAME2) n.frame = (n.frame & 0xff) | msg_byte(m) << 8;
		if(bits & U_MODEL2) n.model = (n.model & 0xff) | msg_byte(m) << 8;
		if(bits & U_LERPFINISH) msg_byte(m);
	}else if(bits & U_EXTEND1){ // Nehahra transparency hack
		float a = msg_float(m);
		float alpha = msg_float(m);
		if(a == 2) msg_float(m);
		n.alpha = alpha <= 0 ? 0 : (int)(alpha * 254 + 1.5f);
	}
	if(m->bad) return;
	e->sentmask = e->changedmask = 0;
	int first = !e->known;
	e->known = 1;
	const estate_t *cmp = first ? b : &old;
	set_field(e, F_MODEL, cmp->model, n.model, bits & (U_MODEL|U_MODEL2));
	set_field(e, F_FRAME, cmp->frame, n.frame, bits & (U_FRAME|U_FRAME2));
	set_field(e, F_COLORMAP, cmp->colormap, n.colormap, bits & U_COLORMAP);
	set_field(e, F_SKIN, cmp->skin, n.skin, bits & U_SKIN);
	set_field(e, F_EFFECTS, cmp->effects, n.effects, bits & U_EFFECTS);
	set_field(e, F_ORG0, cmp->origin[0], n.origin[0], bits & U_ORIGIN1);
	set_field(e, F_ORG1, cmp->origin[1], n.origin[1], bits & U_ORIGIN2);
	set_field(e, F_ORG2, cmp->origin[2], n.origin[2], bits & U_ORIGIN3);
	set_field(e, F_ANG0, cmp->angles[0], n.angles[0], bits & U_ANGLE1);
	set_field(e, F_ANG1, cmp->angles[1], n.angles[1], bits & U_ANGLE2);
	set_field(e, F_ANG2, cmp->angles[2], n.angles[2], bits & U_ANGLE3);
	set_field(e, F_ALPHA, cmp->alpha, n.alpha, fitz && (bits & U_ALPHA));
	set_field(e, F_SCALE, cmp->scale, n.scale, fitz && (bits & U_SCALE));
	if(n.frame != cmp->frame) e->oldframe = cmp->frame;
	e->cur = n;
	e->bits = bits;
	e->msgtime = W.mtime[0];
	e->lastupdate = W.now;
	e->nupdates++;
	memcpy(e->msg_origin[1], e->msg_origin[0], sizeof e->msg_origin[0]);
	memcpy(e->msg_angles[1], e->msg_angles[0], sizeof e->msg_angles[0]);
	memcpy(e->msg_origin[0], n.origin, sizeof n.origin);
	memcpy(e->msg_angles[0], n.angles, sizeof n.angles);
	if(forcelink || n.model != old.model){
		memcpy(e->msg_origin[1], n.origin, sizeof n.origin);
		memcpy(e->msg_angles[1], n.angles, sizeof n.angles);
	}
	if(e->changedmask & (7u << F_ORG0) || first){
		e->trail_i = (e->trail_i + 1) % TRAIL_LEN;
		memcpy(e->trail[e->trail_i], n.origin, sizeof n.origin);
		if(e->trail_n < TRAIL_LEN) e->trail_n++;
	}
	if(W.trace >= 2){
		char ch[160] = "";
		for(int f = 0; f < F_COUNT; f++)
			if(e->changedmask & 1u << f){
				strncat(ch, " ", sizeof ch - strlen(ch) - 1);
				strncat(ch, field_names[f],
						sizeof ch - strlen(ch) - 1);
			}
		wlog(0, "update #%d %s bits=%06x changed:%s", num,
				model_short(n.model), bits, ch);
	}
}

static void parse_clientdata(msg_t *m)
{
	clientdata_t *c = &W.cd, o = W.cd;
	int bits = (uint16_t)msg_short(m);
	if(bits & SU_EXTEND1) bits |= msg_byte(m) << 16;
	if(bits & SU_EXTEND2) bits |= msg_byte(m) << 24;
	c->bits = bits;
	c->viewheight = bits & SU_VIEWHEIGHT ? msg_char(m) : 22;
	c->idealpitch = bits & SU_IDEALPITCH ? msg_char(m) : 0;
	for(int i = 0; i < 3; i++){
		c->punch[i] = bits & (SU_PUNCH1 << i) ? msg_char(m) : 0;
		c->velocity[i] = bits & (SU_VELOCITY1 << i) ? msg_char(m) * 16 : 0;
	}
	c->items = msg_long(m);
	c->onground = !!(bits & SU_ONGROUND);
	c->inwater = !!(bits & SU_INWATER);
	c->weaponframe = bits & SU_WEAPONFRAME ? msg_byte(m) : 0;
	c->armor = bits & SU_ARMOR ? msg_byte(m) : 0;
	c->weapon = bits & SU_WEAPON ? msg_byte(m) : 0;
	c->health = msg_short(m);
	c->ammo = msg_byte(m);
	c->shells = msg_byte(m);
	c->nails = msg_byte(m);
	c->rockets = msg_byte(m);
	c->cells = msg_byte(m);
	c->activeweapon = msg_byte(m);
	if(bits & SU_WEAPON2) c->weapon |= msg_byte(m) << 8;
	if(bits & SU_ARMOR2) c->armor |= msg_byte(m) << 8;
	if(bits & SU_AMMO2) c->ammo |= msg_byte(m) << 8;
	if(bits & SU_SHELLS2) c->shells |= msg_byte(m) << 8;
	if(bits & SU_NAILS2) c->nails |= msg_byte(m) << 8;
	if(bits & SU_ROCKETS2) c->rockets |= msg_byte(m) << 8;
	if(bits & SU_CELLS2) c->cells |= msg_byte(m) << 8;
	if(bits & SU_WEAPONFRAME2) c->weaponframe |= msg_byte(m) << 8;
	if(bits & SU_WEAPONALPHA) msg_byte(m);
#define CH(f, cond) if(cond) c->changed[f] = W.now
	CH(CD_VIEWHEIGHT, o.viewheight != c->viewheight);
	CH(CD_IDEALPITCH, o.idealpitch != c->idealpitch);
	CH(CD_PUNCH, memcmp(o.punch, c->punch, sizeof o.punch));
	CH(CD_VELOCITY, memcmp(o.velocity, c->velocity, sizeof o.velocity));
	CH(CD_ITEMS, o.items != c->items);
	CH(CD_ONGROUND, o.onground != c->onground);
	CH(CD_INWATER, o.inwater != c->inwater);
	CH(CD_WEAPONFRAME, o.weaponframe != c->weaponframe);
	CH(CD_ARMOR, o.armor != c->armor);
	CH(CD_WEAPON, o.weapon != c->weapon);
	CH(CD_HEALTH, o.health != c->health);
	CH(CD_AMMO, o.ammo != c->ammo);
	CH(CD_SHELLS, o.shells != c->shells);
	CH(CD_NAILS, o.nails != c->nails);
	CH(CD_ROCKETS, o.rockets != c->rockets);
	CH(CD_CELLS, o.cells != c->cells);
	CH(CD_ACTIVEWEAPON, o.activeweapon != c->activeweapon);
#undef CH
	if(o.health != c->health && W.trace)
		wlog(0, "clientdata health %d -> %d", o.health, c->health);
}

static void parse_sound(msg_t *m)
{
	int mask = msg_byte(m);
	int vol = mask & SND_VOLUME ? msg_byte(m) : 255;
	float attn = mask & SND_ATTENUATION ? msg_byte(m) / 64.0f : 1.0f;
	int ent, ch;
	if(mask & SND_LARGEENTITY){
		ent = (uint16_t)msg_short(m);
		ch = msg_byte(m);
	}else{
		ch = (uint16_t)msg_short(m);
		ent = ch >> 3;
		ch &= 7;
	}
	int snum = mask & SND_LARGESOUND ? (uint16_t)msg_short(m) : msg_byte(m);
	float pos[3];
	read_vec(m, pos);
	if(m->bad) return;
	const char *name = snum > 0 && snum < W.numsounds ? W.sounds[snum] : "?";
	event_t *e = new_event(EV_SOUND);
	memcpy(e->pos, pos, sizeof pos);
	e->ent = ent;
	e->sub = snum;
	snprintf(e->label, sizeof e->label, "%s", name);
	wlog(0, "sound %s ent %d ch %d vol %d attn %.2f", name, ent, ch, vol,
			attn);
	hook_sound(ent, ch, snum, pos, vol / 255.0f, attn);
}

static void parse_tempentity(msg_t *m)
{
	int type = msg_byte(m);
	event_t *e;
	switch(type){
	case TE_LIGHTNING1: case TE_LIGHTNING2: case TE_LIGHTNING3:
	case TE_BEAM:
		e = new_event(EV_BEAM);
		e->sub = type;
		e->ent = msg_short(m);
		read_vec(m, e->pos);
		read_vec(m, e->pos2);
		break;
	case TE_EXPLOSION2:
		e = new_event(EV_TEMPENT);
		e->sub = type;
		read_vec(m, e->pos);
		msg_byte(m); msg_byte(m); // color start and length
		break;
	default:
		if(type < 0 || type > TE_BEAM){
			wlog(0, "temp_entity: unknown type %d", type);
			m->bad = 1;
			return;
		}
		e = new_event(EV_TEMPENT);
		e->sub = type;
		read_vec(m, e->pos);
	}
	snprintf(e->label, sizeof e->label, "%s", te_name(type));
	wlog(0, "temp_entity %s at %.0f %.0f %.0f", te_name(type), e->pos[0],
			e->pos[1], e->pos[2]);
}

static void parse_serverinfo(msg_t *m)
{
	clear_level();
	W.protocol = msg_long(m);
	if(W.protocol == PROTOCOL_RMQ) W.pflags = msg_long(m);
	else W.pflags = 0;
	W.maxclients = msg_byte(m);
	W.gametype = msg_byte(m);
	snprintf(W.levelname, sizeof W.levelname, "%s", msg_string(m));
	W.nummodels = 1;
	for(;;){
		const char *s = msg_string(m);
		if(!*s || m->bad) break;
		if(W.nummodels < MAX_MODELS)
			snprintf(W.models[W.nummodels++], 64, "%s", s);
	}
	W.numsounds = 1;
	for(;;){
		const char *s = msg_string(m);
		if(!*s || m->bad) break;
		if(W.numsounds < MAX_SOUNDS)
			snprintf(W.sounds[W.numsounds++], 64, "%s", s);
	}
	wlog(0, "serverinfo protocol %d maxclients %d \"%s\" map %s, %d models,"
		" %d sounds", W.protocol, W.maxclients, W.levelname,
		W.nummodels > 1 ? W.models[1] : "?", W.nummodels - 1,
		W.numsounds - 1);
	if(W.protocol != PROTOCOL_NETQUAKE && W.protocol != PROTOCOL_FITZQUAKE
			&& W.protocol != PROTOCOL_RMQ)
		wlog(2, "unknown protocol %d, decoding may fail", W.protocol);
	hook_serverinfo();
}

void parse_server_message(const uint8_t *data, int len)
{
	msg_t mm, *m = &mm;
	msg_init(m, data, len);
	W.msgs_s2c++;
	W.bytes_s2c += len;
	W.cd.onground = 0;
	while(!m->bad){
		int cmd = msg_byte(m);
		if(cmd == -1) return;
		if(cmd & U_SIGNAL){
			W.svc_count[0]++; // slot 0 counts entity updates
			parse_update(m, cmd & 127);
			continue;
		}
		if(cmd < SVC_MAX) W.svc_count[cmd]++;
		int i;
		const char *s;
		float v[3];
		switch(cmd){
		case svc_nop: break;
		case svc_time:
			W.mtime[1] = W.mtime[0];
			W.mtime[0] = msg_float(m);
			break;
		case svc_clientdata: parse_clientdata(m); break;
		case svc_version:
			W.protocol = msg_long(m);
			wlog(0, "version %d", W.protocol);
			break;
		case svc_disconnect:
			wlog(0, "disconnect");
			break;
		case svc_print:
			wlog(0, "print: %s", msg_string(m));
			break;
		case svc_centerprint:
			s = msg_string(m);
			snprintf(W.centerprint, sizeof W.centerprint, "%s", s);
			W.centertime = W.now;
			wlog(0, "centerprint: %s", s);
			break;
		case svc_stufftext:
			wlog(0, "stufftext: %s", msg_string(m));
			break;
		case svc_damage: {
			event_t *e = new_event(EV_DAMAGE);
			int armor = msg_byte(m), blood = msg_byte(m);
			read_vec(m, e->pos);
			e->ent = W.viewentity;
			snprintf(e->label, sizeof e->label, "dmg %d/%d", blood,
					armor);
			wlog(0, "damage armor %d blood %d", armor, blood);
			break; }
		case svc_serverinfo: parse_serverinfo(m); break;
		case svc_setangle:
			for(i = 0; i < 3; i++) W.viewangles[i] = msg_angle(m, W.pflags);
			wlog(0, "setangle %.0f %.0f %.0f", W.viewangles[0],
					W.viewangles[1], W.viewangles[2]);
			break;
		case svc_setview:
			W.viewentity = (uint16_t)msg_short(m);
			wlog(0, "setview %d", W.viewentity);
			break;
		case svc_lightstyle:
			i = msg_byte(m);
			s = msg_string(m);
			if(i >= 0 && i < 64) snprintf(W.lightstyles[i], 64, "%s", s);
			break;
		case svc_sound: parse_sound(m); break;
		case svc_stopsound:
			i = (uint16_t)msg_short(m);
			hook_stopsound(i >> 3, i & 7);
			break;
		case svc_updatename:
			i = msg_byte(m);
			s = msg_string(m);
			if(i >= 0 && i < MAX_SCORES){
				snprintf(W.scores[i].name, 32, "%s", s);
				W.scores[i].changed = W.now;
			}
			wlog(0, "updatename %d \"%s\"", i, s);
			break;
		case svc_updatefrags:
			i = msg_byte(m);
			if(i >= 0 && i < MAX_SCORES){
				W.scores[i].frags = msg_short(m);
				W.scores[i].changed = W.now;
			}else msg_short(m);
			break;
		case svc_updatecolors:
			i = msg_byte(m);
			if(i >= 0 && i < MAX_SCORES){
				W.scores[i].colors = msg_byte(m);
				W.scores[i].changed = W.now;
			}else msg_byte(m);
			break;
		case svc_particle: {
			event_t *e = new_event(EV_PARTICLE);
			read_vec(m, e->pos);
			for(i = 0; i < 3; i++) e->pos2[i] = msg_char(m) / 16.0f;
			int count = msg_byte(m);
			e->sub = msg_byte(m); // palette color
			snprintf(e->label, sizeof e->label, "x%d",
					count == 255 ? 1024 : count);
			break; }
		case svc_spawnbaseline:
		case svc_spawnbaseline2: {
			i = (uint16_t)msg_short(m);
			ent_t *e = ent_num(i);
			estate_t b;
			parse_baseline(m, &b, cmd == svc_spawnbaseline2 ? 2 : 1);
			if(!e) break;
			e->base = b;
			e->has_baseline = 1;
			if(W.trace >= 2)
				wlog(0, "baseline #%d %s", i, model_short(b.model));
			break; }
		case svc_spawnstatic:
		case svc_spawnstatic2: {
			estate_t b;
			parse_baseline(m, &b, cmd == svc_spawnstatic2 ? 2 : 1);
			if(W.nstatics < MAX_STATICS) W.statics[W.nstatics++] = b;
			break; }
		case svc_temp_entity: parse_tempentity(m); break;
		case svc_setpause:
			W.paused = msg_byte(m);
			wlog(0, "setpause %d", W.paused);
			break;
		case svc_signonnum:
			W.signon = msg_byte(m);
			wlog(0, "signonnum %d", W.signon);
			break;
		case svc_killedmonster:
			W.stats[14]++;
			break;
		case svc_foundsecret:
			W.stats[13]++;
			wlog(0, "found secret");
			break;
		case svc_updatestat:
			i = msg_byte(m);
			if(i >= 0 && i < 32) W.stats[i] = msg_long(m);
			else msg_long(m);
			break;
		case svc_spawnstaticsound:
		case svc_spawnstaticsound2: {
			staticsound_t ss;
			read_vec(m, ss.origin);
			ss.sound = cmd == svc_spawnstaticsound2 ?
				(uint16_t)msg_short(m) : msg_byte(m);
			ss.vol = msg_byte(m);
			ss.atten = msg_byte(m);
			if(!m->bad && W.nstaticsounds < MAX_STATICSOUNDS){
				W.staticsounds[W.nstaticsounds++] = ss;
				hook_staticsound(&ss);
			}
			break; }
		case svc_cdtrack:
			W.cdtrack = msg_byte(m);
			msg_byte(m);
			wlog(0, "cdtrack %d", W.cdtrack);
			break;
		case svc_intermission:
			W.intermission = 1;
			wlog(0, "intermission");
			break;
		case svc_finale:
		case svc_cutscene:
			W.intermission = cmd == svc_finale ? 2 : 3;
			s = msg_string(m);
			snprintf(W.centerprint, sizeof W.centerprint, "%s", s);
			W.centertime = W.now;
			wlog(0, "%s: %s", svc_name(cmd), s);
			break;
		case svc_sellscreen: wlog(0, "sellscreen"); break;
		case svc_skybox: wlog(0, "skybox %s", msg_string(m)); break;
		case svc_bf: break;
		case svc_fog:
			for(i = 0; i < 4; i++) msg_byte(m);
			msg_short(m);
			break;
		case svc_achievement: wlog(0, "achievement %s", msg_string(m));
			break;
		case svc_localsound: {
			int mask = msg_byte(m);
			i = mask & SND_LARGESOUND ? (uint16_t)msg_short(m) : msg_byte(m);
			wlog(0, "localsound %s", i > 0 && i < W.numsounds ?
					W.sounds[i] : "?");
			v[0] = v[1] = v[2] = 0;
			hook_sound(-1, 0, i, v, 1, 0);
			break; }
		default:
			wlog(0, "illegible server message %d at byte %d of %d",
					cmd, m->pos - 1, len);
			return;
		}
	}
	if(m->bad) wlog(0, "server message ran past its end (%d bytes)", len);
}

void parse_client_message(const uint8_t *data, int len)
{
	msg_t mm, *m = &mm;
	msg_init(m, data, len);
	W.msgs_c2s++;
	W.bytes_c2s += len;
	while(!m->bad){
		int cmd = msg_byte(m);
		if(cmd == -1) return;
		switch(cmd){
		case clc_nop: break;
		case clc_disconnect: wlog(1, "disconnect"); break;
		case clc_stringcmd: wlog(1, "stringcmd: %s", msg_string(m)); break;
		case clc_move:
			W.move.time = msg_float(m);
			for(int i = 0; i < 3; i++)
				W.move.angles[i] = W.protocol == PROTOCOL_NETQUAKE ?
					msg_angle(m, W.pflags) :
					msg_angle16(m, W.pflags);
			W.move.forward = msg_short(m);
			W.move.side = msg_short(m);
			W.move.up = msg_short(m);
			W.move.buttons = msg_byte(m);
			W.move.impulse = msg_byte(m);
			W.move.when = W.now;
			W.move.count++;
			memcpy(W.viewangles, W.move.angles, sizeof W.viewangles);
			if(W.move.impulse)
				wlog(1, "move impulse %d", W.move.impulse);
			if(W.trace >= 2)
				wlog(1, "move %.0f %.0f fwd %d side %d up %d btn %d",
					W.move.angles[0], W.move.angles[1],
					W.move.forward, W.move.side, W.move.up,
					W.move.buttons);
			break;
		default:
			wlog(1, "illegible client message %d", cmd);
			return;
		}
	}
}
