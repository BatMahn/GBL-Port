#include "development.h"
/* sfx.c - see sfx.h. */
#include "sfx.h"

#include "sdlcompat.h"   /* SDL3 (SDL2 in the legacy build: SDL=2) */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define SFX_VOICES 24
#define SFX_CACHE  512
enum { DOS_BLOCK_FRAMES = 512, DOS_OUTPUT_RATIO = 4, SFX_OUTPUT_HZ = 11025 * DOS_OUTPUT_RATIO };

typedef struct { unsigned char *data; int len; Uint32 last; } clip;
typedef struct { float samples[2][DOS_BLOCK_FRAMES * 2]; int read_block, phase; } dos_mixer;
typedef struct { float direction; int32_t due_tick; int delay_ticks; } positional_sound;
typedef struct { const clip *c; double pos, step; float l, r; int loop, is_voice, is_menu, index, prio; clip own;
                 float ang; float level; double pan_at; int objloop, suffix, head_pending;
                 int32_t start_tick; } voice;                       /* ang: a positional sound's direction (degrees, SFX_NO_ANG: a fixed pan),
                                                                  * level its volume, pan_at the next pan refresh (samples);
                                                                  * objloop: an object sound task's loop (sfx_play_pcm_objloop) */
#define SFX_NO_ANG (-100000.0f)
/* the engine's sound table (0x1024e6a8, copied by 0x10030590): {sound, priority, playing cap, rate}; -1 = none
 * (priority default 0x32, no cap, the default rate). A later entry for the same sound replaces the earlier (64). */
static const short SND_TABLE[][4] = {
    {3, 80, -1, -1},
    {4, 80, -1, -1},
    {5, 80, -1, -1},
    {9, 80, -1, -1},
    {12, 80, -1, -1},
    {14, 80, 1, -1},
    {15, 80, 1, -1},
    {16, 80, -1, -1},
    {62, 80, -1, -1},
    {64, 80, -1, -1},
    {68, 80, -1, -1},
    {75, 80, -1, -1},
    {88, 80, -1, -1},
    {89, 80, -1, -1},
    {90, 80, -1, -1},
    {91, 80, -1, -1},
    {92, 80, -1, -1},
    {93, 80, -1, -1},
    {95, 80, -1, -1},
    {96, 80, -1, -1},
    {97, 80, -1, -1},
    {98, 80, -1, -1},
    {99, 80, -1, -1},
    {100, 80, -1, -1},
    {101, 80, -1, -1},
    {102, 80, -1, -1},
    {103, 80, -1, -1},
    {104, 80, -1, -1},
    {105, 80, -1, -1},
    {106, 80, -1, -1},
    {107, 80, -1, -1},
    {108, 80, -1, -1},
    {109, 80, -1, -1},
    {110, 100, -1, -1},
    {112, 80, -1, -1},
    {114, 80, -1, -1},
    {115, 80, -1, -1},
    {116, 80, -1, -1},
    {117, 80, -1, -1},
    {118, 80, -1, -1},
    {120, 80, -1, -1},
    {121, 80, -1, -1},
    {131, 80, -1, -1},
    {135, 80, -1, -1},
    {136, 80, -1, -1},
    {165, 80, -1, -1},
    {166, 80, -1, -1},
    {168, 80, -1, -1},
    {169, 80, -1, -1},
    {170, 80, -1, -1},
    {171, 80, -1, -1},
    {174, 80, -1, -1},
    {175, 80, -1, -1},
    {176, 80, -1, -1},
    {177, 80, -1, -1},
    {181, -1, 1, -1},
    {182, 80, -1, -1},
    {183, 80, -1, -1},
    {184, 80, -1, -1},
    {185, 80, -1, -1},
    {186, 80, -1, -1},
    {188, 80, 2, -1},
    {189, 80, -1, -1},
    {197, 100, 1, -1},
    {200, 80, -1, -1},
    {208, 100, -1, -1},
    {209, 80, 2, -1},
    {210, 80, 2, -1},
    {211, 80, 2, -1},
    {223, 0, -1, -1},
    {226, -1, -1, -1},
    {227, 100, 4, -1},
    {231, 80, -1, -1},
    {233, 80, -1, -1},
    {235, 80, 2, -1},
    {236, 80, -1, -1},
    {240, 80, -1, -1},
    {246, 80, 2, -1},
    {249, 80, -1, -1},
    {252, 80, -1, -1},
    {254, 80, -1, -1},
    {255, 80, -1, -1},
    {258, 80, -1, -1},
    {261, 80, -1, -1},
    {262, 80, -1, -1},
    {263, 80, -1, -1},
    {267, 80, -1, -1},
    {268, 80, -1, -1},
    {269, 80, -1, -1},
    {270, 80, -1, -1},
    {271, 80, -1, -1},
    {272, 80, -1, -1},
    {273, 80, -1, -1},
    {274, 80, -1, -1},
    {275, 80, -1, -1},
    {276, 80, -1, -1},
    {279, 80, -1, -1},
    {280, 80, -1, -1},
    {283, 80, -1, -1},
    {284, 80, -1, -1},
    {285, 80, -1, -1},
    {286, 80, -1, -1},
    {287, 80, -1, -1},
    {288, 80, -1, -1},
    {289, 80, -1, -1},
    {290, 80, -1, -1},
    {292, 80, -1, -1},
    {293, 80, -1, -1},
    {294, 80, -1, -1},
    {295, 80, -1, -1},
    {296, 80, -1, -1},
    {297, 80, -1, -1},
    {298, 80, 2, -1},
    {299, 80, 2, -1},
    {307, 80, -1, -1},
    {308, 80, -1, -1},
    {309, 80, -1, -1},
    {310, 80, -1, -1},
    {311, 80, -1, -1},
    {312, 80, -1, -1},
    {313, 80, -1, -1},
    {314, 80, -1, -1},
    {315, 80, -1, -1},
    {316, 0, 1, -1},
    {320, 80, -1, -1},
    {321, 80, -1, -1},
    {322, 80, -1, -1},
    {323, 80, -1, -1},
    {324, 80, -1, -1},
    {326, 80, -1, -1},
    {327, 10, 1, -1},
    {330, 80, -1, -1},
    {331, 80, -1, -1},
    {332, 80, -1, -1},
    {333, 80, -1, -1},
    {334, 80, -1, -1},
    {336, 80, -1, -1},
    {337, 80, -1, -1},
    {338, 80, -1, -1},
};
static void snd_rule(int index, int *prio, int *cap)
{
    size_t k;
    *prio = 0x32; *cap = -1;
    for (k = 0; k < sizeof SND_TABLE / sizeof SND_TABLE[0]; k++)
        if (SND_TABLE[k][0] == index) { if (SND_TABLE[k][1] != -1) *prio = SND_TABLE[k][1]; *cap = SND_TABLE[k][2]; return; }
}

