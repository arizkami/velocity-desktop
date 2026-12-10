// sphere-audio-probe CARD headphones|speakers: what SphereOS would set on the card's hardware mixer for
// that output (alsaHardwareGain dry run). Reads the mixer only; changes nothing.
#include "sphere/system.h"
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s CARD headphones|speakers\n", argv[0]);
        return 2;
    }
    sphere::sys::AlsaOutput o;
    o.card = atoi(argv[1]);
    o.kind = std::string(argv[2]) == "speakers" ? sphere::sys::AlsaOutput::Speaker : sphere::sys::AlsaOutput::Headphones;
    float db = sphere::sys::alsaHardwareGain(o, true);
    printf("the path would get %.2f dB louder\n", db);
    return 0;
}
