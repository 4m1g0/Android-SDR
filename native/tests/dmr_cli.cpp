#include "decoder_cli.h"

int main(int argc, char** argv) { return decoderMain(sdr::makeDmrDecoder(), argc, argv); }