struct sfx_s {
    float gain_fx, gain_voice;   /* sfx_set_gains; 0 = unset (full) */
    int   next_is_voice;         /* the next sfx_play_g is on the voice channel */
    int   next_is_objloop;       /* the next sfx_play_pcm is an object loop (its own channels) */
    long  plays, mixed_frames, callbacks;
    uint32_t pitch_rng;
    sfx_music_fn music; void *music_user;
    int   paused;                /* sfx_pause */
    float lyaw;                  /* the listener's yaw (sfx_set_listener_yaw): positional pans at their start */
    prj_archive *a;
    SDL_AudioStream *dev;        /* the device's stream (SDL_OpenAudioDeviceStream); its lock guards the voices */
    int    rate;
    int    dos;
    int32_t tick;
    dos_mixer digital, menu;
    clip   cache[SFX_CACHE];
    voice  v[SFX_VOICES];
};

/* SFLX (engine 0x10032238 / block decoder 0x1003356c): "SFLX", u32, u32 block count (+8), u16 samples per block (+12),
 * then blocks: a header byte - bits 6-7 the interpolation (0 none, 1 half the samples coded then doubled, 2 a quarter,
 * quadrupled, linearly), bits 0-3 the codec: 0 silence, 1 the previous block again, 2 / 3 / 4 delta codes of 1 / 2 / 4
 * bits (first 2 / 4 / 16 table bytes, each delta = byte x 2 - 128; codes LSB first) added to a running sample clamped to
 * +-127, 5 raw unsigned bytes. The running sample carries from block to block. Out: unsigned 8-bit at 11025 Hz. */
