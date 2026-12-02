/*
 * CykOS sound for DoomGeneric.
 *
 *   Sound effects: the DMX digital samples (DS* lumps) are mixed on 16
 *   channels with volume and stereo separation, resampled to the output rate.
 *
 *   Music: MUS scores are played on an emulated OPL2 FM chip (Nuked OPL3),
 *   programmed from the GENMIDI instruments the way DOOM's DMX library
 *   drove AdLib / Sound Blaster cards.
 *
 *   Both are written to the kernel's PCM stream (HDA). Without one, sound
 *   effects fall back to the PC-speaker versions (DP* lumps) and music is off.
 */
/* SSE2 floating point for the per-sample mixing (the CykOS baseline). */
#pragma GCC target("sse2,fpmath=sse")

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
#include "opl3.h"
#include "tsf.h"
#include "m_argv.h"

#define SYS_GET_TICKS_MS        201
#define SYS_SOUND_STREAM_OPEN   234
#define SYS_SOUND_STREAM_WRITE  235
#define SYS_SOUND_STREAM_QUEUED 236
#define SYS_SOUND_STREAM_CLOSE  237
#define SYS_SOUND_SPEAKER       238

static int sys3(int n, int a, int b, int c) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static unsigned int ticks_ms(void) {
    return (unsigned int)sys3(SYS_GET_TICKS_MS, 0, 0, 0);
}

/* Required by i_sound.c when FEATURE_SOUND is set. */
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
void I_InitTimidityConfig(void) {}

/* ------------------------------------------------------------------------
 * Output stream
 * --------------------------------------------------------------------- */

#define TARGET_LATENCY_MS 100   /* audio kept queued ahead of playback */
#define MAX_LATENCY_MS    320   /* the kernel ring holds about 360 ms */
#define PUMP_CHUNK_MS     12    /* normal top-up per pump */
#define MIX_CHUNK 512
#define MUSIC_GAIN 2.0f        /* OPL output level in the mix (+6 dB) */

enum { OUT_NONE, OUT_STREAM, OUT_SPEAKER };
static int g_output = OUT_NONE;
static int g_rate = 44100;
static boolean g_sfx_ready, g_music_ready;

static int open_output(void) {
    if (g_output != OUT_NONE) return g_output;
    int rate = sys3(SYS_SOUND_STREAM_OPEN, snd_samplerate > 0 ? snd_samplerate : 44100, 0, 0);
    if (rate > 0) {
        g_rate = rate;
        g_output = OUT_STREAM;
        printf("I_InitSound: digital audio at %d Hz\n", rate);
    } else if (sys3(SYS_SOUND_SPEAKER, 0, 0, 0) == 0) {
        g_output = OUT_SPEAKER;
        printf("I_InitSound: no digital audio; using PC speaker sound effects\n");
    } else {
        printf("I_InitSound: no sound device\n");
    }
    return g_output;
}

/* ------------------------------------------------------------------------
 * Sound effects (digital)
 * --------------------------------------------------------------------- */

#define NUM_CHANNELS 16

typedef struct {
    const unsigned char* data; /* 8-bit unsigned samples */
    unsigned int length;
    unsigned int pos;          /* 16.16 fixed point */
    unsigned int step;
    int left, right;           /* 0-255 */
    sfxinfo_t* sfx;
    boolean active;
} sfx_channel_t;

static sfx_channel_t g_channels[NUM_CHANNELS];
static boolean g_use_prefix;

static void set_params(sfx_channel_t* c, int vol, int sep) {
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (sep < 0) sep = 0;
    if (sep > 254) sep = 254;
    c->left = ((254 - sep) * vol) / 127;
    c->right = (sep * vol) / 127;
    if (c->left > 255) c->left = 255;
    if (c->right > 255) c->right = 255;
}

static int sfx_lump(sfxinfo_t* sfx, const char* prefix) {
    char name[16];
    if (sfx->link) sfx = sfx->link;
    if (g_use_prefix) snprintf(name, sizeof(name), "%s%s", prefix, sfx->name);
    else snprintf(name, sizeof(name), "%s", sfx->name);
    return W_CheckNumForName(name);
}

static int GetSfxLumpNum(sfxinfo_t* sfx) {
    int lump = sfx_lump(sfx, g_output == OUT_SPEAKER ? "dp" : "ds");
    return lump < 0 ? W_GetNumForName("dspistol") : lump;
}

/* ------------------------------------------------------------------------
 * PC speaker sound effects (DP* lumps: 140 Hz sequences of tone indices)
 * --------------------------------------------------------------------- */

static const unsigned char* g_spk_data;
static unsigned int g_spk_length;
static unsigned int g_spk_start;
static int g_spk_channel = -1;
static int g_spk_last_freq = -1;

static void speaker_set(int freq) {
    if (freq == g_spk_last_freq) return;
    g_spk_last_freq = freq;
    sys3(SYS_SOUND_SPEAKER, freq, 0, 0);
}

static void speaker_update(void) {
    if (!g_spk_data) return;
    unsigned int index = (ticks_ms() - g_spk_start) * 140u / 1000u;
    if (index >= g_spk_length) {
        g_spk_data = NULL;
        g_spk_channel = -1;
        speaker_set(0);
        return;
    }
    unsigned int value = g_spk_data[index];
    /* DMX tone index -> frequency: quarter-tone steps from about 175 Hz. */
    speaker_set(value ? (int)(175.0 * pow(2.0, (value - 1) / 24.0)) : 0);
}

/* ------------------------------------------------------------------------
 * Music: MUS scores played on an emulated OPL2 FM chip
 *
 * DOOM's music was written for the DMX sound library driving an AdLib /
 * Sound Blaster OPL chip. The chip is emulated by Nuked OPL3
 * (third_party/nuked-opl3, LGPL-2.1+). The way notes, volumes, pitch bends
 * and voices are mapped onto chip registers is ported from Chocolate Doom's
 * i_oplmusic.c (Copyright (C) 1993-1996 Id Software, Inc.,
 * Copyright (C) 2005-2014 Simon Howard; GPL-2.0+), which reproduces DMX
 * (Doom 1.9 behaviour, OPL2 mode, 9 voices).
 * --------------------------------------------------------------------- */

#define OPL_NUM_VOICES      9
#define OPL_NUM_OPERATORS   21
#define OPL_REG_WAVEFORM_ENABLE 0x01
#define OPL_REG_TIMER_CTRL  0x04
#define OPL_REGS_TREMOLO    0x20
#define OPL_REGS_LEVEL      0x40
#define OPL_REGS_ATTACK     0x60
#define OPL_REGS_SUSTAIN    0x80
#define OPL_REGS_WAVEFORM   0xE0
#define OPL_REGS_FREQ_1     0xA0
#define OPL_REGS_FREQ_2     0xB0
#define OPL_REGS_FEEDBACK   0xC0

