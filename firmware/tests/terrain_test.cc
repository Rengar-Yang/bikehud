#include "terrain.h"

constexpr bool verify_terrain()
{
    uint8_t packet[terrain_t::bytes] = {};
    terrain_t t = {};
    if (t.contains(0, 0) || t.decode(packet, sizeof(packet)-1)) return false;
    packet[0] = 0xc0;
    packet[1] = 0xff; // east = -64 m
    packet[2] = 128;  // north = 128 m
    for (int i = 0; i < terrain_t::count; ++i) {
        int h = i % 49 + 2 * (i / 49) - 100;
        packet[4 + 2*i] = (uint8_t)h;
        packet[5 + 2*i] = (uint8_t)((uint16_t)h >> 8);
    }
    if (!t.decode(packet, sizeof(packet))) return false;
    if (t.altitude(-64,128) != -28 || t.altitude(-32,160) != -26.5f) return false;
    if (t.sample(48,48) != 44 || t.sample(-1,-1) != -100 || t.sample(90,90) != 44) return false;
    if (!t.contains(1472,1664) || t.contains(1473,1664)) return false;
    packet[5] = 0x7f;
    return !t.decode(packet, sizeof(packet)) && !t.valid;
}
static_assert(verify_terrain());