int sfx_decode_sflx(const uint8_t *rec, size_t len, unsigned char **out);
static int sflx_decode(const uint8_t *rec, size_t len, unsigned char **out);
int sfx_decode_sflx(const uint8_t *rec, size_t len, unsigned char **out) { return sflx_decode(rec, len, out); }
static int sflx_decode(const uint8_t *rec, size_t len, unsigned char **out)
{
    uint32_t nb, b;
    unsigned bs, n, i;
    size_t p = 14, o = 0;
    int prev = 0;
    unsigned char *dst, buf[2048], blk[2048];
    if (len < 14) return -1;
    nb = (uint32_t)rec[8] | (uint32_t)rec[9] << 8 | (uint32_t)rec[10] << 16 | (uint32_t)rec[11] << 24;
    bs = (unsigned)rec[12] | (unsigned)rec[13] << 8;
    if (bs == 0 || bs > 2048 || nb > 1000000) return -1;
    dst = malloc((size_t)nb * bs + 1);
    if (!dst) return -1;
    memset(buf, 0x80, sizeof buf);
    for (b = 0; b < nb && p < len; b++) {
        int h = rec[p++], m = h >> 6, c = h & 15;
        n = bs >> (m > 2 ? 2 : m);
        if (c == 0) { memset(buf, 0x80, n); prev = 0; }
        else if (c == 1) { /* the previous block's samples again */ }
        else if (c >= 2 && c <= 4) {
            int k = c == 2 ? 2 : c == 3 ? 4 : 16, bits = c == 2 ? 1 : c == 3 ? 2 : 4, t[16], j;
            if (p + (size_t)k > len) break;
            for (j = 0; j < k; j++) t[j] = rec[p + (size_t)j] * 2 - 128;
            p += (size_t)k;
            for (i = 0; i < n;) {
                unsigned byte;
                int q;
                if (p >= len) break;
                byte = rec[p++];
                for (q = 0; q < 8 / bits && i < n; q++) {
                    prev += t[byte & (unsigned)(k - 1)];
                    byte >>= bits;
                    prev = prev > 127 ? 127 : prev < -127 ? -127 : prev;
                    buf[i++] = (unsigned char)(prev + 128);
                }
            }
        } else if (c == 5) {
            if (p + n > len) break;
            memcpy(buf, rec + p, n); p += n; prev = buf[n - 1] - 128;
        } else break;
        if (m) {   /* linear interpolation up to the block size */
            unsigned f = 1u << m, q;
            for (i = 0; i < n; i++) {
                int a0 = buf[i], a1 = i + 1 < n ? buf[i + 1] : buf[i];
                for (q = 0; q < f && i * f + q < bs; q++) blk[i * f + q] = (unsigned char)(a0 + (a1 - a0) * (int)q / (int)f);
            }
            memcpy(dst + o, blk, bs);
        } else memcpy(dst + o, buf, bs);
        o += bs;
    }
    *out = dst;
    return (int)o;
}

int sfx_decode(prj_archive *a, int index, unsigned char **out)
{
    prj_record r;
    int n;
    *out = NULL;
    if (!a) return -1;
    {
        int t = prj_find_type(a, "SNDS");
        if (t < 0 || prj_read(a, t, index, &r) != PRJ_OK) return -1;
    }
    if (r.size < 14 || memcmp(r.data, "SFLX", 4) != 0) { prj_record_free(&r); return -1; }
    n = sflx_decode(r.data, r.size, out);
    prj_record_free(&r);
    return n;
}

static void set_lr(voice *vc, float volume, float pan)
{
    if (pan < -1) pan = -1;
    if (pan > 1) pan = 1;
    vc->l = volume * (pan <= 0 ? 1.0f : 1.0f - pan);
    vc->r = volume * (pan >= 0 ? 1.0f : 1.0f + pan);
}
static void mix_voices(sfx *s, float *o, int frames, int dos)
{
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *vc = &s->v[k];
        if (!vc->c || vc->head_pending || vc->start_tick || (s->paused && !vc->is_menu)) continue;
        double step = vc->step;
        if (dos) {
            /* Miles 0x8d724 steps in 16.16 with a half-sample initial carry.
             * The SB16 tap is a direct copy within 655 of unity. */
            const double fixed = floor(step * (DOS_OUTPUT_RATIO * 65536));
            step = fabs(fixed - 65536.0) <= 655.0 ? 1.0 : fixed / 65536.0;
            vc->pos = floor(vc->pos) + 0.5;
        }
        const int n = vc->c->len;
        for (int f = 0; f < frames; f++) {
            if (vc->ang != SFX_NO_ANG && vc->pos >= vc->pan_at) {
                /* GBL 0x41260 (every frame): a positional channel's pan (0x41800: its direction against the camera's
                 * yaw NOW) is set when its start time comes - after the travel delay - and again with each chunk of
                 * 0x2000 bytes the streamer feeds (0x40a70: +0x1e8 blocks of the sample's block size) */
                set_lr(vc, vc->level, sfx_pan(sfx_pan_engine_ang(s->lyaw, vc->ang)));
                vc->pan_at += 8192.0;
            }
            if (vc->pos >= n) {
                if (vc->loop) vc->pos = dos ? 0.5 : 0.0;
                else { if (!vc->suffix) vc->c = NULL; break; }
            }
            const int i = (int)vc->pos;
            float sample = ((float)vc->c->data[i] - 128.0f) / 128.0f;
            if (dos) {
                /* 0x7fd50 constructs 16-bit channel contributions. Keep
                 * their low bits until after the full channel sum. */
                o[2 * f] += floorf(sample * vc->l * 32768.0f) / 32768.0f;
                o[2 * f + 1] += floorf(sample * vc->r * 32768.0f) / 32768.0f;
            } else {
                /* Shell interpolation and its existing ramp at either edge. */
                const float b = i + 1 < n ? ((float)vc->c->data[i + 1] - 128.0f) / 128.0f :
                                vc->loop ? ((float)vc->c->data[0] - 128.0f) / 128.0f : 0.0f;
                sample += (b - sample) * (float)(vc->pos - i);
                if (!vc->loop) {
                    const float ramp = 28.0f;
                    float env = 1.0f;
                    if (vc->pos < ramp) env = (float)vc->pos / ramp;
                    if (n - vc->pos < ramp) env = (float)(n - vc->pos) / ramp;
                    sample *= env;
                }
                o[2 * f] += sample * vc->l;
                o[2 * f + 1] += sample * vc->r;
            }
            s->mixed_frames++;
            vc->pos += step;
        }
        if (dos && vc->c && !vc->loop && !vc->suffix && vc->pos >= n) vc->c = NULL;
    }
}