#define GENMIDI_NUM_INSTRS     128
#define GENMIDI_FLAG_FIXED     0x0001
#define GENMIDI_FLAG_2VOICE    0x0004
#define MIDI_CHANNELS          16
#define MIDI_PERCUSSION_CHAN   9
#define MUS_PERCUSSION_CHAN    15
#define MUS_TICKS_PER_SECOND   140

typedef struct {
    unsigned char tremolo, attack, sustain, waveform, scale, level;
} __attribute__((packed)) genmidi_op_t;

typedef struct {
    genmidi_op_t modulator;
    unsigned char feedback;
    genmidi_op_t carrier;
    unsigned char unused;
    short base_note_offset;
} __attribute__((packed)) genmidi_voice_t;

typedef struct {
    unsigned short flags;
    unsigned char fine_tuning;
    unsigned char fixed_note;
    genmidi_voice_t voices[2];
} __attribute__((packed)) genmidi_instr_t;

typedef struct {
    genmidi_instr_t* instrument;
    int volume;
    int volume_base;
    int pan;
    int bend;
} opl_channel_t;

typedef struct {
    int index, op1, op2;
    genmidi_instr_t* current_instr;
    unsigned int current_instr_voice;
    opl_channel_t* channel;
    unsigned int key, note, freq, note_volume;
    unsigned int car_volume, mod_volume, reg_pan, priority;
} opl_voice_t;

typedef struct {
    unsigned char* data;
    int length;
    int score_start, score_length;
} song_t;

static const int voice_operators[2][OPL_NUM_VOICES] = {
    { 0x00, 0x01, 0x02, 0x08, 0x09, 0x0a, 0x10, 0x11, 0x12 },
    { 0x03, 0x04, 0x05, 0x0b, 0x0c, 0x0d, 0x13, 0x14, 0x15 }
};

/* DMX's OPL frequency values for each note (in 1/32 semitone steps). */
static const unsigned short frequency_curve[] = {
    0x133, 0x133, 0x134, 0x134, 0x135, 0x136, 0x136, 0x137,
    0x137, 0x138, 0x138, 0x139, 0x139, 0x13a, 0x13b, 0x13b,
    0x13c, 0x13c, 0x13d, 0x13d, 0x13e, 0x13f, 0x13f, 0x140,
    0x140, 0x141, 0x142, 0x142, 0x143, 0x143, 0x144, 0x144,
    0x145, 0x146, 0x146, 0x147, 0x147, 0x148, 0x149, 0x149,
    0x14a, 0x14a, 0x14b, 0x14c, 0x14c, 0x14d, 0x14d, 0x14e,
    0x14f, 0x14f, 0x150, 0x150, 0x151, 0x152, 0x152, 0x153,
    0x153, 0x154, 0x155, 0x155, 0x156, 0x157, 0x157, 0x158,
    0x158, 0x159, 0x15a, 0x15a, 0x15b, 0x15b, 0x15c, 0x15d,
    0x15d, 0x15e, 0x15f, 0x15f, 0x160, 0x161, 0x161, 0x162,
    0x162, 0x163, 0x164, 0x164, 0x165, 0x166, 0x166, 0x167,
    0x168, 0x168, 0x169, 0x16a, 0x16a, 0x16b, 0x16c, 0x16c,
    0x16d, 0x16e, 0x16e, 0x16f, 0x170, 0x170, 0x171, 0x172,
    0x172, 0x173, 0x174, 0x174, 0x175, 0x176, 0x176, 0x177,
    0x178, 0x178, 0x179, 0x17a, 0x17a, 0x17b, 0x17c, 0x17c,
    0x17d, 0x17e, 0x17e, 0x17f, 0x180, 0x181, 0x181, 0x182,
    0x183, 0x183, 0x184, 0x185, 0x185, 0x186, 0x187, 0x188,
    0x188, 0x189, 0x18a, 0x18a, 0x18b, 0x18c, 0x18d, 0x18d,
    0x18e, 0x18f, 0x18f, 0x190, 0x191, 0x192, 0x192, 0x193,
    0x194, 0x194, 0x195, 0x196, 0x197, 0x197, 0x198, 0x199,
    0x19a, 0x19a, 0x19b, 0x19c, 0x19d, 0x19d, 0x19e, 0x19f,
    0x1a0, 0x1a0, 0x1a1, 0x1a2, 0x1a3, 0x1a3, 0x1a4, 0x1a5,
    0x1a6, 0x1a6, 0x1a7, 0x1a8, 0x1a9, 0x1a9, 0x1aa, 0x1ab,
    0x1ac, 0x1ad, 0x1ad, 0x1ae, 0x1af, 0x1b0, 0x1b0, 0x1b1,
    0x1b2, 0x1b3, 0x1b4, 0x1b4, 0x1b5, 0x1b6, 0x1b7, 0x1b8,
    0x1b8, 0x1b9, 0x1ba, 0x1bb, 0x1bc, 0x1bc, 0x1bd, 0x1be,
    0x1bf, 0x1c0, 0x1c0, 0x1c1, 0x1c2, 0x1c3, 0x1c4, 0x1c4,
    0x1c5, 0x1c6, 0x1c7, 0x1c8, 0x1c9, 0x1c9, 0x1ca, 0x1cb,
    0x1cc, 0x1cd, 0x1ce, 0x1ce, 0x1cf, 0x1d0, 0x1d1, 0x1d2,
    0x1d3, 0x1d3, 0x1d4, 0x1d5, 0x1d6, 0x1d7, 0x1d8, 0x1d8,
    0x1d9, 0x1da, 0x1db, 0x1dc, 0x1dd, 0x1de, 0x1de, 0x1df,
    0x1e0, 0x1e1, 0x1e2, 0x1e3, 0x1e4, 0x1e5, 0x1e5, 0x1e6,
    0x1e7, 0x1e8, 0x1e9, 0x1ea, 0x1eb, 0x1ec, 0x1ed, 0x1ed,
    0x1ee, 0x1ef, 0x1f0, 0x1f1, 0x1f2, 0x1f3, 0x1f4, 0x1f5,
    0x1f6, 0x1f6, 0x1f7, 0x1f8, 0x1f9, 0x1fa, 0x1fb, 0x1fc,
    0x1fd, 0x1fe, 0x1ff, 0x200, 0x201, 0x201, 0x202, 0x203,
    0x204, 0x205, 0x206, 0x207, 0x208, 0x209, 0x20a, 0x20b,
    0x20c, 0x20d, 0x20e, 0x20f, 0x210, 0x210, 0x211, 0x212,
    0x213, 0x214, 0x215, 0x216, 0x217, 0x218, 0x219, 0x21a,
    0x21b, 0x21c, 0x21d, 0x21e, 0x21f, 0x220, 0x221, 0x222,
    0x223, 0x224, 0x225, 0x226, 0x227, 0x228, 0x229, 0x22a,
    0x22b, 0x22c, 0x22d, 0x22e, 0x22f, 0x230, 0x231, 0x232,
    0x233, 0x234, 0x235, 0x236, 0x237, 0x238, 0x239, 0x23a,
    0x23b, 0x23c, 0x23d, 0x23e, 0x23f, 0x240, 0x241, 0x242,
    0x244, 0x245, 0x246, 0x247, 0x248, 0x249, 0x24a, 0x24b,
    0x24c, 0x24d, 0x24e, 0x24f, 0x250, 0x251, 0x252, 0x253,
    0x254, 0x256, 0x257, 0x258, 0x259, 0x25a, 0x25b, 0x25c,
    0x25d, 0x25e, 0x25f, 0x260, 0x262, 0x263, 0x264, 0x265,
    0x266, 0x267, 0x268, 0x269, 0x26a, 0x26c, 0x26d, 0x26e,
    0x26f, 0x270, 0x271, 0x272, 0x273, 0x275, 0x276, 0x277,
    0x278, 0x279, 0x27a, 0x27b, 0x27d, 0x27e, 0x27f, 0x280,
    0x281, 0x282, 0x284, 0x285, 0x286, 0x287, 0x288, 0x289,
    0x28b, 0x28c, 0x28d, 0x28e, 0x28f, 0x290, 0x292, 0x293,
    0x294, 0x295, 0x296, 0x298, 0x299, 0x29a, 0x29b, 0x29c,
    0x29e, 0x29f, 0x2a0, 0x2a1, 0x2a2, 0x2a4, 0x2a5, 0x2a6,
    0x2a7, 0x2a9, 0x2aa, 0x2ab, 0x2ac, 0x2ae, 0x2af, 0x2b0,
    0x2b1, 0x2b2, 0x2b4, 0x2b5, 0x2b6, 0x2b7, 0x2b9, 0x2ba,
    0x2bb, 0x2bd, 0x2be, 0x2bf, 0x2c0, 0x2c2, 0x2c3, 0x2c4,
    0x2c5, 0x2c7, 0x2c8, 0x2c9, 0x2cb, 0x2cc, 0x2cd, 0x2ce,
    0x2d0, 0x2d1, 0x2d2, 0x2d4, 0x2d5, 0x2d6, 0x2d8, 0x2d9,
    0x2da, 0x2dc, 0x2dd, 0x2de, 0x2e0, 0x2e1, 0x2e2, 0x2e4,
    0x2e5, 0x2e6, 0x2e8, 0x2e9, 0x2ea, 0x2ec, 0x2ed, 0x2ee,
    0x2f0, 0x2f1, 0x2f2, 0x2f4, 0x2f5, 0x2f6, 0x2f8, 0x2f9,
    0x2fb, 0x2fc, 0x2fd, 0x2ff, 0x300, 0x302, 0x303, 0x304,
    0x306, 0x307, 0x309, 0x30a, 0x30b, 0x30d, 0x30e, 0x310,
    0x311, 0x312, 0x314, 0x315, 0x317, 0x318, 0x31a, 0x31b,
    0x31c, 0x31e, 0x31f, 0x321, 0x322, 0x324, 0x325, 0x327,
    0x328, 0x329, 0x32b, 0x32c, 0x32e, 0x32f, 0x331, 0x332,
    0x334, 0x335, 0x337, 0x338, 0x33a, 0x33b, 0x33d, 0x33e,
    0x340, 0x341, 0x343, 0x344, 0x346, 0x347, 0x349, 0x34a,
    0x34c, 0x34d, 0x34f, 0x350, 0x352, 0x353, 0x355, 0x357,
    0x358, 0x35a, 0x35b, 0x35d, 0x35e, 0x360, 0x361, 0x363,
    0x365, 0x366, 0x368, 0x369, 0x36b, 0x36c, 0x36e, 0x370,
    0x371, 0x373, 0x374, 0x376, 0x378, 0x379, 0x37b, 0x37c,
    0x37e, 0x380, 0x381, 0x383, 0x384, 0x386, 0x388, 0x389,
    0x38b, 0x38d, 0x38e, 0x390, 0x392, 0x393, 0x395, 0x397,
    0x398, 0x39a, 0x39c, 0x39d, 0x39f, 0x3a1, 0x3a2, 0x3a4,
    0x3a6, 0x3a7, 0x3a9, 0x3ab, 0x3ac, 0x3ae, 0x3b0, 0x3b1,
    0x3b3, 0x3b5, 0x3b7, 0x3b8, 0x3ba, 0x3bc, 0x3bd, 0x3bf,
    0x3c1, 0x3c3, 0x3c4, 0x3c6, 0x3c8, 0x3ca, 0x3cb, 0x3cd,
    0x3cf, 0x3d1, 0x3d2, 0x3d4, 0x3d6, 0x3d8, 0x3da, 0x3db,
    0x3dd, 0x3df, 0x3e1, 0x3e3, 0x3e4, 0x3e6, 0x3e8, 0x3ea,
    0x3ec, 0x3ed, 0x3ef, 0x3f1, 0x3f3, 0x3f5, 0x3f6, 0x3f8,
    0x3fa, 0x3fc, 0x3fe, 0x36c
};

