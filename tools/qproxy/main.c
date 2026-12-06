// main.c -- qproxy: watch the NetQuake protocol between a client and a
// server (UDP man in the middle), or play back a .dem file, and show the
// shared entity state in an X11 window. See README.md.
#define _GNU_SOURCE
#include "qp.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

play_t P;

double now_seconds(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int use_x = 1, use_audio = 1;

// ---- hooks from the decoder ----

void hook_serverinfo(void)
{
	audio_stop_all();
	if(use_x) view_newmap();
}

void hook_sound(int ent, int ch, int snum, const float org[3], float vol,
		float attn)
{
	if(!use_audio || snum <= 0 || snum >= W.numsounds) return;
	audio_play(ent, ch, wav_get(W.sounds[snum]), org, vol, attn);
}

void hook_stopsound(int ent, int ch){ if(use_audio) audio_stop(ent, ch); }

void hook_staticsound(const staticsound_t *s)
{
	if(!use_audio || s->sound <= 0 || s->sound >= W.numsounds) return;
	audio_static(wav_get(W.sounds[s->sound]), s->origin, s->vol / 255.0f,
			s->atten);
}

// ---- demo playback ----

static uint8_t *demo;
static int demo_len, demo_pos, demo_start;

static int demo_open(const char *name)
{
	FILE *f = fopen(name, "rb");
	if(f){
		fseek(f, 0, SEEK_END);
		demo_len = ftell(f);
		fseek(f, 0, SEEK_SET);
		demo = malloc(demo_len);
		if(fread(demo, 1, demo_len, f) != (size_t)demo_len) demo_len = 0;
		fclose(f);
	}else{ // look inside the paks: "demo1" or "demos/demo1.dem"
		char p[300];
		const char *ext = strstr(name, ".dem") ? "" : ".dem";
		snprintf(p, sizeof p, "%s%s", name, ext); // id1 keeps them at the root
		demo = data_load(p, &demo_len);
		if(!demo){
			snprintf(p, sizeof p, "demos/%s%s", name, ext);
			demo = data_load(p, &demo_len);
		}
		if(!demo) return 0;
	}
	// first line is the CD track, e.g. "-1\n" or "2\n"
	int i = 0;
	while(i < demo_len && i < 16 && demo[i] != '\n') i++;
	demo_start = demo_pos = i + 1;
	return demo_len > demo_start;
}

static int demo_block(void)
{ // one recorded server message: [len][3 view angles][message]
	if(demo_pos + 16 > demo_len){ P.demo_eof = 1; return 0; }
	msg_t m;
	msg_init(&m, demo + demo_pos, 16);
	int len = msg_long(&m);
	float ang[3];
	for(int i = 0; i < 3; i++) ang[i] = msg_float(&m);
	if(len < 0 || demo_pos + 16 + len > demo_len){ P.demo_eof = 1; return 0; }
	memcpy(W.viewangles, ang, sizeof ang);
	parse_server_message(demo + demo_pos + 16, len);
	demo_pos += 16 + len;
	P.demo_blocks++;
	return 1;
}

static void demo_restart(void)
{
	demo_pos = demo_start;
	P.demo_eof = 0;
	P.vtime = 0;
	P.demo_blocks = 0;
	audio_stop_all();
}

// read messages until the newest one is ahead of the view time, as the
// engine's CL_GetMessage does for demos
static void demo_advance(void)
{
	if(P.seek_restart){ P.seek_restart = 0; demo_restart(); }
	if(P.demo_eof){
		if(P.loop){ demo_restart(); wlog(2, "demo restarted"); }
		return;
	}
	int guard = 0;
	while(!P.demo_eof && guard++ < 2000){
		int stepping = P.paused && P.step;
		if(P.paused && !stepping) break;
		if(W.signon >= 3 && W.mtime[0] > 0 && P.vtime < W.mtime[0]
				&& !stepping)
			break;
		demo_block();
		if(stepping && W.signon >= 3 && W.mtime[0] > 0){
			P.step = 0;
			P.vtime = W.mtime[0];
		}
		// a new level restarts the server clock; catch up to it
		if(W.mtime[0] > 0 && (P.vtime < W.mtime[1] - 0.2
				|| P.vtime > W.mtime[0] + 1))
			P.vtime = W.mtime[1];
	}
	if(P.demo_eof) wlog(2, "end of demo after %lu messages", P.demo_blocks);
}

// ---- UDP proxy ----

#define NETFLAG_LENGTH_MASK 0x0000ffff
#define NETFLAG_DATA 0x00010000
#define NETFLAG_ACK 0x00020000
#define NETFLAG_NAK 0x00040000
#define NETFLAG_EOM 0x00080000
#define NETFLAG_UNRELIABLE 0x00100000
#define NETFLAG_CTL 0x80000000u
#define CCREQ_CONNECT 0x01
#define CCREQ_SERVER_INFO 0x02
#define CCREQ_PLAYER_INFO 0x03
#define CCREQ_RULE_INFO 0x04
#define CCREP_ACCEPT 0x81
#define CCREP_REJECT 0x82
#define CCREP_SERVER_INFO 0x83
#define MAX_SESS 8

typedef struct {
	uint8_t buf[65536 + 1024];
	int len;
	uint32_t expect;
	int synced;
} reasm_t;

typedef struct {
	int used;
	struct sockaddr_in client, server;
	int down, up; // client-facing and server-facing sockets
	double last;
	reasm_t r[2];
	uint32_t unrel[2];
	unsigned long pkts[2];
} sess_t;

static int ctl_sock = -1, uctl_sock = -1;
static struct sockaddr_in server_addr, last_ctl_client;
static sess_t sess[MAX_SESS];
static int watched = -1;

static const char *addrstr(const struct sockaddr_in *a)
{
	static char b[4][32];
	static int i;
	i = (i + 1) & 3;
	snprintf(b[i], 32, "%s:%d", inet_ntoa(a->sin_addr), ntohs(a->sin_port));
	return b[i];
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static int udp_socket(const char *ip, int port)
{
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if(s < 0) return -1;
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	a.sin_addr.s_addr = ip && *ip ? inet_addr(ip) : INADDR_ANY;
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	if(bind(s, (struct sockaddr *)&a, sizeof a) < 0){ close(s); return -1; }
	return s;
}

static int sock_port(int s)
{
	struct sockaddr_in a;
	socklen_t l = sizeof a;
	getsockname(s, (struct sockaddr *)&a, &l);
	return ntohs(a.sin_port);
}

static int resolve(const char *hostport, int defport, struct sockaddr_in *out)
{
	char host[256];
	snprintf(host, sizeof host, "%s", hostport);
	int port = defport;
	char *c = strrchr(host, ':');
	if(c){ *c = 0; port = atoi(c + 1); }
	struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM },
		*res;
	if(getaddrinfo(*host ? host : "127.0.0.1", NULL, &hints, &res)) return 0;
	*out = *(struct sockaddr_in *)res->ai_addr;
	out->sin_port = htons(port);
	freeaddrinfo(res);
	return 1;
}

static void deliver(int dir, const uint8_t *d, int len)
{
	if(dir == 0) parse_server_message(d, len);
	else parse_client_message(d, len);
}

static void inspect(sess_t *s, int dir, const uint8_t *d, int len)
{
	s->pkts[dir]++;
	if(len < 8 || s != &sess[watched]) return;
	uint32_t h = be32(d), seq = be32(d + 4);
	uint32_t flags = h & ~NETFLAG_LENGTH_MASK;
	if(flags & NETFLAG_DATA){
		reasm_t *r = &s->r[dir];
		if(!r->synced || seq > r->expect){ // first fragment we see
			if(r->synced) wlog(2, "reliable stream skipped %u..%u",
					r->expect, seq - 1);
			r->synced = 1;
			r->expect = seq;
			r->len = 0;
		}
		if(seq != r->expect) return; // retransmission
		r->expect++;
		if(r->len + len - 8 <= (int)sizeof r->buf){
			memcpy(r->buf + r->len, d + 8, len - 8);
			r->len += len - 8;
		}
		if(flags & NETFLAG_EOM){
			deliver(dir, r->buf, r->len);
			r->len = 0;
		}
	}else if(flags & NETFLAG_UNRELIABLE){
		if(seq < s->unrel[dir]) return; // stale, the client drops it too
		s->unrel[dir] = seq + 1;
		deliver(dir, d + 8, len - 8);
	}
}

static sess_t *sess_for_client(const struct sockaddr_in *a, int create)
{
	sess_t *freeone = NULL;
	for(int i = 0; i < MAX_SESS; i++){
		if(sess[i].used && sess[i].client.sin_addr.s_addr == a->sin_addr.s_addr
				&& sess[i].client.sin_port == a->sin_port)
			return &sess[i];
		if(!sess[i].used && !freeone) freeone = &sess[i];
	}
	return create ? freeone : NULL;
}

static void sess_close(sess_t *s)
{
	if(!s->used) return;
	wlog(2, "session %s closed", addrstr(&s->client));
	close(s->down);
	close(s->up);
	s->used = 0;
	if(s == &sess[watched]) watched = -1;
}

static const char *listen_ip;

static sess_t *sess_open(const struct sockaddr_in *client)
{
	sess_t *s = sess_for_client(client, 1);
	if(!s){
		wlog(2, "too many sessions, ignoring %s", addrstr(client));
		return NULL;
	}
	if(s->used) return s;
	memset(s, 0, sizeof *s);
	s->down = udp_socket(listen_ip, 0);
	s->up = udp_socket(NULL, 0);
	if(s->down < 0 || s->up < 0){
		wlog(2, "socket: %s", strerror(errno));
		if(s->down >= 0) close(s->down);
		if(s->up >= 0) close(s->up);
		return NULL;
	}
	s->used = 1;
	s->client = *client;
	s->server = server_addr;
	s->last = now_seconds();
	return s;
}

// a control reply from the server to a session's connect request
static void proxy_ctl_from_server(sess_t *s, uint8_t *d, int len)
{
	if(len < 5) return;
	int code = d[4];
	if(code == CCREP_ACCEPT && len >= 9){
		int port = d[5] | d[6] << 8 | d[7] << 16 | d[8] << 24;
		s->server = server_addr;
		s->server.sin_port = htons(port);
		memset(s->r, 0, sizeof s->r);
		memset(s->unrel, 0, sizeof s->unrel);
		if(watched < 0) watched = s - sess;
		// the client must talk to our game socket, not the server's
		int myport = sock_port(s->down);
		d[5] = myport & 255; d[6] = myport >> 8; d[7] = d[8] = 0;
		wlog(2, "accept: client %s <-> proxy :%d <-> server %s%s",
			addrstr(&s->client), myport, addrstr(&s->server),
			s == &sess[watched] ? " (watched)" : "");
		if(s == &sess[watched])
			snprintf(P.status, sizeof P.status, "client %s  server %s",
				addrstr(&s->client), addrstr(&s->server));
	}else if(code == CCREP_REJECT){
		msg_t m;
		msg_init(&m, d + 5, len - 5);
		wlog(2, "server rejected %s: %s", addrstr(&s->client),
				msg_string(&m));
	}
	sendto(ctl_sock, d, len, 0, (struct sockaddr *)&s->client,
			sizeof s->client);
	if(code == CCREP_REJECT) sess_close(s);
}

// replies to server browser queries
static void proxy_query_reply(uint8_t *d, int len)
{
	if(len >= 5 && d[4] == CCREP_SERVER_INFO){
		msg_t m;
		msg_init(&m, d + 5, len - 5);
		char addr[64], host[64];
		snprintf(addr, sizeof addr, "%s", msg_string(&m));
		snprintf(host, sizeof host, "%s", msg_string(&m));
		wlog(2, "server info: %s \"%s\" map %s", addr, host, msg_string(&m));
	}
	sendto(ctl_sock, d, len, 0, (struct sockaddr *)&last_ctl_client,
			sizeof last_ctl_client);
}

static void proxy_ctl_from_client(uint8_t *d, int len,
		const struct sockaddr_in *from)
{
	static const char *n[] = { "?", "connect", "server_info",
		"player_info", "rule_info" };
	int c = len >= 5 ? d[4] : 0;
	wlog(2, "control %s from %s", c <= 4 ? n[c] : "?", addrstr(from));
	if(c == CCREQ_CONNECT){
		// the server sends game data to whoever sent the connect, so
		// each client connects from its own socket here
		sess_t *s = sess_open(from);
		if(s){
			s->last = now_seconds();
			sendto(s->up, d, len, 0, (struct sockaddr *)&server_addr,
					sizeof server_addr);
		}
		return;
	}
	last_ctl_client = *from;
	sendto(uctl_sock, d, len, 0, (struct sockaddr *)&server_addr,
			sizeof server_addr);
}

static void proxy_poll(fd_set *rd)
{
	uint8_t buf[70000];
	struct sockaddr_in from;
	socklen_t fl;
	int n;
	if(FD_ISSET(ctl_sock, rd)){
		fl = sizeof from;
		n = recvfrom(ctl_sock, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
		if(n > 0){
			uint32_t h = be32(buf);
			if(h & NETFLAG_CTL) proxy_ctl_from_client(buf, n, &from);
			else{ // single-port servers: game traffic on the main port
				sess_t *s = sess_for_client(&from, 0);
				if(s){
					inspect(s, 1, buf, n);
					sendto(s->up, buf, n, 0, (struct sockaddr *)&s->server,
							sizeof s->server);
				}
			}
		}
	}
	if(FD_ISSET(uctl_sock, rd)){
		fl = sizeof from;
		n = recvfrom(uctl_sock, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
		if(n > 0 && (be32(buf) & NETFLAG_CTL)) proxy_query_reply(buf, n);
	}
	for(int i = 0; i < MAX_SESS; i++){
		sess_t *s = &sess[i];
		if(!s->used) continue;
		if(FD_ISSET(s->down, rd)){
			fl = sizeof from;
			n = recvfrom(s->down, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
			if(n > 0){
				s->client = from;
				s->last = now_seconds();
				inspect(s, 1, buf, n);
				sendto(s->up, buf, n, 0, (struct sockaddr *)&s->server,
						sizeof s->server);
			}
		}
		if(s->used && FD_ISSET(s->up, rd)){
			fl = sizeof from;
			n = recvfrom(s->up, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
			if(n > 0 && (be32(buf) & NETFLAG_CTL))
				proxy_ctl_from_server(s, buf, n);
			else if(n > 0){
				s->last = now_seconds();
				inspect(s, 0, buf, n);
				sendto(s->down, buf, n, 0, (struct sockaddr *)&s->client,
						sizeof s->client);
			}
		}
		if(s->used && now_seconds() - s->last > 60) sess_close(s);
	}
	if(watched < 0) // watch the next live session
		for(int i = 0; i < MAX_SESS; i++)
			if(sess[i].used){ watched = i; break; }
}

static int proxy_fds(fd_set *rd, int maxfd)
{
	FD_SET(ctl_sock, rd);
	FD_SET(uctl_sock, rd);
	maxfd = maxfd > ctl_sock ? maxfd : ctl_sock;
	maxfd = maxfd > uctl_sock ? maxfd : uctl_sock;
	for(int i = 0; i < MAX_SESS; i++){
		if(!sess[i].used) continue;
		FD_SET(sess[i].down, rd);
		FD_SET(sess[i].up, rd);
		if(sess[i].down > maxfd) maxfd = sess[i].down;
		if(sess[i].up > maxfd) maxfd = sess[i].up;
	}
	return maxfd;
}

// ---- text dump ("list" the entity state) ----

static void dump_state(FILE *f)
{
	fprintf(f, "map %s \"%s\" protocol %d servertime %.2f viewentity %d\n",
		W.nummodels > 1 ? W.models[1] : "?", W.levelname, W.protocol,
		W.mtime[0], W.viewentity);
	fprintf(f, "server msgs %lu (%lu bytes)  client msgs %lu (%lu bytes)  "
		"entity updates %lu  statics %d\n", W.msgs_s2c, W.bytes_s2c,
		W.msgs_c2s, W.bytes_c2s, W.updates_total, W.nstatics);
	fprintf(f, "health %d armor %d ammo %d shells %d nails %d rockets %d "
		"cells %d items %08x\n", W.cd.health, W.cd.armor, W.cd.ammo,
		W.cd.shells, W.cd.nails, W.cd.rockets, W.cd.cells, W.cd.items);
	fprintf(f, "%5s %-18s %8s %8s %8s %6s %6s %5s %4s %4s %3s %7s %6s\n",
		"ent", "model", "x", "y", "z", "pitch", "yaw", "frame", "skin",
		"cmap", "eff", "bits", "upd");
	for(int i = 0; i < W.num_ents; i++){
		ent_t *e = &W.ents[i];
		if(!e->known || e->msgtime != W.mtime[0]) continue;
		fprintf(f, "%5d %-18s %8.1f %8.1f %8.1f %6.1f %6.1f %5d %4d %4d "
			"%3d %07x %6u\n", i, model_short(e->cur.model),
			e->cur.origin[0], e->cur.origin[1], e->cur.origin[2],
			e->cur.angles[0], e->cur.angles[1], e->cur.frame,
			e->cur.skin, e->cur.colormap, e->cur.effects, e->bits,
			e->nupdates);
	}
	fprintf(f, "svc counts:");
	for(int i = 0; i < SVC_MAX; i++)
		if(W.svc_count[i]) fprintf(f, " %s=%lu", i ? svc_name(i) :
				"update", W.svc_count[i]);
	fprintf(f, "\n");
}

// ---- main ----

static void on_signal(int sig){ (void)sig; P.quit = 1; }

static void usage(void)
{
	fprintf(stderr,
"usage: qproxy [options] --demo FILE|NAME   play back a .dem (demo1 = from the paks)\n"
"       qproxy [options] --proxy SERVER[:PORT] [--listen [IP:]PORT]\n"
"options:\n"
"  --basedir DIR     game data folder with pak0.pak (default: search\n"
"                    ./id1, ../../src/ID1, $QUAKE_BASEDIR)\n"
"  --nox             no window: decode, print the log and a final state dump\n"
"  --trace [N]       print decoded messages (2 = every entity update)\n"
"  --noaudio         do not open PipeWire\n"
"  --audio-wav F     write the mixed sound to a WAV file instead\n"
"  --speed X         demo playback speed (default 1)\n"
"  --loop            restart the demo at its end\n"
"  --size WxH        window size (default 1400x860)\n"
"  --view N          0 top, 1 front, 2 side, 3 angled (default)\n"
"  --zoom Z          pixels per world unit (default 0.35)\n"
"  --labels N        0 off, 1 some, 2 all with changed fields\n"
"  --select N        select entity N\n"
"  --screenshot F --at T   play the demo to server time T, save F (PPM), quit\n");
	exit(1);
}

int main(int argc, char **argv)
{
	const char *demo_name = NULL, *server = NULL, *listen_arg = "26001";
	const char *basedir = getenv("QUAKE_BASEDIR"), *shot = NULL;
	const char *wavout = NULL;
	double shot_at = 0;
	struct { const char *n; float v; } vopts[8];
	int nvopts = 0;
	int ww = 1400, wh = 860, trace = 0;
	P.speed = 1;
	for(int i = 1; i < argc; i++){
		const char *a = argv[i];
#define ARG (i + 1 < argc ? argv[++i] : (usage(), ""))
		if(!strcmp(a, "--demo")) demo_name = ARG;
		else if(!strcmp(a, "--proxy")) server = ARG;
		else if(!strcmp(a, "--listen")) listen_arg = ARG;
		else if(!strcmp(a, "--basedir")) basedir = ARG;
		else if(!strcmp(a, "--nox")) use_x = 0;
		else if(!strcmp(a, "--noaudio")) use_audio = 0;
		else if(!strcmp(a, "--audio-wav")) wavout = ARG;
		else if(!strcmp(a, "--loop")) P.loop = 1;
		else if(!strcmp(a, "--speed")) P.speed = atof(ARG);
		else if(!strcmp(a, "--size")) sscanf(ARG, "%dx%d", &ww, &wh);
		else if(!strcmp(a, "--screenshot")) shot = ARG;
		else if(!strcmp(a, "--at")) shot_at = atof(ARG);
		else if(nvopts < 8 && (!strcmp(a, "--view") || !strcmp(a, "--select")
				|| !strcmp(a, "--zoom") || !strcmp(a, "--labels"))){
			vopts[nvopts].n = a + 2;
			vopts[nvopts++].v = atof(ARG);
		}
		else if(!strcmp(a, "--trace")){
			trace = 1;
			if(i + 1 < argc && argv[i+1][0] >= '0' && argv[i+1][0] <= '9')
				trace = atoi(argv[++i]);
		}else usage();
	}
	if(!demo_name == !server) usage();
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	const char *tries[] = { basedir, "id1", "ID1", "../../src/ID1",
		"src/ID1", NULL };
	for(int i = 0; i < 5; i++){
		if(!tries[i] || !data_exists_dir(tries[i])) continue;
		int n = data_init(tries[i]);
		fprintf(stderr, "qproxy: game data %s (%d files)\n", tries[i], n);
		break;
	}
	W.trace = trace || !use_x;
	world_init();
	if(wavout && use_x && !shot){
		if(!audio_wav_open(wavout)){
			fprintf(stderr, "qproxy: cannot write %s\n", wavout);
			return 1;
		}
		use_audio = 1;
	}else if(use_audio && use_x && !shot){
		if(!audio_init()) use_audio = 0;
	}else use_audio = 0;
	if(demo_name){
		if(!demo_open(demo_name)){
			fprintf(stderr, "qproxy: cannot open demo %s\n", demo_name);
			return 1;
		}
		P.mode = 0;
		snprintf(P.source, sizeof P.source, "demo %s", demo_name);
	}else{
		P.mode = 1;
		if(!resolve(server, 26000, &server_addr)){
			fprintf(stderr, "qproxy: cannot resolve %s\n", server);
			return 1;
		}
		static char lip[64];
		int lport = 26001;
		const char *c = strrchr(listen_arg, ':');
		if(c){
			snprintf(lip, sizeof lip, "%.*s", (int)(c - listen_arg),
					listen_arg);
			listen_ip = lip;
			lport = atoi(c + 1);
		}else lport = atoi(listen_arg);
		ctl_sock = udp_socket(listen_ip, lport);
		uctl_sock = udp_socket(NULL, 0);
		if(ctl_sock < 0 || uctl_sock < 0){
			fprintf(stderr, "qproxy: cannot bind port %d: %s\n", lport,
					strerror(errno));
			return 1;
		}
		snprintf(P.source, sizeof P.source, "proxy :%d -> %s", lport,
				addrstr(&server_addr));
		snprintf(P.status, sizeof P.status, "waiting: connect %s:%d",
				listen_ip ? listen_ip : "<this host>", lport);
		fprintf(stderr, "qproxy: listening on :%d, forwarding to %s\n"
			"qproxy: in Quake, type: connect <this host>:%d\n", lport,
			addrstr(&server_addr), lport);
	}
	if(!use_x){ // headless decode
		if(P.mode == 0){
			while(!P.demo_eof) demo_block();
			dump_state(stdout);
			return 0;
		}
		while(!P.quit){
			fd_set rd;
			FD_ZERO(&rd);
			int maxfd = proxy_fds(&rd, 0);
			struct timeval tv = { 1, 0 };
			if(select(maxfd + 1, &rd, NULL, NULL, &tv) > 0){
				W.now = now_seconds();
				proxy_poll(&rd);
			}
		}
		dump_state(stdout);
		return 0;
	}
	if(!view_init(ww, wh)){
		fprintf(stderr, "qproxy: cannot open the X display "
				"(try --nox)\n");
		return 1;
	}
	for(int i = 0; i < nvopts; i++) view_option(vopts[i].n, vopts[i].v);
	if(shot){ // render one frame at a given demo time, offline
		double clock = 0;
		while(!P.demo_eof && !(W.mtime[0] >= shot_at && W.signon >= 3)){
			double before = W.mtime[0];
			demo_block();
			if(W.mtime[0] > before && before > 0) clock += W.mtime[0] - before;
			W.now = clock;
		}
		P.vtime = W.mtime[0];
		for(int i = 0; i < nvopts; i++) view_option(vopts[i].n, vopts[i].v);
		view_frame();
		return view_screenshot(shot) ? 0 : 1;
	}
	double last = now_seconds(), clock = 0, lastdraw = 0;
	while(!P.quit){
		fd_set rd;
		FD_ZERO(&rd);
		int xfd = view_fd();
		FD_SET(xfd, &rd);
		int maxfd = xfd;
		if(P.mode == 1) maxfd = proxy_fds(&rd, maxfd);
		struct timeval tv = { 0, 5000 };
		select(maxfd + 1, &rd, NULL, NULL, &tv);
		double t = now_seconds(), dt = t - last;
		last = t;
		if(dt > 0.25) dt = 0.25;
		double rate = P.mode == 0 ? (P.paused ? 0 : P.speed) : 1;
		clock += dt * rate;
		W.now = clock;
		P.vtime += dt * rate;
		if(P.mode == 1){
			proxy_poll(&rd);
			// clamp into the last two server times, like CL_LerpPoint
			if(P.vtime > W.mtime[0]) P.vtime = W.mtime[0];
			if(P.vtime < W.mtime[1]) P.vtime = W.mtime[1];
		}else demo_advance();
		audio_wav_pump(dt * rate);
		if(!view_events()) break;
		if(t - lastdraw >= 1.0 / 60){
			view_frame();
			lastdraw = t;
		}
	}
	audio_shutdown();
	audio_wav_close();
	return 0;
}