static void mix_dos(sfx *s, float *out, int frames)
{
    /* Pausing holds the mission's buffered samples and clock. Menu effects
     * can still play while the mission mix is held. */
    dos_mixer *m = s->paused ? &s->menu : &s->digital;
    for (int f = 0; f < frames; f++) {
        const int phase = m->phase;
        if (phase == 0) {
            m->read_block ^= 1;
            float *next = m->samples[m->read_block ^ 1];
            memset(next, 0, sizeof m->samples[0]);
            mix_voices(s, next, DOS_BLOCK_FRAMES, 1);
            /* 0x8c184 clips the sum and takes the signed high byte. */
            for (int i = 0; i < DOS_BLOCK_FRAMES * 2; i++)
                next[i] = fminf(127.0f, fmaxf(-128.0f, floorf(next[i] * 128.0f))) / 128.0f;
        }
        const float *block = m->samples[m->read_block];
        const int at = phase / DOS_OUTPUT_RATIO;
        const float *a = block + 2 * at;
        const float *b = at + 1 < DOS_BLOCK_FRAMES ? a + 2 : m->samples[m->read_block ^ 1];
        const float fraction = (float)(phase % DOS_OUTPUT_RATIO) / DOS_OUTPUT_RATIO;
        out[2 * f] += a[0] + (b[0] - a[0]) * fraction;
        out[2 * f + 1] += a[1] + (b[1] - a[1]) * fraction;
        m->phase = (phase + 1) % (DOS_BLOCK_FRAMES * DOS_OUTPUT_RATIO);
    }
}

static void mix(void *user, Uint8 *stream, int len)
{
    sfx *s = user;
    float *o = (float *)stream;
    const int frames = len / (int)(2 * sizeof(float));
    memset(stream, 0, (size_t)len);
    s->callbacks++;
    if (!s->paused && s->music) s->music(s->music_user, o, frames);
    if (s->dos) {
        mix_dos(s, o, frames);
        for (int f = 0; f < frames * 2; f++) o[f] = fminf(1.0f, fmaxf(-1.0f, o[f]));
    } else {
        mix_voices(s, o, frames, 0);
        for (int f = 0; f < frames * 2; f++) o[f] = tanhf(o[f] * 0.6f);
    }
}

/* SDL request sizes are independent of the DOS mixer block size. */
#define SFX_BLOCK 1024
static FILE *s_test_wav;   /* TEST ONLY (MW2_SFX_WAV): the mix rendered on the simulation's clock (sfx_test_clock) */
static double s_test_t = -1;
static void SDLCALL feed(void *user, SDL_AudioStream *st, int additional, int total)
{
    float buf[SFX_BLOCK * 2];
    const int frame_bytes = 2 * (int)sizeof(float);
    (void)total;
    while (additional > 0) {
        int frames = (additional + frame_bytes - 1) / frame_bytes;
        if (frames > SFX_BLOCK) frames = SFX_BLOCK;
        const int bytes = frames * frame_bytes;
        if (mw2_development_env("MW2_SFX_WAV")) memset(buf, 0, (size_t)bytes);   /* TEST ONLY: mixed by sfx_test_clock instead */
        else mix(user, (Uint8 *)buf, bytes);
        if (!SDL_PutAudioStreamData(st, buf, bytes)) return;
        additional -= bytes;
    }
}

/* TEST ONLY (MW2_SFX_WAV=file): the mix of the time since the last call (t: the simulation's seconds) appended to the
 * file as raw 32-bit float stereo at the device rate - a recording on the game's own clock, for level comparisons */