/* Mapping from MIDI volume level to OPL level value. */
static const unsigned int volume_mapping_table[] = {
    0, 1, 3, 5, 6, 8, 10, 11,
    13, 14, 16, 17, 19, 20, 22, 23,
    25, 26, 27, 29, 30, 32, 33, 34,
    36, 37, 39, 41, 43, 45, 47, 49,
    50, 52, 54, 55, 57, 59, 60, 61,
    63, 64, 66, 67, 68, 69, 71, 72,
    73, 74, 75, 76, 77, 79, 80, 81,
    82, 83, 84, 84, 85, 86, 87, 88,
    89, 90, 91, 92, 92, 93, 94, 95,
    96, 96, 97, 98, 99, 99, 100, 101,
    101, 102, 103, 103, 104, 105, 105, 106,
    107, 107, 108, 109, 109, 110, 110, 111,
    112, 112, 113, 113, 114, 114, 115, 115,
    116, 117, 117, 118, 118, 119, 119, 120,
    120, 121, 121, 122, 122, 123, 123, 123,
    124, 124, 125, 125, 126, 126, 127, 127
};

/* MUS controller number -> MIDI controller (as mus2mid converts them). */
static const unsigned char mus_controller_map[] = {
    0x00, 0x20, 0x01, 0x07, 0x0A, 0x0B, 0x5B, 0x5D,
    0x40, 0x43, 0x78, 0x7B, 0x7E, 0x7F, 0x79
};

static opl3_chip* g_opl;   /* allocated on first use: static apps have a 576 KB limit */
static genmidi_instr_t* main_instrs;
static genmidi_instr_t* percussion_instrs;
static opl_voice_t voices[OPL_NUM_VOICES];
static opl_voice_t* voice_free_list[OPL_NUM_VOICES];
static opl_voice_t* voice_alloced_list[OPL_NUM_VOICES];
static int voice_free_num, voice_alloced_num;
static opl_channel_t channels[MIDI_CHANNELS];
static int current_music_volume = 127;
static int start_music_volume;

