#pragma once
#include <string>

// An 880 KB floppy image (.adf) that starts an Amiga program when the Amiga boots from it: the program under the given name,
// and an s/startup-sequence that runs it. Returns the image's bytes; throws std::runtime_error if the program doesn't fit.
std::string amigaDisk(const std::string& program, std::string name);