void sfx_test_clock(sfx *s, double t)
{
    static float buf[SFX_BLOCK * 2];
    const char *f = mw2_development_env("MW2_SFX_WAV");
    long n;
    if (!s || !f || t < 0) return;
    if (!s_test_wav) { s_test_wav = fopen(f, "wb"); s_test_t = t; if (!s_test_wav) return; }
    n = (long)((t - s_test_t) * s->rate);
    SDL_LockAudioStream(s->dev);
    while (n > 0) {
        int k = n > SFX_BLOCK ? SFX_BLOCK : (int)n;
        mix(s, (Uint8 *)buf, k * (int)(2 * sizeof(float)));
        fwrite(buf, sizeof(float), (size_t)k * 2, s_test_wav);
        n -= k; s_test_t += (double)k / s->rate;
    }
    SDL_UnlockAudioStream(s->dev);
    fflush(s_test_wav);
}

sfx *sfx_create(prj_archive *a, int dos)
{
    SDL_AudioSpec want;
    sfx *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->a = a;
    s->dos = dos;
    SDL_zero(want);
    want.freq = SFX_OUTPUT_HZ; want.format = SDL_AUDIO_F32; want.channels = 2;
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");   /* the device's period as SDL2's samples = 1024 (an env var wins) */
    s->dev = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, feed, s);
    if (!s->dev) { free(s); return NULL; }
    s->rate = want.freq;   /* the stream converts to the device's rate, as SDL2 did with no allowed changes */
    SDL_ResumeAudioStreamDevice(s->dev);
    return s;
}

void sfx_destroy(sfx *s)
{
    int i;
    if (!s) return;
    if (mw2_development_env("MW2_SFX_TRACE")) fprintf(stderr, "sfx: %ld plays, %ld callbacks, %ld frames mixed\n", s->plays, s->callbacks, s->mixed_frames);
    SDL_DestroyAudioStream(s->dev);   /* closes the device */
    for (i = 0; i < SFX_CACHE; i++) free(s->cache[i].data);
    free(s);
}

static int sfx_play_g(sfx *s, int index, float volume, float pan, int rate, int menu, int suffix,
                      const positional_sound *position);
static float speech_level(const sfx *s);
void sfx_set_gains(sfx *s, float effects, float voice)
{
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    s->gain_fx = effects <= 0 ? -1.0f : effects;   /* -1: silent */
    s->gain_voice = voice <= 0 ? -1.0f : voice;
    for (int k = 0; k < SFX_VOICES; k++)
        if (s->v[k].c && s->v[k].is_voice) set_lr(&s->v[k], speech_level(s), 0.0f);
    SDL_UnlockAudioStream(s->dev);
}
static float gain_of(float g) { return g == 0 ? 1.0f : g < 0 ? 0.0f : g; }
/* The game scales and rounds before Miles clamps the level. Scenery
 * divides the rounded value by four first (GBL 0x41abc). */
static float dos_level_gain(int level, float slider, int scenery)
{
    int scaled = (int)((float)level * slider + 0.5f);
    if (scenery) scaled >>= 2;
    if (scaled > 127) scaled = 127;
    return scaled > 0 ? (float)(scaled + 1) / 128.0f : 0.0f;
}
static clip *snd_clip(sfx *s, int index)
{
    if (!s || index <= 0 || index >= SFX_CACHE) return NULL;
    clip *c = &s->cache[index];
    if (!c->data) c->len = sfx_decode(s->a, index, &c->data);
    return c->data && c->len > 0 ? c : NULL;
}

/* GBL 0x42950 / 0x41460: both mission and cockpit speech use AIL level 100
 * times the VOICE slider, rounded to a whole level before mixing. */
static float speech_level(const sfx *s)
{
    return dos_level_gain(100, gain_of(s->gain_voice), 0);
}

void sfx_play(sfx *s, int index, int level, float pan)
{
    if (s && level > 0) sfx_play_g(s, index, dos_level_gain(level, gain_of(s->gain_fx), 0), pan, 11025, 0, 0, NULL);
}
int sfx_play_voice(sfx *s, int index, int suffix)
{
    if (!s || (suffix && !snd_clip(s, suffix))) return 0;
    s->next_is_voice = 1;
    const int played = sfx_play_g(s, index, speech_level(s), 0.0f, 11025, 0, suffix, NULL);
    s->next_is_voice = 0;
    return played;
}
double sfx_log_time = -1;   /* TEST ONLY (MW2_SFX_LOG): the caller's clock (s) printed with each play */
/* TEST ONLY (MW2_SFX_SIMCLOCK=1): the voice channel counts as busy for each line's length on that clock (sfx_log_time),
 * not while the audio device plays it - headless runs go faster than real time, so voice order is checkable */
