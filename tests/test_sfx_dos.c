/* The DOS mixer receives arbitrary SDL request sizes. Drive it without a device. */
#include "../src/sfx.c"
#include <assert.h>

enum { HOST_BLOCK = DOS_BLOCK_FRAMES * DOS_OUTPUT_RATIO, FRAME_BYTES = 2 * sizeof(float) };

static void read_block(sfx *s, float out[HOST_BLOCK * 2])
{
    const int split = 333;
    mix(s, (Uint8 *)out, split * FRAME_BYTES);
    mix(s, (Uint8 *)(out + 2 * split), (HOST_BLOCK - split) * FRAME_BYTES);
}

int main(void)
{
    sfx s = {.rate = SFX_OUTPUT_HZ, .dos = 1};
#ifndef MW2_SDL2
    const SDL_AudioSpec format = {SDL_AUDIO_F32, 2, SFX_OUTPUT_HZ};
    s.dev = SDL_CreateAudioStream(&format, &format);
    assert(s.dev);
#endif
    unsigned char head[DOS_BLOCK_FRAMES], suffix[DOS_BLOCK_FRAMES + 3];
    memset(head, 192, sizeof head);
    memset(suffix, 160, sizeof suffix);
    s.cache[65] = (clip){head, sizeof head, 0};
    s.cache[80] = (clip){suffix, sizeof suffix, 0};
    float out[HOST_BLOCK * 2];
    const float head_pcm = 50.0f / 128.0f;
    const float suffix_pcm = 25.0f / 128.0f;

    assert(sfx_play_voice(&s, 65, 80));
    read_block(&s, out);
    assert(out[0] == 0.0f && sfx_voice_busy(&s));
    sfx_update(&s, 1);
    read_block(&s, out);
    assert(out[0] == 0.0f && sfx_voice_busy(&s));
    assert(s.v[0].index == 65 && s.v[0].pos >= s.v[0].c->len);
    sfx_update(&s, 2);
    assert(s.v[0].index == 80);
    read_block(&s, out);
    assert(out[0] == head_pcm && out[1] == head_pcm);
    assert(out[2 * HOST_BLOCK - 2] == (head_pcm + 3.0f * suffix_pcm) / 4.0f);

    sfx_pause(&s, 1);
    read_block(&s, out);
    assert(out[0] == 0.0f && sfx_voice_busy(&s));
    sfx_pause(&s, 0);
    read_block(&s, out);
    assert(out[0] == suffix_pcm && !sfx_voice_busy(&s));
    read_block(&s, out);
    assert(out[2 * DOS_OUTPUT_RATIO] == suffix_pcm && out[6 * DOS_OUTPUT_RATIO] == 0.0f);

    /* The signed 16-bit contributions add before clipping and dropping the low byte. */
    unsigned char overlap[] = {129, 127, 255, 0};
    s.cache[71] = (clip){overlap, sizeof overlap, 0};
    s.cache[72] = (clip){overlap, sizeof overlap, 0};
    sfx_play(&s, 71, 63, 0.0f);
    sfx_play(&s, 72, 63, 0.0f);
    assert(sfx_play_pcm(&s, overlap, sizeof overlap, 11025, 0.5f, 0) == 0);
    read_block(&s, out);
    read_block(&s, out);
    assert(out[0] == 1.0f / 128.0f && out[8] == -2.0f / 128.0f);
    assert(out[16] == 127.0f / 128.0f && out[24] == -1.0f);
    assert(dos_level_gain(200, 0.5f, 0) == 101.0f / 128.0f);
    assert(dos_level_gain(200, 1.0f, 0) == 1.0f);
    assert(dos_level_gain(30, 0.5f, 1) == 4.0f / 128.0f);

    unsigned char varying[2048];
    for (size_t i = 0; i < sizeof varying; i++) varying[i] = (unsigned char)(128 + i % 64);
    assert(sfx_play_pcm_objloop(&s, varying, sizeof varying, 11466, 1.0f) == 0);
    read_block(&s, out);
    assert((int)s.v[0].pos == 532);
    sfx_update_objloop(&s, varying, 100, 0.0f, 9922);
    read_block(&s, out);
    assert((int)s.v[0].pos == 993);
    sfx_update_objloop(&s, varying, 100, 0.0f, 11135);
    read_block(&s, out);
    assert((int)s.v[0].pos == 1505);
    sfx_stop_loops(&s);

    sfx_set_gains(&s, 1.0f, 0.0f);
    assert(sfx_play_voice(&s, 65, 80));
    assert(sfx_voice_busy(&s) && s.v[0].l == 0.0f);
    sfx_update(&s, 3);
    read_block(&s, out);
    sfx_set_gains(&s, 1.0f, 0.5f);
    sfx_update(&s, 4);
    read_block(&s, out);
    assert(out[0] == 0.0f && sfx_voice_busy(&s));
    read_block(&s, out);
    assert(out[0] == 12.0f / 128.0f && !sfx_voice_busy(&s));
    read_block(&s, out);

    s.cache[70] = (clip){head, sizeof head, 0};
    sfx_play_positional(&s, 70, 4369, 0.0f, 0.0f, 0, 100, 6, 11025);
    sfx_update(&s, 123);
    read_block(&s, out);
    assert(out[0] == 0.0f && sfx_playing(&s, 70));
    sfx_set_listener_yaw(&s, 90.0f);
    sfx_update(&s, 125);
    read_block(&s, out);
    assert(out[0] == 0.0f && !sfx_playing(&s, 70));
    read_block(&s, out);
    assert(out[0] == 50.0f / 128.0f && out[1] == 12.0f / 128.0f);

#ifndef MW2_SDL2
    SDL_DestroyAudioStream(s.dev);
#endif
    puts("test_sfx_dos: ok");
    return 0;
}