static song_t* g_song;
static int g_song_pos;
static boolean g_playing, g_paused, g_looping;
static int g_channel_map[MIDI_CHANNELS];          /* MUS channel -> MIDI channel */
static unsigned char g_channel_velocity[MIDI_CHANNELS];
static double g_samples_per_tick, g_tick_counter;
static unsigned int g_delay_ticks;
static unsigned int g_idle_frames;                  /* chip silent and unused */

static void OPL_WriteRegister(int reg, int value) {
    OPL3_WriteReg(g_opl, (uint16_t)reg, (uint8_t)value);
}

static void OPL_InitRegisters(void) {
    int r;
    for (r = OPL_REGS_LEVEL; r <= OPL_REGS_LEVEL + OPL_NUM_OPERATORS; ++r)
        OPL_WriteRegister(r, 0x3f);
    for (r = OPL_REGS_ATTACK; r <= OPL_REGS_WAVEFORM + OPL_NUM_OPERATORS; ++r)
        OPL_WriteRegister(r, 0x00);
    for (r = 1; r < OPL_REGS_LEVEL; ++r)
        OPL_WriteRegister(r, 0x00);
    OPL_WriteRegister(OPL_REG_TIMER_CTRL, 0x60);
    OPL_WriteRegister(OPL_REG_TIMER_CTRL, 0x80);
    OPL_WriteRegister(OPL_REG_WAVEFORM_ENABLE, 0x20);
}

static opl_voice_t* GetFreeVoice(void) {
    if (voice_free_num == 0) return NULL;
    opl_voice_t* result = voice_free_list[0];
    voice_free_num--;
    for (int i = 0; i < voice_free_num; i++) voice_free_list[i] = voice_free_list[i + 1];
    voice_alloced_list[voice_alloced_num++] = result;
    return result;
}

static void VoiceKeyOff(opl_voice_t* voice) {
    OPL_WriteRegister(OPL_REGS_FREQ_2 + voice->index, voice->freq >> 8);
}

static void ReleaseVoice(int index) {
    if (index >= voice_alloced_num) {
        voice_alloced_num = 0;
        voice_free_num = 0;
        return;
    }
    opl_voice_t* voice = voice_alloced_list[index];
    VoiceKeyOff(voice);
    voice->channel = NULL;
    voice->note = 0;
    voice_alloced_num--;
    for (int i = index; i < voice_alloced_num; i++) voice_alloced_list[i] = voice_alloced_list[i + 1];
    voice_free_list[voice_free_num++] = voice;
}

static void LoadOperatorData(int op, genmidi_op_t* data, boolean max_level, unsigned int* volume) {
    int level = data->scale;
    if (max_level) level |= 0x3f;
    else level |= data->level;
    *volume = (unsigned int)level;
    OPL_WriteRegister(OPL_REGS_LEVEL + op, level);
    OPL_WriteRegister(OPL_REGS_TREMOLO + op, data->tremolo);
    OPL_WriteRegister(OPL_REGS_ATTACK + op, data->attack);
    OPL_WriteRegister(OPL_REGS_SUSTAIN + op, data->sustain);
    OPL_WriteRegister(OPL_REGS_WAVEFORM + op, data->waveform);
}

static void SetVoiceInstrument(opl_voice_t* voice, genmidi_instr_t* instr, unsigned int instr_voice) {
    if (voice->current_instr == instr && voice->current_instr_voice == instr_voice) return;
    voice->current_instr = instr;
    voice->current_instr_voice = instr_voice;
    genmidi_voice_t* data = &instr->voices[instr_voice];
    unsigned int modulating = (data->feedback & 0x01) == 0;
    LoadOperatorData(voice->op2, &data->carrier, true, &voice->car_volume);
    LoadOperatorData(voice->op1, &data->modulator, !modulating, &voice->mod_volume);
    OPL_WriteRegister(OPL_REGS_FEEDBACK + voice->index, data->feedback | voice->reg_pan);
    voice->priority = 0x0f - (data->carrier.attack >> 4) + 0x0f - (data->carrier.sustain & 0x0f);
}

static void SetVoiceVolume(opl_voice_t* voice, unsigned int volume) {
    voice->note_volume = volume;
    genmidi_voice_t* opl_voice = &voice->current_instr->voices[voice->current_instr_voice];
    unsigned int midi_volume = 2 * (volume_mapping_table[voice->channel->volume] + 1);
    unsigned int full_volume = (volume_mapping_table[voice->note_volume] * midi_volume) >> 9;
    unsigned int car_volume = 0x3f - full_volume;
    if (car_volume != (voice->car_volume & 0x3f)) {
        voice->car_volume = car_volume | (voice->car_volume & 0xc0);
        OPL_WriteRegister(OPL_REGS_LEVEL + voice->op2, voice->car_volume);
        if ((opl_voice->feedback & 0x01) != 0 && opl_voice->modulator.level != 0x3f) {
            unsigned int mod_volume = opl_voice->modulator.level;
            if (mod_volume < car_volume) mod_volume = car_volume;
            mod_volume |= voice->mod_volume & 0xc0;
            if (mod_volume != voice->mod_volume) {
                voice->mod_volume = mod_volume;
                OPL_WriteRegister(OPL_REGS_LEVEL + voice->op1,
                                  mod_volume | (opl_voice->modulator.scale & 0xc0));
            }
        }
    }
}

static void InitVoices(void) {
    voice_free_num = OPL_NUM_VOICES;
    voice_alloced_num = 0;
    for (int i = 0; i < OPL_NUM_VOICES; ++i) {
        memset(&voices[i], 0, sizeof(voices[i]));
        voices[i].index = i;
        voices[i].op1 = voice_operators[0][i];
        voices[i].op2 = voice_operators[1][i];
        voice_free_list[i] = &voices[i];
    }
}

static void SetChannelVolume(opl_channel_t* channel, unsigned int volume, boolean clip_start) {
    channel->volume_base = (int)volume;
    if ((int)volume > current_music_volume) volume = (unsigned int)current_music_volume;
    if (clip_start && (int)volume > start_music_volume) volume = (unsigned int)start_music_volume;
    channel->volume = (int)volume;
    for (int i = 0; i < OPL_NUM_VOICES; ++i)
        if (voices[i].channel == channel) SetVoiceVolume(&voices[i], voices[i].note_volume);
}

static void InitChannel(opl_channel_t* channel) {
    channel->instrument = &main_instrs[0];
    channel->volume = current_music_volume;
    channel->volume_base = 100;
    if (channel->volume > channel->volume_base) channel->volume = channel->volume_base;
    channel->pan = 0x30;
    channel->bend = 0;
}

/* MIDI channel number (as mus2mid would produce) -> DMX channel state. DMX
 * works on MUS channel numbers, so 9 and 15 swap back. */
static opl_channel_t* ChannelFor(int midi_channel) {
    if (midi_channel == 9) midi_channel = 15;
    else if (midi_channel == 15) midi_channel = 9;
    return &channels[midi_channel];
}

