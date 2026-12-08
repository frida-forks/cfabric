/* CoreAudio sound module for the CFabric Doom host.
 *
 * doomgeneric's DG_* interface has no audio: the engine's sound layer
 * (i_sound.c) expects a platform `sound_module_t`, which upstream provides in
 * i_sdlsound.c / i_allegrosound.c.  Neither is compiled here, so with
 * FEATURE_SOUND the engine needs `DG_sound_module` (and `DG_music_module`) as
 * data symbols.  This file supplies them:
 *
 *   - SFX: 8-bit unsigned mono DMX lumps, mixed on demand into an AudioQueue
 *     at 44.1 kHz stereo, with nearest/linear resampling and panning.
 *   - Music: a silent stub.  Doom's music is MUS/MIDI and would need a
 *     synthesiser; effects (shots, doors, monsters) are what you hear.
 *
 * The host registers &DG_sound_module / &DG_music_module with cf_add_symbol()
 * before linking, and binds W_* by address after linking.
 */
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "i_sound.h"
#include "z_zone.h"

/* Engine functions reached through the link symbol table. */
static int   (*e_GetNumForName)(const char *name);
static void *(*e_CacheLumpNum)(int lump, int tag);
static int   (*e_LumpLength)(int lump);

void doom_audio_bind(int (*getnum)(const char *),
                     void *(*cache)(int, int),
                     int (*len)(int)) {
    e_GetNumForName = getnum;
    e_CacheLumpNum  = cache;
    e_LumpLength    = len;
}

/* ------------------------------------------------------------------ */

#define MAX_CHANNELS 16
#define OUT_RATE     44100
#define QBUF_FRAMES  1024
#define NUM_QBUF     3

typedef struct {
    int active;
    const unsigned char *data;    /* 8-bit unsigned mono */
    int len;
    int rate;
    double pos;
    int vol, sep;
} mixchan_t;

static mixchan_t        g_ch[MAX_CHANNELS];
static pthread_mutex_t  g_mu = PTHREAD_MUTEX_INITIALIZER;
static AudioQueueRef    g_q;
static AudioQueueBufferRef g_bufs[NUM_QBUF];
static int              g_sound_started;
static int              g_use_prefix = 1;

/* Diagnostics: prove that real samples were mixed (see doom_audio_stats). */
static long long g_frames_mixed;
static long long g_nonzero_samples;
static int       g_peak;

void doom_audio_stats(long long *frames, long long *nonzero, int *peak) {
    pthread_mutex_lock(&g_mu);
    *frames  = g_frames_mixed;
    *nonzero = g_nonzero_samples;
    *peak    = g_peak;
    pthread_mutex_unlock(&g_mu);
}