static double s_sim_voice_end = -1;
static void sim_voice(int samples) { if (mw2_development_env("MW2_SFX_SIMCLOCK")) s_sim_voice_end = sfx_log_time + samples / 11025.0; }
static void sfx_log(const char *what, int index, float volume, int voice, float pan, int delay_ticks)
{
    char pn[32] = "";
    if (!mw2_development_env("MW2_SFX_LOG")) return;
    if (pan != 0.0f) snprintf(pn, sizeof pn, " pan %.2f", (double)pan);   /* off centre only */
    if (delay_ticks > 0) fprintf(stderr, "SFXLOG %.3f %s %d vol %.2f delay %.3f%s\n", sfx_log_time, what, index, (double)volume, delay_ticks / 182.0, pn);
    else fprintf(stderr, "SFXLOG %.3f %s %d vol %.2f%s%s\n", sfx_log_time, what, index, (double)volume, voice ? " voice" : "", pn);
}
static int sfx_play_g(sfx *s, int index, float volume, float pan, int rate, int menu, int suffix,
                      const positional_sound *position)
{
    clip *c;
    int k, best = 0;
    if (s && index > 0) sfx_log("snd", index, volume, s->next_is_voice, pan, position ? position->delay_ticks : 0);   /* TEST ONLY */
    if (!s || !(c = snd_clip(s, index))) return 0;
    s->plays++;
    SDL_LockAudioStream(s->dev);
    {   /* the engine (0x10032ad0 -> 0x10032000): a sound at its playing cap (the table's) does not start; else a free
         * one of the 8 effect handles, else the last playing one of LOWER priority is stolen; none: it does not play.
         * Voice lines have their own handles. */
        int prio, cap, same = 0, busy = 0, steal = -1;
        snd_rule(index, &prio, &cap);
        for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c && s->v[k].index == index) same++;
        if (cap >= 0 && same >= cap) { SDL_UnlockAudioStream(s->dev); return 0; }
        /* the object loops have channels of their own (GBL 0x418e0 takes 8..15, 0x41980..0x419a4; 0x40a70 hands out 0..7, the count
         * +0x44 = 8 set at 0x44953 -> 0x41070): they do not fill the eight */
        for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c && !s->v[k].is_voice && !s->v[k].objloop) { busy++; if (s->v[k].prio < prio && !s->v[k].loop) steal = k; }
        best = -1;
        if (s->next_is_voice || busy < 8) { for (k = 0; k < SFX_VOICES; k++) if (!s->v[k].c) { best = k; break; } }
        else best = steal;
        if (best < 0) { SDL_UnlockAudioStream(s->dev); return 0; }
        s->v[best].index = index; s->v[best].prio = prio;
    }
    s->v[best].c = c;
    s->v[best].suffix = suffix;
    s->v[best].loop = 0;
    s->v[best].is_menu = menu;
    s->v[best].head_pending = s->next_is_voice;
    s->v[best].is_voice = s->next_is_voice; s->next_is_voice = 0;
    s->v[best].pos = 0.0;
    s->v[best].start_tick = position ? position->due_tick : 0;
    s->v[best].step = (double)rate / s->rate;
    set_lr(&s->v[best], volume, pan);
    s->v[best].ang = position ? position->direction : SFX_NO_ANG;
    s->v[best].level = volume; s->v[best].pan_at = 0; s->v[best].objloop = 0;
    SDL_UnlockAudioStream(s->dev);
    return 1;
}

static int sfx_varied_rate(sfx *s)
{
    s->pitch_rng = s->pitch_rng * 1103515245u + 12345u;
    return sfx_pitch_rate((s->pitch_rng >> 16) & 0x7fffu);
}

void sfx_play_varied(sfx *s, int index, int level, float pan, int rate)
{
    if (s && level > 0) sfx_play_g(s, index, dos_level_gain(level, gain_of(s->gain_fx), 0), pan,
                                 rate ? rate : sfx_varied_rate(s), 0, 0, NULL);
}

void sfx_play_at(sfx *s, int index, float dx, float dz, float listener_yaw) { sfx_play_at3(s, index, dx, 0.0f, dz, listener_yaw, 0); }
void sfx_play_at_h(sfx *s, int index, float dx, float dz, float listener_yaw, int half) { sfx_play_at3(s, index, dx, 0.0f, dz, listener_yaw, half); }
/* the pan of a positional sound as the port's pan: the vector's yaw (GBL 0x2aee0's angle, 16.16 degrees: atan2(x, z);
 * both under 1e-7 - the zero vector - 45 degrees; DOS 0x3a9e5), then sfx_pan_engine_ang (GBL 0x41800: floored, the
 * fractions kept - the 3D-card edition's 0x10032c10 took whole degrees and truncated), clamped to 15..111 of 0..127,
 * through the mixer's table (sfx_pan). DOSBox YELLSCN1 (heading 158), the in-game menu's sounds
 * (the zero vector): pan 111 - L 0.790 R 0.197 */