static void KeyOffEvent(int midi_channel, unsigned int key) {
    opl_channel_t* channel = ChannelFor(midi_channel);
    for (int i = 0; i < voice_alloced_num; i++) {
        if (voice_alloced_list[i]->channel == channel && voice_alloced_list[i]->key == key) {
            ReleaseVoice(i);
            i--;
        }
    }
}

static void ReplaceExistingVoice(void) {
    int result = 0;
    for (int i = 0; i < voice_alloced_num; i++) {
        if (voice_alloced_list[i]->current_instr_voice != 0 ||
            voice_alloced_list[i]->channel >= voice_alloced_list[result]->channel)
            result = i;
    }
    ReleaseVoice(result);
}

static unsigned int FrequencyForVoice(opl_voice_t* voice) {
    genmidi_voice_t* gm_voice = &voice->current_instr->voices[voice->current_instr_voice];
    int note = (int)voice->note;
    if ((voice->current_instr->flags & GENMIDI_FLAG_FIXED) == 0) note += gm_voice->base_note_offset;
    while (note < 0) note += 12;
    while (note > 95) note -= 12;
    int freq_index = 64 + 32 * note + voice->channel->bend;
    if (voice->current_instr_voice != 0) freq_index += (voice->current_instr->fine_tuning / 2) - 64;
    if (freq_index < 0) freq_index = 0;
    if (freq_index < 284) return frequency_curve[freq_index];
    unsigned int sub_index = (unsigned int)(freq_index - 284) % (12 * 32);
    unsigned int octave = (unsigned int)(freq_index - 284) / (12 * 32);
    if (octave >= 7) octave = 7;
    return frequency_curve[sub_index + 284] | (octave << 10);
}

static void UpdateVoiceFrequency(opl_voice_t* voice) {
    unsigned int freq = FrequencyForVoice(voice);
    if (voice->freq != freq) {
        OPL_WriteRegister(OPL_REGS_FREQ_1 + voice->index, freq & 0xff);
        OPL_WriteRegister(OPL_REGS_FREQ_2 + voice->index, (freq >> 8) | 0x20);
        voice->freq = freq;
    }
}

static void VoiceKeyOn(opl_channel_t* channel, genmidi_instr_t* instrument, unsigned int instrument_voice,
                       unsigned int note, unsigned int key, unsigned int volume) {
    opl_voice_t* voice = GetFreeVoice();
    if (voice == NULL) return;
    voice->channel = channel;
    voice->key = key;
    voice->note = (instrument->flags & GENMIDI_FLAG_FIXED) != 0 ? instrument->fixed_note : note;
    voice->reg_pan = (unsigned int)channel->pan;
    SetVoiceInstrument(voice, instrument, instrument_voice);
    SetVoiceVolume(voice, volume);
    voice->freq = 0;
    UpdateVoiceFrequency(voice);
}

static void KeyOnEvent(int midi_channel, unsigned int key, unsigned int volume) {
    if (volume == 0) {
        KeyOffEvent(midi_channel, key);
        return;
    }
    opl_channel_t* channel = ChannelFor(midi_channel);
    unsigned int note = key;
    genmidi_instr_t* instrument;
    if (midi_channel == MIDI_PERCUSSION_CHAN) {
        if (key < 35 || key > 81) return;
        instrument = &percussion_instrs[key - 35];
        note = 60;
    } else {
        instrument = channel->instrument;
    }
    boolean double_voice = (instrument->flags & GENMIDI_FLAG_2VOICE) != 0;
    if (voice_free_num == 0) ReplaceExistingVoice();
    VoiceKeyOn(channel, instrument, 0, note, key, volume);
    if (double_voice) VoiceKeyOn(channel, instrument, 1, note, key, volume);
}

static void AllNotesOff(opl_channel_t* channel) {
    for (int i = 0; i < voice_alloced_num; i++) {
        if (voice_alloced_list[i]->channel == channel) {
            ReleaseVoice(i);
            i--;
        }
    }
}

static void ControllerEvent(int midi_channel, unsigned int controller, unsigned int param) {
    opl_channel_t* channel = ChannelFor(midi_channel);
    switch (controller) {
        case 0x07: SetChannelVolume(channel, param, true); break;  /* volume */
        case 0x0A: break;           /* pan: stereo is only used in OPL3 mode */
        case 0x7B: AllNotesOff(channel); break;                     /* all notes off */
        default: break;
    }
}

static void PitchBendEvent(int midi_channel, unsigned int msb) {
    opl_channel_t* channel = ChannelFor(midi_channel);
    opl_voice_t* updated[OPL_NUM_VOICES];
    opl_voice_t* not_updated[OPL_NUM_VOICES];
    int updated_num = 0, not_updated_num = 0;
    channel->bend = (int)msb - 64;
    for (int i = 0; i < voice_alloced_num; ++i) {
        if (voice_alloced_list[i]->channel == channel) {
            UpdateVoiceFrequency(voice_alloced_list[i]);
            updated[updated_num++] = voice_alloced_list[i];
        } else {
            not_updated[not_updated_num++] = voice_alloced_list[i];
        }
    }
    for (int i = 0; i < not_updated_num; i++) voice_alloced_list[i] = not_updated[i];
    for (int i = 0; i < updated_num; i++) voice_alloced_list[i + not_updated_num] = updated[i];
}

/* ------------------------------------------------------------------------
 * General MIDI backend (TinySoundFont, see cykos_gm.c)
 * --------------------------------------------------------------------- */

#define SOUNDFONT_PATH "/USR/SHARE/SOUNDFONTS/GENERALUSER-GS.SF2"
#define GM_GAIN_DB     0.0f

tsf* CYKOS_LoadSoundFont(const char* path);

static boolean g_gm;          /* music goes to the SoundFont synth, not the OPL chip */
static tsf* g_tsf;

static void gm_reset_channels(void) {
    for (int ch = 0; ch < MIDI_CHANNELS; ch++) {
        tsf_channel_midi_control(g_tsf, ch, 121, 0);         /* reset controllers */
        tsf_channel_set_presetnumber(g_tsf, ch, 0, ch == MIDI_PERCUSSION_CHAN);
        tsf_channel_set_pitchrange(g_tsf, ch, 2.0f);
    }
}

static void gm_apply_volume(void) {
    tsf_set_volume(g_tsf, current_music_volume / 127.0f);
}

/* Events from the MUS reader, using mus2mid's MIDI channel numbers. */
static void ev_note_on(int ch, unsigned int key, unsigned int velocity) {
    if (!g_gm) { KeyOnEvent(ch, key, velocity); return; }
    if (velocity == 0) tsf_channel_note_off(g_tsf, ch, (int)key);
    else tsf_channel_note_on(g_tsf, ch, (int)key, velocity / 127.0f);
}

static void ev_note_off(int ch, unsigned int key) {
    if (!g_gm) { KeyOffEvent(ch, key); return; }
    tsf_channel_note_off(g_tsf, ch, (int)key);
}