static int16_t clamp16(int v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static void mix_into(int16_t *dst, int frames) {
    memset(dst, 0, (size_t)frames * 2u * sizeof(int16_t));
    pthread_mutex_lock(&g_mu);
    for (int c = 0; c < MAX_CHANNELS; c++) {
        mixchan_t *ch = &g_ch[c];
        if (!ch->active) continue;
        double step = (double)ch->rate / (double)OUT_RATE;
        double gain = (ch->vol > 127 ? 127.0 : (double)ch->vol) / 127.0;
        double lg = ch->sep > 128 ? (254 - ch->sep) / 126.0 : 1.0;
        double rg = ch->sep < 128 ? ch->sep / 128.0 : 1.0;

        for (int i = 0; i < frames; i++) {
            int idx = (int)ch->pos;
            if (idx >= ch->len) { ch->active = 0; break; }
            double f = ch->pos - (double)idx;
            double a = (double)ch->data[idx] - 128.0;
            double b = (idx + 1 < ch->len) ? (double)ch->data[idx + 1] - 128.0 : a;
            double s = a + (b - a) * f;
            int lv = (int)(s * gain * lg * 256.0);
            int rv = (int)(s * gain * rg * 256.0);
            dst[i * 2]     = clamp16(dst[i * 2] + lv);
            dst[i * 2 + 1] = clamp16(dst[i * 2 + 1] + rv);
            if (s > 0.5 || s < -0.5) g_nonzero_samples++;
            {
                int peak = (int)(s < 0 ? -s : s);
                if (peak > g_peak) g_peak = peak;
            }
            ch->pos += step;
        }
    }
    g_frames_mixed += frames;
    pthread_mutex_unlock(&g_mu);
}

static void audio_callback(void *ud, AudioQueueRef q, AudioQueueBufferRef b) {
    (void)ud;
    int frames = (int)(b->mAudioDataBytesCapacity / 4);
    mix_into((int16_t *)b->mAudioData, frames);
    b->mAudioDataByteSize = (UInt32)(frames * 4);
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

/* ------------------------------------------------------------------ */
/* sound_module_t                                                      */

static snddevice_t g_sfx_devices[] = { SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS,
                                       SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS };

static boolean SFX_Init(boolean use_sfx_prefix) {
    g_use_prefix = use_sfx_prefix ? 1 : 0;
    memset(g_ch, 0, sizeof(g_ch));

    AudioStreamBasicDescription fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.mSampleRate       = OUT_RATE;
    fmt.mFormatID         = kAudioFormatLinearPCM;
    fmt.mFormatFlags      = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    fmt.mBytesPerPacket   = 4;
    fmt.mFramesPerPacket  = 1;
    fmt.mBytesPerFrame    = 4;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel   = 16;

    OSStatus st = AudioQueueNewOutput(&fmt, audio_callback, NULL, NULL, NULL, 0, &g_q);
    if (st != noErr) {
        fprintf(stderr, "doom_audio: AudioQueueNewOutput failed (%d)\n", (int)st);
        return false;
    }

    for (int i = 0; i < NUM_QBUF; i++) {
        if (AudioQueueAllocateBuffer(g_q, QBUF_FRAMES * 4, &g_bufs[i]) != noErr)
            return false;
        memset(g_bufs[i]->mAudioData, 0, QBUF_FRAMES * 4);
        g_bufs[i]->mAudioDataByteSize = QBUF_FRAMES * 4;
        AudioQueueEnqueueBuffer(g_q, g_bufs[i], 0, NULL);
    }
    if (AudioQueueStart(g_q, NULL) != noErr) return false;
    g_sound_started = 1;
    fprintf(stderr, "doom_audio: CoreAudio %d Hz stereo, %d channels\n",
            OUT_RATE, MAX_CHANNELS);
    return true;
}

static void SFX_Shutdown(void) {
    if (!g_sound_started) return;
    AudioQueueStop(g_q, true);
    AudioQueueDispose(g_q, true);
    g_sound_started = 0;
}

static int SFX_GetSfxLumpNum(sfxinfo_t *sfx) {
    if (sfx->link) sfx = sfx->link;
    char name[16];
    if (g_use_prefix) snprintf(name, sizeof(name), "ds%s", sfx->name);
    else              snprintf(name, sizeof(name), "%s", sfx->name);
    if (!e_GetNumForName) return -1;
    return e_GetNumForName(name);
}

static void SFX_Update(void) { }   /* the callback retires finished channels */

static void SFX_UpdateSoundParams(int channel, int vol, int sep) {
    if (channel < 0 || channel >= MAX_CHANNELS) return;
    pthread_mutex_lock(&g_mu);
    g_ch[channel].vol = vol;
    g_ch[channel].sep = sep;
    pthread_mutex_unlock(&g_mu);
}

static int SFX_StartSound(sfxinfo_t *sfxinfo, int channel, int vol, int sep) {
    if (!g_sound_started || !e_CacheLumpNum || !e_LumpLength) return -1;
    if (channel < 0 || channel >= MAX_CHANNELS) return -1;
    if (sfxinfo->lumpnum < 0) return -1;

    unsigned char *lump = (unsigned char *)e_CacheLumpNum(sfxinfo->lumpnum, PU_STATIC);
    int lumplen = e_LumpLength(sfxinfo->lumpnum);
    if (!lump || lumplen < 8 || lump[0] != 0x03 || lump[1] != 0x00) return -1;

    int rate = (int)lump[2] | ((int)lump[3] << 8);
    unsigned int length = (unsigned)lump[4] | ((unsigned)lump[5] << 8) |
                          ((unsigned)lump[6] << 16) | ((unsigned)lump[7] << 24);
    if (length > (unsigned)lumplen - 8u || length <= 48u) return -1;

    /* DMX: skip 16 bytes after the header and the last 16 bytes; the SDL
     * backend additionally starts the samples 8 bytes in (verified there). */
    if (length < 32u) return -1;
    const unsigned char *samples = lump + 24;
    int nsamples = (int)(length - 32u);
    if (nsamples <= 0) return -1;
    if (rate <= 0 || rate > 192000) rate = 11025;

    pthread_mutex_lock(&g_mu);
    g_ch[channel].active = 1;
    g_ch[channel].data   = samples;
    g_ch[channel].len    = nsamples;
    g_ch[channel].rate   = rate;
    g_ch[channel].pos    = 0.0;
    g_ch[channel].vol    = vol;
    g_ch[channel].sep    = sep;
    pthread_mutex_unlock(&g_mu);
    return channel;
}

static void SFX_StopSound(int channel) {
    if (channel < 0 || channel >= MAX_CHANNELS) return;
    pthread_mutex_lock(&g_mu);
    g_ch[channel].active = 0;
    pthread_mutex_unlock(&g_mu);
}

static boolean SFX_SoundIsPlaying(int channel) {
    if (channel < 0 || channel >= MAX_CHANNELS) return false;
    pthread_mutex_lock(&g_mu);
    boolean playing = g_ch[channel].active;
    pthread_mutex_unlock(&g_mu);
    return playing;
}

static void SFX_CacheSounds(sfxinfo_t *sounds, int num_sounds) {
    (void)sounds; (void)num_sounds;   /* cached on demand in StartSound */
}

sound_module_t DG_sound_module = {
    g_sfx_devices,
    (int)(sizeof(g_sfx_devices) / sizeof(g_sfx_devices[0])),
    SFX_Init,
    SFX_Shutdown,
    SFX_GetSfxLumpNum,
    SFX_Update,
    SFX_UpdateSoundParams,
    SFX_StartSound,
    SFX_StopSound,
    SFX_SoundIsPlaying,
    SFX_CacheSounds,
};

/* ------------------------------------------------------------------ */
/* music_module_t: silent.  Doom's music is MUS/MIDI; synthesis is out of
 * scope for this host, but the engine requires the module to exist. */

static snddevice_t g_music_devices[] = { SNDDEVICE_SB, SNDDEVICE_GENMIDI };

static boolean Mus_Init(void) { return true; }
static void Mus_Shutdown(void) { }
static void Mus_SetVolume(int v) { (void)v; }
static void Mus_Pause(void) { }
static void Mus_Resume(void) { }
static void *Mus_RegisterSong(void *data, int len) { (void)data; (void)len; return (void *)1; }
static void Mus_UnRegisterSong(void *h) { (void)h; }
static void Mus_PlaySong(void *h, boolean looping) { (void)h; (void)looping; }
static void Mus_StopSong(void) { }
static boolean Mus_IsPlaying(void) { return false; }
static void Mus_Poll(void) { }

music_module_t DG_music_module = {
    g_music_devices,
    (int)(sizeof(g_music_devices) / sizeof(g_music_devices[0])),
    Mus_Init,
    Mus_Shutdown,
    Mus_SetVolume,
    Mus_Pause,
    Mus_Resume,
    Mus_RegisterSong,
    Mus_UnRegisterSong,
    Mus_PlaySong,
    Mus_StopSong,
    Mus_IsPlaying,
    Mus_Poll,
};

/* i_sdlsound.c normally defines these; m_config.c binds them. */
int   use_libsamplerate    = 0;
float libsamplerate_scale  = 0.65f;
