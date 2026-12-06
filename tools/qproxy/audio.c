// audio.c -- spatialized playback of the game's sounds, mixed like Quake's
// snd_dma.c. Output goes to PipeWire when built with PIPEWIRE=1, otherwise
// the functions do nothing.
#include "qp.h"
#include <math.h>
#include <string.h>

#define OUT_RATE 44100
#define MAX_CHANNELS 160 // dynamic first, statics after
#define NUM_DYNAMIC 32

typedef struct {
	wav_t *w;
	uint64_t pos;  // 32.32 fixed point sample position
	uint64_t step;
	int ent, ch, looping;
	float org[3], vol, dist_mult;
	int left, right; // 0..256*255
} chan_t;

static chan_t chans[MAX_CHANNELS];
static int nstatic;
static float lorg[3], lright[3];
static int muted, active;

static void spatialize(chan_t *c)
{
	if(c->ent == W.viewentity || c->ent < 0){
		c->left = c->right = (int)(c->vol * 255);
		return;
	}
	float v[3], d = 0;
	for(int i = 0; i < 3; i++){ v[i] = c->org[i] - lorg[i]; d += v[i]*v[i]; }
	d = sqrtf(d);
	if(d > 0) for(int i = 0; i < 3; i++) v[i] /= d;
	float dist = d * c->dist_mult;
	float dot = v[0]*lright[0] + v[1]*lright[1] + v[2]*lright[2];
	float r = c->vol * 255 * (1 - dist) * (1 + dot);
	float l = c->vol * 255 * (1 - dist) * (1 - dot);
	c->right = r < 0 ? 0 : (int)r;
	c->left = l < 0 ? 0 : (int)l;
}

static void mix(int16_t *out, unsigned frames)
{
	static int32_t acc[2 * 8192];
	if(frames > 8192) frames = 8192;
	memset(acc, 0, frames * 2 * sizeof *acc);
	for(int i = 0; i < MAX_CHANNELS; i++){
		chan_t *c = &chans[i];
		if(!c->w || muted || (!c->left && !c->right)){
			if(c->w && !c->looping){ // still advance one-shots
				c->pos += c->step * frames;
				if((c->pos >> 32) >= (uint64_t)c->w->count) c->w = NULL;
			}
			continue;
		}
		for(unsigned f = 0; f < frames; f++){
			uint64_t s = c->pos >> 32;
			if(s >= (uint64_t)c->w->count){
				if(c->looping && c->w->loopstart >= 0){
					c->pos = (uint64_t)c->w->loopstart << 32;
					s = c->w->loopstart;
				}else{
					c->w = NULL;
					break;
				}
			}
			int v = c->w->samples[s];
			acc[f*2] += (v * c->left) >> 8;
			acc[f*2+1] += (v * c->right) >> 8;
			c->pos += c->step;
		}
	}
	for(unsigned f = 0; f < frames * 2; f++){
		int v = acc[f] / 3;
		out[f] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	}
}

static chan_t *pick_channel(int ent, int ch)
{
	chan_t *best = &chans[0];
	uint64_t bestleft = UINT64_MAX;
	for(int i = 0; i < NUM_DYNAMIC; i++){
		chan_t *c = &chans[i];
		if(ch && c->ent == ent && c->ch == ch) return c; // override
		if(!c->w) return c;
		uint64_t left = c->w->count - (c->pos >> 32);
		if(left < bestleft){ bestleft = left; best = c; }
	}
	return best;
}

#ifdef HAVE_PIPEWIRE
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

static struct pw_thread_loop *loop;
static struct pw_stream *stream;
#define LOCK() if(active == 1) pw_thread_loop_lock(loop)
#define UNLOCK() if(active == 1) pw_thread_loop_unlock(loop)

static void on_process(void *ud)
{
	(void)ud;
	struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
	if(!b) return;
	struct spa_buffer *buf = b->buffer;
	int16_t *dst = buf->datas[0].data;
	if(!dst) return;
	unsigned stride = 4, n = buf->datas[0].maxsize / stride;
	if(b->requested && b->requested < n) n = b->requested;
	if(n > 8192) n = 8192;
	mix(dst, n);
	buf->datas[0].chunk->offset = 0;
	buf->datas[0].chunk->stride = stride;
	buf->datas[0].chunk->size = n * stride;
	pw_stream_queue_buffer(stream, b);
}

static const struct pw_stream_events stream_events = {
	PW_VERSION_STREAM_EVENTS,
	.process = on_process,
};

int audio_init(void)
{
	pw_init(NULL, NULL);
	loop = pw_thread_loop_new("qproxy-audio", NULL);
	if(!loop) return 0;
	stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "qproxy",
		pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio",
			PW_KEY_MEDIA_CATEGORY, "Playback",
			PW_KEY_MEDIA_ROLE, "Game", NULL),
		&stream_events, NULL);
	if(!stream) return 0;
	uint8_t pod[1024];
	struct spa_pod_builder bld = SPA_POD_BUILDER_INIT(pod, sizeof pod);
	const struct spa_pod *params[1];
	params[0] = spa_format_audio_raw_build(&bld, SPA_PARAM_EnumFormat,
		&SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_S16,
			.channels = 2, .rate = OUT_RATE));
	if(pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
			PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
			| PW_STREAM_FLAG_RT_PROCESS, params, 1) < 0)
		return 0;
	if(pw_thread_loop_start(loop) < 0) return 0;
	active = 1;
	return 1;
}

