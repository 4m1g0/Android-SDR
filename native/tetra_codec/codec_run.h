// The ETSI speech codec cannot be distributed, so the application does not have it: the phone downloads its source code from etsi.org and this compiles it
// in memory, with TinyCC.  Then the functions of tetra_codec.h work; until then tetra_codec_new() gives NULL.
#pragma once
#include <map>
#include <string>

// files: those of the folder C-CODE of the zip of ETSI, by their name in lower case.  Returns the error, empty if it is ready.  Any thread.
std::string prepareTetraCodec(const std::map<std::string, std::string>& files);
