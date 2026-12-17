/*
 * sfx.h - sound effects: the game's SNDS records mixed through SDL audio.
 *
 * SNDS record (engine sound code 0x100314e9..: 11025 Hz): "SFLX", u32 length of the rest,
 * u32 (51 in samples seen; unknown), then unsigned 8-bit mono samples. Records are addressed by
 * their PRJ index, as the weapon table (+0x24) and the message table (0x1024f144) do.
 */
#ifndef MW2_SFX_H
#define MW2_SFX_H

#include "prj.h"
#include <math.h>

typedef struct sfx_s sfx;

/* Opens an SDL audio device stream (SDL_INIT_AUDIO must be initialised). NULL if unavailable. */
sfx *sfx_create(prj_archive *a, int dos);
void sfx_destroy(sfx *s);
/* TEST ONLY: with MW2_SFX_WAV set, the mix up to the simulation time t (s) appended to that file (raw float stereo) */
void sfx_test_clock(sfx *s, double t);
/* Play SNDS record `index` (1-based PRJ index). volume 0..1, pan -1 (left) .. 1 (right). */
void sfx_play(sfx *s, int index, float volume, float pan);
/* Play a non-positional one-shot with the 0x41840 playback-rate selection. */
/* Pass zero rate to draw the playback pitch from the audio generator. */
void sfx_play_varied(sfx *s, int index, float volume, float pan, int rate);
/* Engine levels. Every sound, positional or not, reaches the mixer as an AIL volume 0..127 (0x100328e0 / DOS 0x409b0:
 * +0x468 = volume x the effects level 0x10000 >> 16) and pan 0..127 (+0x428; -1 = positional, 0x10032c10). The DOS
 * mixer (MW2.EXE's AIL, 0x79110) scales a channel by (volume + 1) / 128 and the pan by table 0xa42e0 T[i] = 2i (i <= 62)
 * else 128, / 128: the right channel by T[127 - pan], the left by T[pan] - a centred sound is at full level on both
 * sides. The port's scale is the positional one: level 100 = 0.8 (sfx_play_at_h). SFX_VOL(v): AIL volume v (clamped
 * at 127 = 1.0); SFX_V64 = volume 0x64 (0x10032b60 / DOS 0x40c50: edx = the volume, the first stack word the pan, then
 * the rate-table index - an unused argument of 0x100328e0 - and a channel priority 0x50 / 0x32, not a level).
 * DOSBox YELLSCN1 (SB16, each channel fitted on its own - DOSBox's right channel lags two samples, so a mono sum
 * cancels high frequencies, which had read as 0.42-0.62x and IREDMODE 1.1-1.6x): MECTURX2 (positional, 0 m) 0.785 /
 * 0.784, MECOMBEP 0.790 / 0.789, IREDMODE 0.70-0.78 (noisy), MECBSYRX (pan 0x2f) L 0.579 R 0.789 = 101/128 x 94/128 */
#define SFX_VOL(v) ((v) >= 127 ? 1.0f : (float)(v) * 0.008f)
#define SFX_V64 SFX_VOL(0x64)
/* an engine pan (0..127, 0x40 centre) as the port's pan (-1 left .. 1 right: the far side scaled by 1 - |pan|):
 * pan < 0x40 turns the left channel down (DOSBox: 0x2f right of centre), > 0x40 the right (0x4f: R 0.75) */
static inline float sfx_pan(int p)
{
    float l = p >= 63 ? 1.0f : (float)(2 * p) / 128.0f, r = 127 - p >= 63 ? 1.0f : (float)(2 * (127 - p)) / 128.0f;
    return l < 1.0f ? 1.0f - l : r < 1.0f ? r - 1.0f : 0.0f;
}
/* The EFFECTS and VOICE sliders (MW2SND.CFG +4 / +8, 16.16): every sound scaled by effects, voice lines (sfx_play_voice)
 * by voice instead. */
void sfx_set_gains(sfx *s, float effects, float voice);
int sfx_play_voice(sfx *s, int index, int suffix);   /* 1 if playback starts; 0 for no suffix */
void sfx_update_voice(sfx *s);                       /* feed a reserved speech clip on an active update */
/* Play at a world position relative to the listener (cm; listener facing yaw degrees). */
void sfx_play_at(sfx *s, int index, float dx, float dz, float listener_yaw);
/* the same; half = 1: the level halved (the engine's cockpit-view flag, 0x10032ad0 edx). Both start the sample
 * distance / 331 m/s late (0x10032ad0 -> 0x100328e0) */
void sfx_play_at_h(sfx *s, int index, float dx, float dz, float listener_yaw, int half);
/* the engine's positional sound (0x10032bf0 -> 0x10032ad0): (dx, dy, dz) is the vector the CALLER passes, relative to
 * the camera (PTR_DAT_1024e1cc +0 / +4 / +8, yaw +0xc) - most callers pass position - camera, but footsteps / gait
 * (0x1000b370), weapons (0x10043b59), effects (0x10045fca) and object loops (0x10032cc0) pass camera - position, so
 * their pan is mirrored (DOSBox: an LRM explosion straight ahead with the view glanced right is heard on the right).
 * Volume and delay by the 3D distance */