static float pos_ang(float dx, float dz)
{
    return fabsf(dx) < 1e-7f && fabsf(dz) < 1e-7f ? 45.0f : atan2f(dx, dz) * 180.0f / 3.14159265f;
}
int sfx_pos_pan_engine(float dx, float dz, float listener_yaw) { return sfx_pan_engine_ang(listener_yaw, pos_ang(dx, dz)); }
void sfx_set_listener_yaw(sfx *s, float yaw)
{
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    s->lyaw = yaw;
    SDL_UnlockAudioStream(s->dev);
}
float sfx_pos_pan(float dx, float dz, float listener_yaw) { return sfx_pan(sfx_pos_pan_engine(dx, dz, listener_yaw)); }
void sfx_play_at3(sfx *s, int index, float dx, float dy, float dz, float listener_yaw, int half)
{
    if (s) sfx_play_positional(s, index, (long)sqrtf(dx * dx + dy * dy + dz * dz),
                               pos_ang(dx, dz), listener_yaw, half, s->tick, 6, 0);
}

void sfx_play_positional(sfx *s, int index, long dist_cm, float direction, float listener_yaw, int half,
                         int32_t tick, int frame_ticks, int rate)
{
    if (!s) return;
    int level = sfx_pos_level(dist_cm);
    if (level <= 0) return;
    if (half) level >>= 1;
    if (!rate) rate = sfx_varied_rate(s);
    /* GBL 0x4154e stores the due tick when it reserves the channel. */
    const int delay = sfx_delay_ticks(dist_cm, frame_ticks);
    const positional_sound position = {direction, delay ? tick + delay : 0, delay};
    sfx_set_listener_yaw(s, listener_yaw);
    sfx_play_g(s, index, dos_level_gain(level, gain_of(s->gain_fx), 0),
               sfx_pan(sfx_pan_engine_ang(listener_yaw, direction)), rate, 0, 0, &position);
}

void sfx_play_menu(sfx *s, int index, float listener_yaw)
{
    if (s) sfx_play_g(s, index, dos_level_gain(sfx_pos_level(0), gain_of(s->gain_fx), 0),
                      sfx_pos_pan(0, 0, listener_yaw), sfx_varied_rate(s), 1, 0, NULL);
}

void sfx_preview_effects(sfx *s, int rate)
{
    if (s) sfx_play_g(s, 0xd2, dos_level_gain(100, gain_of(s->gain_fx), 0), 0.0f, rate, 1, 0, NULL);
}

void sfx_preview_voice(sfx *s, int enabled)
{
    if (s) sfx_play_g(s, enabled ? 0x36 : 0x54, enabled ? speech_level(s) : dos_level_gain(100, 1.0f, 0),
                      0.0f, 11025, 1, 0, NULL);
}

int sfx_play_pcm(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop)
{
    if (s) volume = s->next_is_voice ? speech_level(s) : volume * gain_of(s->gain_fx);
    int k, best = -1;
    if (s && pcm) sfx_log("pcm", len, volume, s->next_is_voice, 0.0f, 0);   /* TEST ONLY */
    if (!s || !pcm || len <= 0 || rate <= 0) return -1;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++) if (!s->v[k].c) { best = k; break; }
    if (best < 0) best = 0;
    s->v[best].index = -1; s->v[best].prio = 0x32; s->v[best].is_menu = 0;
    s->v[best].own.data = (unsigned char *)pcm;   /* not owned: never freed here */
    s->v[best].own.len = len;
    s->v[best].c = &s->v[best].own;
    s->v[best].suffix = 0;
    s->v[best].head_pending = s->next_is_voice;
    s->v[best].start_tick = 0;
    s->v[best].pos = 0;
    s->v[best].step = (double)rate / (double)s->rate;
    s->v[best].l = s->v[best].r = volume;
    s->v[best].loop = loop;
    s->v[best].is_voice = s->next_is_voice; s->next_is_voice = 0;
    s->v[best].ang = SFX_NO_ANG; s->v[best].objloop = s->next_is_objloop; s->next_is_objloop = 0;
    SDL_UnlockAudioStream(s->dev);
    return 0;
}

int sfx_play_pcm_objloop(sfx *s, const unsigned char *pcm, int len, int rate, float volume)
{
    int r;
    if (!s) return -1;
    s->next_is_objloop = 1;
    r = sfx_play_pcm(s, pcm, len, rate, volume, 1);
    s->next_is_objloop = 0;
    return r;
}

int sfx_play_pcm_voice(sfx *s, const unsigned char *pcm, int len)
{
    if (!s) return 0;
    s->next_is_voice = 1;
    const int played = sfx_play_pcm(s, pcm, len, 11025, 1.0f, 0) == 0;
    s->next_is_voice = 0;
    return played;
}

