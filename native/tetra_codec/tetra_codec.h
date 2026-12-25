/* TETRA speech decoder in memory: a wrapper of the ETSI EN 300 395-2 reference code (see fetch.py; it is not part of this repository).
 * The reference code works on globals: every tetra_codec has its own copy of the state, but only one thread at a time may be inside. */
#ifndef TETRA_CODEC_H
#define TETRA_CODEC_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TETRA_CODEC_BITS 432        /* one traffic burst (TCH/S, 60 ms), descrambled but still interleaved: one bit per byte */
#define TETRA_CODEC_SAMPLES 480     /* mono at 8 kHz */

typedef struct tetra_codec tetra_codec;

int tetra_codec_ready(void);                /* always, except where it is compiled on the go: codec_run.h */
tetra_codec *tetra_codec_new(void);         /* NULL if it is not ready or there is no memory */
void tetra_codec_free(tetra_codec *c);
void tetra_codec_reset(tetra_codec *c);     /* start of a talk-spurt */

/* Channel decoder + speech decoder.  Returns how many of the two 30 ms frames failed the CRC (0 or 2: one CRC protects both). */
int tetra_codec_decode(tetra_codec *c, const uint8_t bits[TETRA_CODEC_BITS], int16_t pcm[TETRA_CODEC_SAMPLES]);

#ifdef __cplusplus
}
#endif
#endif
