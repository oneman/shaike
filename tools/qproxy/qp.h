// qproxy: a NetQuake protocol man-in-the-middle proxy and entity state viewer.
// Shared declarations. See README.md.
#ifndef QP_H
#define QP_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#define MAX_EDICTS 8192
#define MAX_MODELS 2048
#define MAX_SOUNDS 2048
#define MAX_STATICS 4096
#define MAX_STATICSOUNDS 512
#define MAX_SCORES 16
#define TRAIL_LEN 48
#define MAX_EVENTS 256
#define MAX_LOG 400

#define PROTOCOL_NETQUAKE 15
#define PROTOCOL_FITZQUAKE 666
#define PROTOCOL_RMQ 999
#define PRFL_SHORTANGLE (1 << 1)
#define PRFL_FLOATANGLE (1 << 2)
#define PRFL_24BITCOORD (1 << 3)
#define PRFL_FLOATCOORD (1 << 4)
#define PRFL_EDICTSCALE (1 << 5)
#define PRFL_INT32COORD (1 << 7)

// entity update bits (svc fast update, high bit of the command byte set)
#define U_MOREBITS (1 << 0)
#define U_ORIGIN1 (1 << 1)
#define U_ORIGIN2 (1 << 2)
#define U_ORIGIN3 (1 << 3)
#define U_ANGLE2 (1 << 4)
#define U_STEP (1 << 5)
#define U_FRAME (1 << 6)
#define U_SIGNAL (1 << 7)
#define U_ANGLE1 (1 << 8)
#define U_ANGLE3 (1 << 9)
#define U_MODEL (1 << 10)
#define U_COLORMAP (1 << 11)
#define U_SKIN (1 << 12)
#define U_EFFECTS (1 << 13)
#define U_LONGENTITY (1 << 14)
#define U_EXTEND1 (1 << 15) // FitzQuake; in protocol 15 this is Nehahra's U_TRANS
#define U_ALPHA (1 << 16)
#define U_FRAME2 (1 << 17)
#define U_MODEL2 (1 << 18)
#define U_LERPFINISH (1 << 19)
#define U_SCALE (1 << 20)
#define U_EXTEND2 (1 << 23)

#define SU_VIEWHEIGHT (1 << 0)
#define SU_IDEALPITCH (1 << 1)
#define SU_PUNCH1 (1 << 2)
#define SU_VELOCITY1 (1 << 5)
#define SU_ITEMS (1 << 9)
#define SU_ONGROUND (1 << 10)
#define SU_INWATER (1 << 11)
#define SU_WEAPONFRAME (1 << 12)
#define SU_ARMOR (1 << 13)
#define SU_WEAPON (1 << 14)
#define SU_EXTEND1 (1 << 15)
#define SU_WEAPON2 (1 << 16)
#define SU_ARMOR2 (1 << 17)
#define SU_AMMO2 (1 << 18)
#define SU_SHELLS2 (1 << 19)
#define SU_NAILS2 (1 << 20)
#define SU_ROCKETS2 (1 << 21)
#define SU_CELLS2 (1 << 22)
#define SU_EXTEND2 (1 << 23)
#define SU_WEAPONFRAME2 (1 << 24)
#define SU_WEAPONALPHA (1 << 25)

#define SND_VOLUME (1 << 0)
#define SND_ATTENUATION (1 << 1)
#define SND_LARGEENTITY (1 << 3)
#define SND_LARGESOUND (1 << 4)
#define B_LARGEMODEL (1 << 0)
#define B_LARGEFRAME (1 << 1)
#define B_ALPHA (1 << 2)
#define B_SCALE (1 << 3)