static void ev_bend(int ch, unsigned int mus_value) {
    /* MUS 0-255 (128 = centre) -> 14-bit MIDI pitch wheel, as mus2mid does */
    if (!g_gm) { PitchBendEvent(ch, mus_value >> 1); return; }
    tsf_channel_set_pitchwheel(g_tsf, ch, (int)(mus_value * 64u));
}

static void ev_controller(int ch, unsigned int controller, unsigned int value) {
    if (!g_gm) { ControllerEvent(ch, controller, value); return; }
    tsf_channel_midi_control(g_tsf, ch, (int)controller, (int)value);
}

static void ev_program(int ch, unsigned int program) {
    if (!g_gm) { ChannelFor(ch)->instrument = &main_instrs[program & 127]; return; }
    tsf_channel_set_presetnumber(g_tsf, ch, (int)(program & 127), ch == MIDI_PERCUSSION_CHAN);
}

static void ev_all_notes_off(void) {
    if (!g_gm) {
        for (int i = 0; i < MIDI_CHANNELS; ++i) AllNotesOff(&channels[i]);
        return;
    }
    tsf_note_off_all(g_tsf);
}

static void ev_reset_channels(void) {
    if (!g_gm) {
        for (int i = 0; i < MIDI_CHANNELS; ++i) InitChannel(&channels[i]);
        return;
    }
    gm_reset_channels();
}

/* mus2mid's MIDI channel allocation: channels in order of first use,
 * skipping the MIDI percussion channel. */
static int MidiChannelFor(int mus_channel) {
    if (mus_channel == MUS_PERCUSSION_CHAN) return MIDI_PERCUSSION_CHAN;
    if (g_channel_map[mus_channel] == -1) {
        int max = -1;
        for (int i = 0; i < MIDI_CHANNELS; ++i)
            if (g_channel_map[i] > max) max = g_channel_map[i];
        int result = max + 1;
        if (result == MIDI_PERCUSSION_CHAN) ++result;
        g_channel_map[mus_channel] = result;
        ev_controller(result, 0x7B, 0);   /* all notes off on first use */
    }
    return g_channel_map[mus_channel];
}

static void RestartSong(void) {
    start_music_volume = current_music_volume;
    g_song_pos = g_song->score_start;
    ev_reset_channels();
}

/* Runs MUS events up to the next delay. Returns false at the end of a
 * non-looping score. */
static boolean mus_step(void) {
    song_t* s = g_song;
    const unsigned char* d = s->data;
    int end = s->score_start + s->score_length;
    if (end > s->length) end = s->length;
    for (;;) {
        if (g_song_pos + 1 > end) goto score_end;
        int descriptor = d[g_song_pos++];
        int channel = MidiChannelFor(descriptor & 0x0F);
        switch (descriptor & 0x70) {
            case 0x00: /* release key */
                if (g_song_pos >= end) goto score_end;
                ev_note_off(channel, d[g_song_pos++] & 0x7F);
                break;
            case 0x10: { /* press key */
                if (g_song_pos >= end) goto score_end;
                int key = d[g_song_pos++];
                if (key & 0x80) {
                    if (g_song_pos >= end) goto score_end;
                    g_channel_velocity[channel] = d[g_song_pos++] & 0x7F;
                }
                ev_note_on(channel, (unsigned int)(key & 0x7F), g_channel_velocity[channel]);
                break;
            }
            case 0x20: /* pitch wheel: MUS 0-255, MIDI MSB = value * 64 >> 7 */
                if (g_song_pos >= end) goto score_end;
                ev_bend(channel, (unsigned int)d[g_song_pos++]);
                break;
            case 0x30: { /* system event */
                if (g_song_pos >= end) goto score_end;
                int number = d[g_song_pos++];
                if (number >= 10 && number <= 14) ev_controller(channel, mus_controller_map[number], 0);
                break;
            }
            case 0x40: { /* change controller */
                if (g_song_pos + 1 >= end) goto score_end;
                int number = d[g_song_pos++];
                int value = d[g_song_pos++];
                if (value > 127) value = 127;
                if (number == 0) ev_program(channel, (unsigned int)value);
                else if (number >= 1 && number <= 9)
                    ev_controller(channel, mus_controller_map[number], (unsigned int)value);
                break;
            }
            case 0x60: /* score end */
                goto score_end;
            default:
                break;
        }
        if (descriptor & 0x80) {
            unsigned int delay = 0;
            int b;
            do {
                if (g_song_pos >= end) goto score_end;
                b = d[g_song_pos++];
                delay = delay * 128u + (unsigned int)(b & 0x7F);
            } while (b & 0x80);
            if (delay) {
                g_delay_ticks = delay;
                return true;
            }
        }
    }
score_end:
    if (g_looping) {
        RestartSong();
        g_delay_ticks = 1;
        return true;
    }
    ev_all_notes_off();
    g_playing = false;
    return false;
}

/* Adds music to an interleaved float stereo buffer. */
static void gm_render(float* out, int frames) {
    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (g_playing && !g_paused) {
            while (g_tick_counter <= 0.0) {
                if (g_delay_ticks > 0) g_delay_ticks--;
                while (g_delay_ticks == 0 && g_playing) {
                    if (!mus_step()) break;
                }
                g_tick_counter += g_samples_per_tick;
                if (!g_playing) break;
            }
            if (g_playing && n > (int)g_tick_counter + 1) n = (int)g_tick_counter + 1;
        }
        if (n > MIX_CHUNK) n = MIX_CHUNK;
        if (!g_paused) tsf_render_float(g_tsf, out + 2 * done, n, 1);
        if (g_playing && !g_paused) g_tick_counter -= n;
        done += n;
    }
}

static void music_render(float* out, int frames) {
    if (g_gm) { gm_render(out, frames); return; }
    static int16_t chip_out[2 * MIX_CHUNK];
    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (g_playing && !g_paused) {
            /* Sequencer: 140 ticks per second. */
            while (g_tick_counter <= 0.0) {
                if (g_delay_ticks > 0) g_delay_ticks--;
                while (g_delay_ticks == 0 && g_playing) {
                    if (!mus_step()) break;
                }
                g_tick_counter += g_samples_per_tick;
                if (!g_playing) break;
            }
            if (g_playing && n > (int)g_tick_counter + 1) n = (int)g_tick_counter + 1;
        }
        if (n > MIX_CHUNK) n = MIX_CHUNK;
        /* Skip the chip while nothing has sounded for two seconds. */
        if (voice_alloced_num == 0 && g_idle_frames > (unsigned int)g_rate * 2u) {
            if (g_playing && !g_paused) g_tick_counter -= n;
            done += n;
            continue;
        }
        g_idle_frames = voice_alloced_num == 0 ? g_idle_frames + (unsigned int)n : 0;
        OPL3_GenerateStream(g_opl, chip_out, (uint32_t)n);
        float* o = out + 2 * done;
        for (int i = 0; i < 2 * n; i++) o[i] += chip_out[i] * (MUSIC_GAIN / 32768.0f);
        if (g_playing && !g_paused) g_tick_counter -= n;
        done += n;
    }
}