void sfx_play_at3(sfx *s, int index, float dx, float dy, float dz, float listener_yaw, int half);
void sfx_play_positional(sfx *s, int index, long dist_cm, float direction, float listener_yaw, int half, int frame_ticks, int rate);
/* GBL 0x41840 selects the playback rate of a positional sound from 0xa7a10. */
static inline int sfx_pitch_rate(unsigned roll)
{
    static const int rates[10] = {9922, 10143, 10364, 10584, 10804, 11025, 11246, 11466, 11686, 11907};
    return rates[roll % 10];
}
/* GBL 0x41710 rounds travel time. 0x4155d delays only past the current frame. */
static inline int sfx_delay_ticks(long dist_cm, int frame_ticks)
{
    const int ticks = (int)(((int64_t)dist_cm * 360 + 32768) / 65536);
    return ticks > frame_ticks ? ticks : 0;
}
/* GBL MW2.EXE 0x41690 (every positional one-shot: the wrappers 0x417e0, the weapons 0x53779, the effects 0x52656): the
 * level 0..100 for a distance in cm - whole metres (cm / 100, 0x416ba), none past 50 000 m (0x416cc), then 100 - h^2 x
 * 100 / 250000 with h the whole HUNDREDS of metres (a second / 100, 0x416e2): 100 to 4.99 km, 96 at 10 km, 64 at 30 km,
 * 0 at 50 km - in practice no fade. (The base game's 3D-card edition, 0x10032f60, divides once: 0 at 500 m. GBL's own
 * object loops 0x418e0 keep that 500 m curve - 0x41a75 compares the cm with 50000.) Emulated (tools/audit/sndvol_diff.py)
 * and DOSBox SEANSCN1 with the player 3 km up: other mechs' footsteps 1.5-4 km away at AIL level 50 (the cockpit
 * halving) - 0.396 of full scale, as near ones */
static inline int sfx_pos_level(long dist_cm)
{
    long m = dist_cm / 100;
    if (m > 50000) return 0;
    m /= 100;
    return (int)(100 - m * m * 100 / 250000);
}
/* GBL 0x41800: the pan for a direction a (degrees, 16.16 - fractions kept) heard facing yaw: 64 + (sin(yaw - a) >> 23)
 * - floored (sar; the 3D-card edition truncates, __ftol) - clamped 15..111. tools/audit/sndvol_diff.py runs it against
 * 0x41800 (whole degrees and truncation each differed by one step in ~27 % of directions) */
static inline int sfx_pan_engine_ang(float yaw, float a)
{
    int p = 64 + (int)floorf(64.0f * sinf((yaw - a) * 3.14159265f / 180.0f));
    return p < 15 ? 15 : p > 111 ? 111 : p;
}
/* the listener's yaw now (the camera's, each frame): a positional sound's pan is taken when it starts - after its
 * travel delay - and refreshed while it plays (GBL 0x41260 -> 0x41800) */
void  sfx_set_listener_yaw(sfx *s, float yaw);
/* the engine's positional pan (0x10032c10) for that vector: 15..111, and as the port's pan */
int   sfx_pos_pan_engine(float dx, float dz, float listener_yaw);
float sfx_pos_pan(float dx, float dz, float listener_yaw);
/* Play caller-owned unsigned 8-bit mono PCM at `rate` Hz (data must stay valid while playing).
 * loop = 1 repeats until sfx_stop_loops. Returns 0 on success. */
int  sfx_play_pcm(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop);
/* the same, looped, for an object sound task (GBL 0x418e0): on the loop channels (8..15), not one of the eight effect
 * channels */
int  sfx_play_pcm_objloop(sfx *s, const unsigned char *pcm, int len, int rate, float volume);
void sfx_stop_loops(sfx *s);
/* the in-game menu's pause (engine 0x10031f30 / 0x10031f50): one-shot effects end, voice, loops and music hold */
void sfx_pause(sfx *s, int on);
/* Menu feedback uses Effects volume and can play while mission audio is paused. */
void sfx_play_menu(sfx *s, int index, float listener_yaw);
/* 1 while a voice is playing sound `index` */
int  sfx_playing(sfx *s, int index);
/* 1 while a voice-channel sound (sfx_play_voice) plays */
int  sfx_voice_busy(sfx *s);
/* stop the voice-channel sound `index` (the end sequence's flush cutting a message line, 0x10031640) */
void sfx_stop_voice(sfx *s);
/* decode an SFLX sound (a SNDS record or a disc .SFL file) to unsigned 8-bit at 11025 Hz; free(*out). Bytes, or -1 */
int  sfx_decode_sflx(const unsigned char *rec, size_t len, unsigned char **out);
/* Play decoded PCM on the voice channel. Returns 1 if playback starts. Keep the buffer valid until playback ends. */
int sfx_play_pcm_voice(sfx *s, const unsigned char *pcm, int len);
/* stop every voice playing this buffer (sfx_play_pcm) */
void sfx_stop_pcm(sfx *s, const unsigned char *pcm);
/* set the volume (EFFECTS-scaled) and pan of every voice playing this buffer (a positional loop) */
void sfx_pcm_level(sfx *s, const unsigned char *pcm, float volume, float pan);
/* Update an ambient loop's DOS volume (0..100), pan, and playback rate. */
void sfx_update_objloop(sfx *s, const unsigned char *pcm, int level, float pan, int rate);
/* Music: called from the audio thread to add `frames` stereo float frames into out. */
typedef void (*sfx_music_fn)(void *user, float *out, int frames);
void sfx_set_music(sfx *s, sfx_music_fn fn, void *user);
int  sfx_rate(const sfx *s);
void sfx_lock(sfx *s);
void sfx_unlock(sfx *s);
/* Decode a record to 8-bit unsigned samples (for tests). Returns sample count, or -1. */
int  sfx_decode(prj_archive *a, int index, unsigned char **out);

/* TEST ONLY: with MW2_SFX_LOG set every play is printed (stderr) with this clock (seconds, set by the caller) */
extern double sfx_log_time;

#endif
