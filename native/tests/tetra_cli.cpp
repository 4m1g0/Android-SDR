// <prog> <iq.c64> <fs> <center_hz> <block> [audio.f32] [key=value ...]   (see decoder_cli.h)
#include "decoder_cli.h"

int main(int argc, char** argv) { return decoderMain(sdr::makeTetraDecoder(), argc, argv); }