/* ------------------------------------------------------------------------
 * Mixing
 * --------------------------------------------------------------------- */

static void mix_and_write(int frames) {
    static float acc[2 * MIX_CHUNK];
    static short pcm[2 * MIX_CHUNK];
    while (frames > 0) {
        int n = frames > MIX_CHUNK ? MIX_CHUNK : frames;
        memset(acc, 0, sizeof(float) * 2 * (size_t)n);
        if (g_music_ready) music_render(acc, n);
        for (int c = 0; c < NUM_CHANNELS; c++) {
            sfx_channel_t* ch = &g_channels[c];
            if (!ch->active) continue;
            float lv = ch->left / 255.0f * (1.0f / 128.0f) * 0.85f;
            float rv = ch->right / 255.0f * (1.0f / 128.0f) * 0.85f;
            for (int i = 0; i < n; i++) {
                unsigned int idx = ch->pos >> 16;
                if (idx + 1 >= ch->length) { ch->active = false; break; }
                /* Linear interpolation between neighbouring samples. */
                int a = ch->data[idx] - 128, b = ch->data[idx + 1] - 128;
                float s = a + (b - a) * ((ch->pos & 0xFFFF) / 65536.0f);
                acc[2 * i] += s * lv;
                acc[2 * i + 1] += s * rv;
                ch->pos += ch->step;
            }
        }
        for (int i = 0; i < 2 * n; i++) {
            float v = acc[i] * 32767.0f;
            if (v > 32767.0f) v = 32767.0f;
            if (v < -32768.0f) v = -32768.0f;
            pcm[i] = (short)v;
        }
        int off = 0;
        while (off < n * 4) {
            int w = sys3(SYS_SOUND_STREAM_WRITE, (int)((char*)pcm + off), n * 4 - off, 0);
            if (w <= 0) return;      /* ring full: try again next update */
            off += w;
        }
        frames -= n;
    }
}

/* Tops up the output; called every tic and while the game sleeps. */
void CYKOS_SoundPump(void) {
    if (g_output == OUT_SPEAKER) {
        speaker_update();
        return;
    }
    if (g_output != OUT_STREAM) return;
    /* Queue enough to cover the longest recent gap between pumps (slow
     * screen wipes, level loads), decaying back to the normal latency. */
    static unsigned int last_pump, slow_ms;
    unsigned int now = ticks_ms();
    unsigned int interval = last_pump ? now - last_pump : 0;
    last_pump = now;
    if (interval > 1000) interval = 0;          /* a real pause, not slowness */
    if (interval > slow_ms) slow_ms = interval;
    else if (slow_ms > 0) slow_ms -= (slow_ms + 63) / 64;
    int latency = TARGET_LATENCY_MS;
    if ((int)slow_ms * 2 + 30 > latency) latency = (int)slow_ms * 2 + 30;
    if (latency > MAX_LATENCY_MS) latency = MAX_LATENCY_MS;

    int queued = sys3(SYS_SOUND_STREAM_QUEUED, 0, 0, 0);
    if (queued < 0) return;
    int target = g_rate * 4 / 1000 * latency;
    if (queued >= target) return;
    int frames = (target - queued) / 4;
    /* Spread the work: top up a little on every pump so no single game frame
     * pays for a large refill, unless the queue is running low. */
    if (queued > target / 2 && frames > g_rate * PUMP_CHUNK_MS / 1000)
        frames = g_rate * PUMP_CHUNK_MS / 1000;
    mix_and_write(frames);
}

/* ------------------------------------------------------------------------
 * Sound module
 * --------------------------------------------------------------------- */

static boolean I_CykOS_InitSound(boolean use_sfx_prefix) {
    g_use_prefix = use_sfx_prefix;
    memset(g_channels, 0, sizeof(g_channels));
    g_sfx_ready = open_output() != OUT_NONE;
    return g_sfx_ready;
}

static void I_CykOS_ShutdownSound(void) {
    g_sfx_ready = false;
    if (g_output == OUT_SPEAKER) speaker_set(0);
    if (!g_music_ready && g_output == OUT_STREAM) {
        sys3(SYS_SOUND_STREAM_CLOSE, 0, 0, 0);
        g_output = OUT_NONE;
    }
}

static void I_CykOS_UpdateSound(void) {
    CYKOS_SoundPump();
}

static void I_CykOS_UpdateSoundParams(int channel, int vol, int sep) {
    if (channel < 0 || channel >= NUM_CHANNELS) return;
    set_params(&g_channels[channel], vol, sep);
}

static int I_CykOS_StartSound(sfxinfo_t* sfx, int channel, int vol, int sep) {
    if (channel < 0 || channel >= NUM_CHANNELS) return -1;
    int lump = sfx->lumpnum;
    if (lump < 0) return -1;
    const unsigned char* data = W_CacheLumpNum(lump, PU_STATIC);
    unsigned int length = (unsigned int)W_LumpLength((unsigned int)lump);

    if (g_output == OUT_SPEAKER) {
        /* DP lump: u16 0, u16 count, count tone indices at 140 Hz. */
        if (length < 4) return -1;
        unsigned int count = data[2] | (data[3] << 8);
        if (count > length - 4) count = length - 4;
        g_spk_data = data + 4;
        g_spk_length = count;
        g_spk_start = ticks_ms();
        g_spk_channel = channel;
        speaker_update();
        return channel;
    }

    /* DMX digital sample: u16 format (3), u16 rate, u32 length, then the
     * samples with 16 bytes of padding at each end. */
    if (length < 8 || data[0] != 3 || data[1] != 0) return -1;
    unsigned int rate = data[2] | (data[3] << 8);
    unsigned int samples = data[4] | (data[5] << 8) | (data[6] << 16) | ((unsigned int)data[7] << 24);
    if (samples > length - 8) samples = length - 8;
    const unsigned char* pcm = data + 8;
    if (samples > 48) { pcm += 16; samples -= 32; }
    if (rate == 0) rate = 11025;

    sfx_channel_t* c = &g_channels[channel];
    c->data = pcm;
    c->length = samples;
    c->pos = 0;
    c->step = (unsigned int)(((unsigned long long)rate << 16) / (unsigned int)g_rate);
    c->sfx = sfx;
    set_params(c, vol, sep);
    c->active = true;
    return channel;
}

static void I_CykOS_StopSound(int channel) {
    if (channel < 0 || channel >= NUM_CHANNELS) return;
    g_channels[channel].active = false;
    if (g_output == OUT_SPEAKER && channel == g_spk_channel) {
        g_spk_data = NULL;
        g_spk_channel = -1;
        speaker_set(0);
    }
}

static boolean I_CykOS_SoundIsPlaying(int channel) {
    if (channel < 0 || channel >= NUM_CHANNELS) return false;
    if (g_output == OUT_SPEAKER) return channel == g_spk_channel && g_spk_data != NULL;
    return g_channels[channel].active;
}