void audio_shutdown(void)
{
	if(active != 1) return;
	pw_thread_loop_stop(loop);
	pw_stream_destroy(stream);
	pw_thread_loop_destroy(loop);
	pw_deinit();
	active = 0;
}
const char *audio_backend(void)
{
	return active == 1 ? "pipewire" : active == 2 ? "wav file" : "off";
}
#else
#define LOCK()
#define UNLOCK()
int audio_init(void){ (void)mix; return 0; }
void audio_shutdown(void){}
const char *audio_backend(void)
{
	return active == 2 ? "wav file" : "off (built without PipeWire)";
}
#endif

void audio_listener(const float org[3], const float ang[3])
{
	if(!active) return;
	float y = ang[1] * (float)M_PI / 180;
	LOCK();
	memcpy(lorg, org, sizeof lorg);
	lright[0] = sinf(y); lright[1] = -cosf(y); lright[2] = 0;
	for(int i = 0; i < MAX_CHANNELS; i++)
		if(chans[i].w) spatialize(&chans[i]);
	UNLOCK();
}

void audio_play(int ent, int ch, wav_t *w, const float org[3], float vol,
		float attn)
{
	if(!active || !w || !w->count) return;
	LOCK();
	chan_t *c = pick_channel(ent, ch);
	memset(c, 0, sizeof *c);
	c->w = w;
	c->step = ((uint64_t)w->rate << 32) / OUT_RATE;
	c->ent = ent; c->ch = ch;
	memcpy(c->org, org, sizeof c->org);
	c->vol = vol;
	c->dist_mult = attn / 1000;
	spatialize(c);
	UNLOCK();
}

void audio_static(wav_t *w, const float org[3], float vol, float attn)
{
	if(!active || !w || w->loopstart < 0) return;
	if(NUM_DYNAMIC + nstatic >= MAX_CHANNELS) return;
	LOCK();
	chan_t *c = &chans[NUM_DYNAMIC + nstatic++];
	memset(c, 0, sizeof *c);
	c->w = w;
	c->step = ((uint64_t)w->rate << 32) / OUT_RATE;
	c->ent = 0;
	c->looping = 1;
	memcpy(c->org, org, sizeof c->org);
	c->vol = vol;
	c->dist_mult = attn / 64 / 1000;
	spatialize(c);
	UNLOCK();
}

void audio_stop(int ent, int ch)
{
	if(!active) return;
	LOCK();
	for(int i = 0; i < NUM_DYNAMIC; i++)
		if(chans[i].ent == ent && chans[i].ch == ch) chans[i].w = NULL;
	UNLOCK();
}

void audio_stop_all(void)
{
	if(!active) return;
	LOCK();
	memset(chans, 0, sizeof chans);
	nstatic = 0;
	UNLOCK();
}

void audio_mute(int m){ muted = m; }

// --audio-wav: mix in the main loop and write the result to a WAV file, for
// recording a session or checking the mixer without a sound server
static FILE *wavf;
static uint32_t wav_frames;

int audio_wav_open(const char *path)
{
	wavf = fopen(path, "wb");
	if(!wavf) return 0;
	uint8_t hdr[44] = { 0 };
	fwrite(hdr, 1, 44, wavf); // filled in by audio_wav_close
	active = 2;
	return 1;
}

void audio_wav_pump(double seconds)
{
	static double owed;
	if(!wavf) return;
	owed += seconds * OUT_RATE;
	while(owed >= 1){
		int16_t out[2 * 1024];
		unsigned n = owed > 1024 ? 1024 : (unsigned)owed;
		mix(out, n);
		fwrite(out, 4, n, wavf);
		wav_frames += n;
		owed -= n;
	}
}

void audio_wav_close(void)
{
	if(!wavf) return;
	uint32_t data = wav_frames * 4;
	uint8_t h[44];
	memcpy(h, "RIFF", 4);
	uint32_t v = 36 + data; memcpy(h + 4, &v, 4);
	memcpy(h + 8, "WAVEfmt ", 8);
	v = 16; memcpy(h + 16, &v, 4);
	uint16_t s = 1; memcpy(h + 20, &s, 2);
	s = 2; memcpy(h + 22, &s, 2);
	v = OUT_RATE; memcpy(h + 24, &v, 4);
	v = OUT_RATE * 4; memcpy(h + 28, &v, 4);
	s = 4; memcpy(h + 32, &s, 2);
	s = 16; memcpy(h + 34, &s, 2);
	memcpy(h + 36, "data", 4);
	memcpy(h + 40, &data, 4);
	fseek(wavf, 0, SEEK_SET);
	fwrite(h, 1, 44, wavf);
	fclose(wavf);
	wavf = NULL;
}