enum {
	svc_bad, svc_nop, svc_disconnect, svc_updatestat, svc_version,
	svc_setview, svc_sound, svc_time, svc_print, svc_stufftext,
	svc_setangle, svc_serverinfo, svc_lightstyle, svc_updatename,
	svc_updatefrags, svc_clientdata, svc_stopsound, svc_updatecolors,
	svc_particle, svc_damage, svc_spawnstatic, svc_spawnbinary,
	svc_spawnbaseline, svc_temp_entity, svc_setpause, svc_signonnum,
	svc_centerprint, svc_killedmonster, svc_foundsecret,
	svc_spawnstaticsound, svc_intermission, svc_finale, svc_cdtrack,
	svc_sellscreen, svc_cutscene,
	svc_skybox = 37, svc_bf = 40, svc_fog = 41, svc_spawnbaseline2 = 42,
	svc_spawnstatic2 = 43, svc_spawnstaticsound2 = 44,
	svc_achievement = 52, svc_localsound = 56,
	SVC_MAX = 64
};
enum { clc_bad, clc_nop, clc_disconnect, clc_move, clc_stringcmd };
enum {
	TE_SPIKE, TE_SUPERSPIKE, TE_GUNSHOT, TE_EXPLOSION, TE_TAREXPLOSION,
	TE_LIGHTNING1, TE_LIGHTNING2, TE_WIZSPIKE, TE_KNIGHTSPIKE,
	TE_LIGHTNING3, TE_LAVASPLASH, TE_TELEPORT, TE_EXPLOSION2, TE_BEAM
};

// message reader
typedef struct {
	const uint8_t *data;
	int len, pos, bad;
} msg_t;
void msg_init(msg_t *m, const void *data, int len);
int msg_byte(msg_t *m);
int msg_char(msg_t *m);
int msg_short(msg_t *m);
int32_t msg_long(msg_t *m);
float msg_float(msg_t *m);
const char *msg_string(msg_t *m);
float msg_coord(msg_t *m, unsigned flags);
float msg_angle(msg_t *m, unsigned flags);
float msg_angle16(msg_t *m, unsigned flags);

// entity fields, one bit each in the "changed" masks
enum {
	F_MODEL, F_FRAME, F_COLORMAP, F_SKIN, F_EFFECTS,
	F_ORG0, F_ORG1, F_ORG2, F_ANG0, F_ANG1, F_ANG2,
	F_ALPHA, F_SCALE, F_COUNT
};
extern const char *field_names[F_COUNT];

typedef struct {
	float origin[3], angles[3];
	int model, frame, colormap, skin, effects, alpha, scale;
} estate_t;

typedef struct {
	int known;            // has a baseline or has been updated
	int has_baseline;
	estate_t base, cur;
	float msg_origin[2][3], msg_angles[2][3]; // [0] newest, for lerping
	double msgtime;       // server time of the message that updated it
	unsigned bits;        // U_* bits of the last update
	unsigned sentmask;    // F_* fields sent in the last update
	unsigned changedmask; // F_* fields whose value changed in it
	double fchanged[F_COUNT]; // wall clock time each field last changed
	double lastupdate;    // wall clock time of the last update
	unsigned nupdates;
	int oldframe;          // frame before the last frame change
	float trail[TRAIL_LEN][3];
	int trail_n, trail_i;
} ent_t;

typedef struct {
	float origin[3];
	int sound, vol, atten;
} staticsound_t;

// client data (svc_clientdata), the player's own view of itself
enum {
	CD_VIEWHEIGHT, CD_IDEALPITCH, CD_PUNCH, CD_VELOCITY, CD_ITEMS,
	CD_ONGROUND, CD_INWATER, CD_WEAPONFRAME, CD_ARMOR, CD_WEAPON,
	CD_HEALTH, CD_AMMO, CD_SHELLS, CD_NAILS, CD_ROCKETS, CD_CELLS,
	CD_ACTIVEWEAPON, CD_COUNT
};
typedef struct {
	int viewheight, idealpitch, punch[3];
	float velocity[3];
	int items, onground, inwater, weaponframe, armor, weapon, health, ammo;
	int shells, nails, rockets, cells, activeweapon;
	double changed[CD_COUNT];
	unsigned bits;
} clientdata_t;

typedef struct {
	char name[32];
	int frags, colors;
	double changed;
} score_t;

// one-shot events drawn on the map and written to the log
enum { EV_TEMPENT, EV_BEAM, EV_SOUND, EV_PARTICLE, EV_DAMAGE };
typedef struct {
	int type, sub, ent;
	double t; // wall clock
	float pos[3], pos2[3];
	char label[48];
} event_t;

typedef struct {
	double t;
	int dir; // 0 server->client, 1 client->server, 2 info
	char text[160];
} logline_t;

