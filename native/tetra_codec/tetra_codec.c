/* In-process version of the programs cdecoder and sdecoder of the reference codec: everything is one translation unit with internal
 * linkage, so nothing but tetra_codec_*() is visible outside. */
#include "tetra_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The reference operators print and leave the program on an impossible division; a bad radio frame must not do that.  div_s() goes on
 * after the check and returns some value. */
#define printf(...) ((void)0)
#define puts(s) ((void)0)
#define exit(code) ((void)0)

/* Speech decoder.  sdec_tet.c first: it defines the globals the others use. */
#include "etsi/sdec_tet.c"

enum { kExc = pit_max + L_inter, kLpc = p, kParm = parm_size };
#undef L_frame
#undef L_subfr
#undef p
#undef pp1
#undef pit_min
#undef pit_max
#undef L_inter
#undef parm_size
#undef gamma3
#undef gamma4

#include "etsi/sub_dsp.c"
#undef pp
#undef nc
#undef llg
#include "etsi/fbas_tet.c"
#include "etsi/fexp_tet.c"
#include "etsi/fmat_tet.c"
#include "etsi/tetra_op.c"
#include "etsi/sub_sc_d.c"      /* after the others: it defines L, last, diag ... */
#undef L
#undef last
#undef diag

/* Channel decoder */
#include "etsi/cdec_tet.c"
#include "etsi/sub_cd.c"

#undef printf
#undef puts
#undef exit

/* What survives from one frame to the next.  The channel decoder starts every burst from scratch (its tables are constant); lspnew is
 * here because a bad frame leaves lspnew[0] untouched. */
struct tetra_codec {
    Word16 exc[kExc], lspold[kLpc], lspnew[kLpc], mem_syn[kLpc], parm[kParm], t0, ener_cod, ener_pit;
};

static int g_ready;

static void save(tetra_codec *c) {
    memcpy(c->exc, old_exc, sizeof c->exc);
    memcpy(c->lspold, lspold, sizeof c->lspold);
    memcpy(c->lspnew, lspnew, sizeof c->lspnew);
    memcpy(c->mem_syn, mem_syn, sizeof c->mem_syn);
    memcpy(c->parm, old_parm, sizeof c->parm);
    c->t0 = old_T0;
    c->ener_cod = last_ener_cod;
    c->ener_pit = last_ener_pit;
}

static void load(const tetra_codec *c) {
    memcpy(old_exc, c->exc, sizeof c->exc);
    memcpy(lspold, c->lspold, sizeof c->lspold);
    memcpy(lspnew, c->lspnew, sizeof c->lspnew);
    memcpy(mem_syn, c->mem_syn, sizeof c->mem_syn);
    memcpy(old_parm, c->parm, sizeof c->parm);
    old_T0 = c->t0;
    last_ener_cod = c->ener_cod;
    last_ener_pit = c->ener_pit;
}

void tetra_codec_reset(tetra_codec *c) {
    Init_Decod_Tetra();             /* also sets exc and the constant F_gamma3 / F_gamma4 */
    memset(lspnew, 0, sizeof lspnew);
    if (!g_ready) Init_Rcpc_Decoding();
    g_ready = 1;
    save(c);
}

int tetra_codec_ready(void) { return 1; }

tetra_codec *tetra_codec_new(void) {
    tetra_codec *c = (tetra_codec *)malloc(sizeof *c);
    if (c) tetra_codec_reset(c);
    return c;
}

void tetra_codec_free(tetra_codec *c) { free(c); }

int tetra_codec_decode(tetra_codec *c, const uint8_t bits[TETRA_CODEC_BITS], int16_t pcm[TETRA_CODEC_SAMPLES]) {
    Word16 in[TETRA_CODEC_BITS], coded[TETRA_CODEC_BITS], frames[286], serial[138], parm[24];
    Word16 bfi;
    int i, f;
    for (i = 0; i < TETRA_CODEC_BITS; ++i) in[i] = bits[i] ? -127 : 127;
    Desinterleaving_Speech(in, coded);
    bfi = Channel_Decoding(0, 0, coded, frames);
    load(c);
    for (f = 0; f < 2; ++f) {
        serial[0] = bfi;
        memcpy(serial + 1, frames + 137 * f, 137 * sizeof(Word16));
        Bits2prm_Tetra(serial, parm);
        Decod_Tetra(parm, pcm + 240 * f);
        Post_Process(pcm + 240 * f, 240);
    }
    save(c);
    return bfi ? 2 : 0;
}
