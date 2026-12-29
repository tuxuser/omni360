// SSL/ leaves the system's random source to the program. The downloader seeds
// each connection itself, from XeCryptRandom (net_stream.cpp), so there's none.
#include "inc/bearssl.h"

extern "C" br_prng_seeder br_prng_seeder_system(const char **name)
{
    (void)name;
    return 0;
}