static void I_CykOS_CacheSounds(sfxinfo_t* sounds, int num_sounds) {
    (void)sounds;
    (void)num_sounds;
}

static snddevice_t sound_devices[] = {
    SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER,
    SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32, SNDDEVICE_PCSPEAKER,
};

sound_module_t DG_sound_module = {
    sound_devices,
    sizeof(sound_devices) / sizeof(*sound_devices),
    I_CykOS_InitSound,
    I_CykOS_ShutdownSound,
    GetSfxLumpNum,
    I_CykOS_UpdateSound,
    I_CykOS_UpdateSoundParams,
    I_CykOS_StartSound,
    I_CykOS_StopSound,
    I_CykOS_SoundIsPlaying,
    I_CykOS_CacheSounds,
};

/* ------------------------------------------------------------------------
 * Music module
 * --------------------------------------------------------------------- */

/* General MIDI (SoundFont) for GM/sample-based devices, the OPL chip for
 * AdLib/Sound Blaster/PAS. "-gm" and "-opl" override the setting for one run. */
static boolean want_general_midi(void) {
    if (M_CheckParm("-opl")) return false;
    if (M_CheckParm("-gm")) return true;
    switch (snd_musicdevice) {
        case SNDDEVICE_ADLIB: case SNDDEVICE_SB: case SNDDEVICE_PAS: return false;
        default: return true;
    }
}

static boolean init_opl(void) {
    int lump = W_CheckNumForName("GENMIDI");
    if (lump < 0 || W_LumpLength((unsigned int)lump) < 8 + 175 * (int)sizeof(genmidi_instr_t))
        return false;
    unsigned char* data = W_CacheLumpNum(lump, PU_STATIC);
    main_instrs = (genmidi_instr_t*)(data + 8);   /* DMX does not check the header */
    percussion_instrs = main_instrs + GENMIDI_NUM_INSTRS;
    if (!g_opl) g_opl = malloc(sizeof(opl3_chip));
    if (!g_opl) return false;
    OPL3_Reset(g_opl, (uint32_t)g_rate);
    OPL_InitRegisters();
    InitVoices();
    for (int i = 0; i < MIDI_CHANNELS; ++i) InitChannel(&channels[i]);
    return true;
}

static boolean init_general_midi(void) {
    printf("I_InitMusic: loading %s...\n", SOUNDFONT_PATH);
    g_tsf = CYKOS_LoadSoundFont(SOUNDFONT_PATH);
    if (!g_tsf) {
        printf("I_InitMusic: cannot load the SoundFont\n");
        return false;
    }
    tsf_set_output(g_tsf, TSF_STEREO_INTERLEAVED, g_rate, GM_GAIN_DB);
    tsf_set_max_voices(g_tsf, 64);   /* allocate voices now, not while playing */
    gm_reset_channels();
    gm_apply_volume();
    return true;
}

static boolean I_CykOS_InitMusic(void) {
    if (open_output() != OUT_STREAM) return false;
    g_gm = want_general_midi() && init_general_midi();
    if (!g_gm && !init_opl()) return false;
    printf("I_InitMusic: %s music\n", g_gm ? "General MIDI (SoundFont)" : "OPL FM (Sound Blaster)");
    for (int i = 0; i < MIDI_CHANNELS; ++i) g_channel_velocity[i] = 127;
    g_samples_per_tick = (double)g_rate / MUS_TICKS_PER_SECOND;
    g_music_ready = true;
    return true;
}

static void I_CykOS_StopSong(void) {
    g_playing = false;
    if (g_music_ready) ev_all_notes_off();
}

static void I_CykOS_ShutdownMusic(void) {
    if (g_music_ready) I_CykOS_StopSong();
    g_music_ready = false;
}

static void I_CykOS_SetMusicVolume(int volume) {
    if (volume < 0) volume = 0;
    if (volume > 127) volume = 127;
    if (current_music_volume == volume) return;
    current_music_volume = volume;
    if (!g_music_ready) return;
    if (g_gm) {
        gm_apply_volume();
        return;
    }
    for (int i = 0; i < MIDI_CHANNELS; ++i) {
        if (i == 15) SetChannelVolume(&channels[i], (unsigned int)volume, false);
        else SetChannelVolume(&channels[i], (unsigned int)channels[i].volume_base, false);
    }
}

static void I_CykOS_PauseMusic(void) {
    if (!g_music_ready) return;
    g_paused = true;
    if (g_gm) return;
    /* Vanilla turns off all main instrument voices (not percussion). */
    for (int i = 0; i < OPL_NUM_VOICES; ++i)
        if (voices[i].channel != NULL && voices[i].current_instr < percussion_instrs)
            VoiceKeyOff(&voices[i]);
}

static void I_CykOS_ResumeMusic(void) {
    g_paused = false;
}

static void* I_CykOS_RegisterSong(void* data, int len) {
    const unsigned char* d = data;
    if (!g_music_ready || len < 16 || memcmp(d, "MUS\x1a", 4) != 0) return NULL;
    song_t* s = malloc(sizeof(song_t));
    if (!s) return NULL;
    s->data = malloc((size_t)len);
    if (!s->data) { free(s); return NULL; }
    memcpy(s->data, d, (size_t)len);
    s->length = len;
    s->score_length = d[4] | (d[5] << 8);
    s->score_start = d[6] | (d[7] << 8);
    if (s->score_start >= len) { free(s->data); free(s); return NULL; }
    return s;
}

static void I_CykOS_UnRegisterSong(void* handle) {
    song_t* s = handle;
    if (!s) return;
    if (s == g_song) {
        I_CykOS_StopSong();
        g_song = NULL;
    }
    free(s->data);
    free(s);
}

static void I_CykOS_PlaySong(void* handle, boolean looping) {
    if (!handle || !g_music_ready) return;
    g_song = handle;
    g_looping = looping;
    for (int i = 0; i < MIDI_CHANNELS; ++i) g_channel_map[i] = -1;
    RestartSong();
    g_delay_ticks = 0;
    g_tick_counter = 0;
    g_paused = false;
    g_playing = true;
}

static boolean I_CykOS_MusicIsPlaying(void) {
    return g_playing;
}

static snddevice_t music_devices[] = {
    SNDDEVICE_ADLIB, SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS,
    SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_GENMIDI, SNDDEVICE_AWE32,
};

music_module_t DG_music_module = {
    music_devices,
    sizeof(music_devices) / sizeof(*music_devices),
    I_CykOS_InitMusic,
    I_CykOS_ShutdownMusic,
    I_CykOS_SetMusicVolume,
    I_CykOS_PauseMusic,
    I_CykOS_ResumeMusic,
    I_CykOS_RegisterSong,
    I_CykOS_UnRegisterSong,
    I_CykOS_PlaySong,
    I_CykOS_StopSong,
    I_CykOS_MusicIsPlaying,
    NULL,
};
