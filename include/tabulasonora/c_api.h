/* A C interface to the engine, for hosts that are not written in C++.
 *
 * The C++ API stays the primary one; this is a thin, handle-based layer over it for languages that
 * can only call through a C ABI (Rust, C#, Python, Swift). Everything it exposes is a forwarding of
 * something in the C++ headers, named the same way.
 *
 * Ownership is the same chain the C++ API describes in docs/articles/getting-started.md, "Holding
 * the engine": a ROM outlives its renderer, a renderer outlives its generators, and a generator
 * outlives the sequence driving it. Free them in the reverse order. Nothing here is thread-safe:
 * every handle built over one renderer must be used from one thread at a time, because the
 * renderer's wave cache is shared and mutated by rendering.
 *
 * Errors: a call that can fail returns NULL or a negative number, and `ts_last_error` then says
 * why. The message is per thread and stays valid until the next failing call on that thread. No
 * C++ exception ever crosses this boundary.
 */
#ifndef TABULASONORA_C_API_H
#define TABULASONORA_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The engine's fixed output rate. Every sample count and offset below is at this rate. */
#define TS_SAMPLE_RATE 32000

/* `ts_rom_open` verification levels, mirroring `ts::RomVerification`. */
#define TS_VERIFY_FULL 0  /* size, PE timestamp and the full SHA-256 */
#define TS_VERIFY_QUICK 1 /* size and PE timestamp */
#define TS_VERIFY_NONE 2

/* Tone maps, mirroring `ts::ToneMap`. */
#define TS_MAP_SC55 1
#define TS_MAP_SC88 2
#define TS_MAP_SC88PRO 3
#define TS_MAP_SC8820 4
#define TS_MAP_XG 0x77

/* `polyphony` value that grows the voice pool instead of stealing. Offline only: growing allocates. */
#define TS_UNLIMITED_POLYPHONY 0

typedef struct ts_rom ts_rom;
typedef struct ts_renderer ts_renderer;
typedef struct ts_generator ts_generator;
typedef struct ts_sequence ts_sequence;

/* The settings a generator is built with; a plain mirror of `ts::ToneGeneratorOptions`.
 * Always start from `ts_generator_options_default` so fields added later keep their defaults. */
typedef struct ts_generator_options {
    int polyphony;            /* default 64; TS_UNLIMITED_POLYPHONY grows the pool */
    int ports;                /* 1, 2 or 4; default 2 */
    int event_delay_blocks;   /* default 0; 4 matches the module's timing */
    int bypass_output_filter; /* default 1 */
    int map;                  /* a TS_MAP_ value; default TS_MAP_SC8820 */
    int drum_channel;         /* default 9 */
    int reverb;               /* default 1 */
    int chorus;               /* default 1 */
    int delay;                /* default 1 */
    int efx;                  /* default 1 */
    int extended_interpolation; /* default 1 */
    int flush_before_sysex;   /* default 0 */
    double output_gain;       /* default 1.0 */
} ts_generator_options;

/* The calling thread's last error message, or "" if there has been none. */
const char* ts_last_error(void);

/* ---- ROM ---------------------------------------------------------------------------------- */

/* Opens an SCCore.dll. `path` is UTF-8 on every platform. The file is read into memory once, so a
 * path the ANSI code page cannot spell still opens. Returns NULL on failure. */
ts_rom* ts_rom_open(const char* path, int verification);

/* Wraps an image the caller already holds. The bytes are copied, so the caller may free them. */
ts_rom* ts_rom_open_memory(const uint8_t* data, size_t length, int verification);

void ts_rom_free(ts_rom* rom);

/* The registry id of the build this file was identified as, e.g. "2019-10-30-x64". Owned by the
 * ROM. */
const char* ts_rom_build_id(const ts_rom* rom);

/* The registry's description of that build. Owned by the ROM. */
const char* ts_rom_build_description(const ts_rom* rom);

/* ---- Note renderer ------------------------------------------------------------------------ */

ts_renderer* ts_renderer_new(const ts_rom* rom);
void ts_renderer_free(ts_renderer* renderer);

/* ---- Tone generator ----------------------------------------------------------------------- */

ts_generator_options ts_generator_options_default(void);

/* `options` may be NULL for the defaults. */
ts_generator* ts_generator_new(ts_renderer* renderer, const ts_generator_options* options);
void ts_generator_free(ts_generator* generator);

/* Back to power-on state. */
void ts_generator_reset(ts_generator* generator);

/* A channel message, applied at the top of the next render. Returns 0, or -1 on failure. */
int ts_generator_send_channel(ts_generator* generator, int status, int data1, int data2);

/* A channel message placed `sample_offset` samples into the next render (1 ms resolution). */
int ts_generator_send_channel_at(ts_generator* generator, int sample_offset, int status, int data1,
                                 int data2);

/* A complete SysEx message, leading F0 and trailing F7 included. */
int ts_generator_send_sysex(ts_generator* generator, const uint8_t* bytes, size_t length);
int ts_generator_send_sysex_at(ts_generator* generator, int sample_offset, const uint8_t* bytes,
                               size_t length);

/* Renders `frames` samples into two planar buffers. Returns 0, or -1 on failure. */
int ts_generator_render(ts_generator* generator, float* left, float* right, size_t frames);

void ts_generator_set_output_gain(ts_generator* generator, double gain);

/* Voices currently sounding. */
int ts_generator_active_voices(const ts_generator* generator);

/* Mute and solo, by part (`port * 16 + channel`, 0..63). Takes effect from the next block. */
void ts_generator_set_muted(ts_generator* generator, int part, int muted);
void ts_generator_set_soloed(ts_generator* generator, int part, int soloed);
void ts_generator_clear_mutes(ts_generator* generator);

/* ---- Sequence player ---------------------------------------------------------------------- */

/* A player over a music file held in memory: SMF, RMID, and every other format `smf::load`
 * understands. The bytes are parsed now and may be freed afterwards. The generator must outlive
 * the sequence. Returns NULL on failure. */
ts_sequence* ts_sequence_new(ts_generator* generator, const uint8_t* data, size_t length);
void ts_sequence_free(ts_sequence* sequence);

/* Renders, dispatching every event that falls inside the block. Returns 0, or -1 on failure. */
int ts_sequence_render(ts_sequence* sequence, float* left, float* right, size_t frames);

/* Jumps to a sample position, replaying every controller, program and SysEx up to it. */
int ts_sequence_seek(ts_sequence* sequence, int64_t sample);

/* Current position, in samples. */
int64_t ts_sequence_position(const ts_sequence* sequence);

/* Position of the last event, in samples. */
int64_t ts_sequence_length(const ts_sequence* sequence);

/* 1 once every event has been dispatched and nothing is still sounding. */
int ts_sequence_at_end(const ts_sequence* sequence);

/* Hands a dense burst of events over at cable rate rather than all at once (the players do). */
void ts_sequence_set_spread_bursts(ts_sequence* sequence, int spread);

#ifdef __cplusplus
}
#endif

#endif /* TABULASONORA_C_API_H */