typedef struct {
	// connection level
	int protocol;
	unsigned pflags;
	int maxclients, gametype, signon, paused, intermission;
	char levelname[128];
	char models[MAX_MODELS][64];
	int nummodels;
	char sounds[MAX_SOUNDS][64];
	int numsounds;
	char lightstyles[64][64];
	int cdtrack;
	// entity state
	double mtime[2];
	int viewentity;
	ent_t *ents; // MAX_EDICTS
	int num_ents;
	estate_t statics[MAX_STATICS];
	int nstatics;
	staticsound_t staticsounds[MAX_STATICSOUNDS];
	int nstaticsounds;
	clientdata_t cd;
	int stats[32];
	score_t scores[MAX_SCORES];
	float viewangles[3]; // svc_setangle, clc_move, or the demo's angles
	// the client's last movement command
	struct {
		float time, angles[3];
		int forward, side, up, buttons, impulse;
		double when;
		unsigned count;
	} move;
	char centerprint[256];
	double centertime;
	// events and log
	event_t events[MAX_EVENTS];
	int nevents_total;
	logline_t log[MAX_LOG];
	int nlog_total;
	// counters
	unsigned long msgs_s2c, msgs_c2s, bytes_s2c, bytes_c2s;
	unsigned long svc_count[SVC_MAX];
	unsigned long updates_total;
	double now; // wall clock seconds, set by the main loop
	int trace;  // print decoded messages to stdout
} world_t;

extern world_t W;
void world_init(void);
void parse_server_message(const uint8_t *data, int len);
void parse_client_message(const uint8_t *data, int len);
void wlog(int dir, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *svc_name(int cmd);
const char *te_name(int t);
const char *model_short(int modelindex);
void ent_lerp(const ent_t *e, double t, float org[3], float ang[3]);
double world_frac(double t);

// hooks implemented elsewhere
void hook_serverinfo(void);              // new map: load geometry
void hook_sound(int ent, int ch, int snum, const float org[3], float vol,
		float attn);
void hook_stopsound(int ent, int ch);
void hook_staticsound(const staticsound_t *s);

// game data: pak files and model formats
int data_init(const char *dir); // directory holding pak0.pak (any case)
void *data_load(const char *name, int *len); // malloc'd, or NULL
int data_exists_dir(const char *dir);

typedef struct { float v[2][3]; } seg_t;
typedef struct {
	int firstseg, numsegs;
	float mins[3], maxs[3];
} submodel_t;
typedef struct {
	seg_t *segs;
	int nsegs;
	submodel_t *subs;
	int nsubs;
	float mins[3], maxs[3];
} bspgeo_t;
int bsp_load(const char *name, bspgeo_t *out);
void bsp_free(bspgeo_t *g);

typedef struct {
	int numverts, numtris, numframes;
	int (*tris)[3];
	float (*verts)[3]; // numframes * numverts
	char (*framenames)[16];
	float radius;
} mdlgeo_t;
mdlgeo_t *mdl_get(const char *name); // cached, NULL on failure

typedef struct {
	int16_t *samples;
	int count, rate, loopstart; // loopstart -1 when it does not loop
} wav_t;
wav_t *wav_get(const char *name); // cached, name relative to sound/

// audio (PipeWire or a no-op stub)
int audio_init(void);
void audio_shutdown(void);
void audio_listener(const float org[3], const float angles[3]);
void audio_play(int ent, int ch, wav_t *w, const float org[3], float vol,
		float attn);
void audio_static(wav_t *w, const float org[3], float vol, float attn);
void audio_stop(int ent, int ch);
void audio_stop_all(void);
void audio_mute(int m);
const char *audio_backend(void);
int audio_wav_open(const char *path);
void audio_wav_pump(double seconds);
void audio_wav_close(void);

// view
int view_init(int w, int h);
void view_frame(void);           // draw everything
int view_fd(void);
int view_events(void);           // returns 0 when the window was closed
int view_screenshot(const char *path); // write a PPM of the window
void view_newmap(void);
void view_option(const char *name, float v); // view, select, zoom, labels

// playback state shared between main.c and view.c
typedef struct {
	int mode;          // 0 demo, 1 proxy
	double speed;
	int paused;
	int step;          // advance one message
	int loop;
	double vtime;      // view time on the server clock
	char status[160];
	char source[256];
	int demo_eof;
	unsigned long demo_blocks;
	int quit;
	int seek_restart;
} play_t;
extern play_t P;
double now_seconds(void);
#endif