void sfx_update(sfx *s, int32_t tick)
{
    if (!s) return;
    const int test_clock = mw2_development_env("MW2_SFX_SIMCLOCK") != NULL;
    SDL_LockAudioStream(s->dev);
    s->tick = tick;
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (!v->c) continue;
        if (v->start_tick) {
            /* The game feeds a delayed handle on the first update whose
             * clock reaches its deadline (0x4129f). */
            if (tick < v->start_tick) continue;
            v->start_tick = 0;
            set_lr(v, v->level, sfx_pan(sfx_pan_engine_ang(s->lyaw, v->ang)));
            v->pan_at = 8192.0;
        }
        if (!v->is_voice) continue;
        if (v->head_pending) {
            /* 0x42950 reserves a handle. 0x41260 feeds its first block. */
            v->head_pending = 0;
            sim_voice(v->c->len);
            continue;
        }
        if (!v->suffix || (test_clock ? sfx_log_time < s_sim_voice_end : v->pos < v->c->len)) continue;
        /* GBL 0x40f10 reserves the active handle at the end of the first
         * clip. The next game update feeds the suffix through 0x41260. */
        const int index = v->suffix;
        v->suffix = 0;
        v->index = index;
        v->c = &s->cache[index];
        v->pos = 0;
        sim_voice(v->c->len);
        sfx_log("snd", index, v->l, 1, 0.0f, 0);
    }
    SDL_UnlockAudioStream(s->dev);
}

int sfx_voice_busy(sfx *s)
{
    int on = 0;
    if (!s) return 0;
    const int test_clock = mw2_development_env("MW2_SFX_SIMCLOCK") != NULL;
    SDL_LockAudioStream(s->dev);
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (!v->c || !v->is_voice) continue;
        if (!test_clock || v->head_pending || v->suffix || sfx_log_time < s_sim_voice_end) on = 1;
        else v->c = NULL;
    }
    SDL_UnlockAudioStream(s->dev);
    return on;
}

void sfx_stop_voice(sfx *s)
{
    int k;
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c && s->v[k].is_voice) s->v[k].c = NULL;
    SDL_UnlockAudioStream(s->dev);
    s_sim_voice_end = -1;   /* TEST ONLY clock */
}

int sfx_playing(sfx *s, int index)
{
    int k, on = 0;
    if (!s || index <= 0 || index >= SFX_CACHE) return 0;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c == &s->cache[index]) on = 1;
    SDL_UnlockAudioStream(s->dev);
    return on;
}

void sfx_stop_pcm(sfx *s, const unsigned char *pcm)
{
    int k;
    if (!s || !pcm) return;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c == &s->v[k].own && s->v[k].own.data == pcm) s->v[k].c = NULL;
    SDL_UnlockAudioStream(s->dev);
}

void sfx_pcm_level(sfx *s, const unsigned char *pcm, float volume, float pan)
{
    int k;
    if (!s || !pcm) return;
    volume *= gain_of(s->gain_fx);   /* the EFFECTS slider, as sfx_play_pcm */
    if (pan < -1) pan = -1;
    if (pan > 1) pan = 1;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++)
        if (s->v[k].c == &s->v[k].own && s->v[k].own.data == pcm) {
            s->v[k].l = volume * (pan <= 0 ? 1.0f : 1.0f - pan);
            s->v[k].r = volume * (pan >= 0 ? 1.0f : 1.0f + pan);
        }
    SDL_UnlockAudioStream(s->dev);
}

void sfx_update_objloop(sfx *s, const unsigned char *pcm, int level, float pan, int rate)
{
    if (!s || !pcm || rate <= 0) return;
    SDL_LockAudioStream(s->dev);
    const float volume = dos_level_gain(level, gain_of(s->gain_fx), 1);
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (v->c != &v->own || v->own.data != pcm) continue;
        set_lr(v, volume, pan);
        v->step = (double)rate / (double)s->rate;
    }
    SDL_UnlockAudioStream(s->dev);
}

void sfx_stop_loops(sfx *s)
{
    int k;
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].loop) { s->v[k].c = NULL; s->v[k].loop = 0; }
    SDL_UnlockAudioStream(s->dev);
}

void sfx_pause(sfx *s, int on)
{
    int k;
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    if (on && !s->paused) {   /* engine 0x10031f30: the effect samples end (0x10032c70), the voice and the music pause */
        for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c && !s->v[k].loop && !s->v[k].is_voice) s->v[k].c = NULL;
        if (s->dos) memset(&s->menu, 0, sizeof s->menu);
    }
    s->paused = on != 0;
    SDL_UnlockAudioStream(s->dev);
}

void sfx_set_music(sfx *s, sfx_music_fn fn, void *user)
{
    if (!s) return;
    SDL_LockAudioStream(s->dev);
    s->music = fn; s->music_user = user;
    SDL_UnlockAudioStream(s->dev);
}
int sfx_rate(const sfx *s) { return s ? s->rate : SFX_OUTPUT_HZ; }
void sfx_lock(sfx *s) { if (s) SDL_LockAudioStream(s->dev); }
void sfx_unlock(sfx *s) { if (s) SDL_UnlockAudioStream(s->dev); }
