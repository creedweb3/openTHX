// mkpreset preset0|gaming|off_device|off_comm <in.pb> <out.pb>
#include "razer_presets.h"
#include <cstdio>
#include <cstring>
using namespace openthx;
int main(int argc, char **argv) {
    if (argc < 4) return 2;
    Blob b; FILE *f = fopen(argv[2], "rb"); int c; while ((c = fgetc(f)) != EOF) b.push_back((uint8_t)c); fclose(f);
    Blob o = !strcmp(argv[1], "preset0")      ? razer_preset0(b)
             : !strcmp(argv[1], "off_device") ? spatial_off_device(b)
             : !strcmp(argv[1], "off_comm")   ? spatial_off_comm(b)
                                              : razer_gaming(b);
    f = fopen(argv[3], "wb"); fwrite(o.data(), 1, o.size(), f); fclose(f);
}
