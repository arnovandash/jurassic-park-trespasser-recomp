/* Trespasser CE's EnableWoodSapParticles: impact particles for the Wood and Sap materials, which the 1998 table leaves out. */
#include "guest_abi.h"
#include "guest_features.h"
#include "jpt_custom_level.h"
#include "jpt_level_features.h"

#include <string.h>

#define MATERIAL_HASH GVA(0x0043DA80)
#define PARTICLES_ADD GVA(0x00622800)
#define PARTICLES_LINK GVA(0x00622880)
#define PARTICLES_FIND GVA(0x00623830)
#define PARTICLES_MAP GVA(0x007408B0)

#define DEFINITION_WORDS 27u

typedef struct {
    unsigned bit;
    const char* material;
    uint32_t words[DEFINITION_WORDS];
} wood_sap_t;

/* Trespasser CE 1.0.135's definitions (its 0x0063B0D0), field for field in the engine's own layout: the table's
 * reset (0x00622FF0) rebuilds the 1998 entries only, at every world load. */
static const wood_sap_t k_wood_sap[] = {
    { JPT_WOOD_PARTICLES, "Wood",
      { 0x00000000u, 0x00804000u, 0x00000100u, 0x3E800000u, 0x00000000u, 0x40A00000u, 0x3F860A92u, 0x3C23D70Au, 0x00000000u,
        0x3E800000u, 0x3E800000u, 0x3F800000u, 0x40A00000u, 0x3FC90FDBu, 0x3ECCCCCDu, 0x41A00000u, 0x40C90FDBu, 0x3CA3D70Au,
        0x3D23D70Au, 0x3FC00000u, 0x40000000u, 0x3F800000u, 0x40A00000u, 0x3F860A92u, 0x3F800000u, 0x00000000u, 0x00000000u } },
    { JPT_SAP_PARTICLES, "Sap",
      { 0x00000002u, 0x00331A1Au, 0x00000100u, 0x3E800000u, 0x00000000u, 0x3F800000u, 0x00000000u, 0x3BA3D70Au, 0x3D4CCCCDu,
        0x00000000u, 0x40A00000u, 0x3C23D70Au, 0x41200000u, 0x00000000u, 0x3C23D70Au, 0x3F800000u, 0x40C90FDBu, 0x3CA3D70Au,
        0x3DCCCCCDu, 0x00000000u, 0x40A00000u, 0x3D4CCCCDu, 0x41200000u, 0x3F860A92u, 0x3F800000u, 0x00000000u, 0x00000000u } },
};

static struct {
    int armed;
    unsigned added, reported;
} P;

/* The table's functions are cdecl; the level load the host runs in keeps its registers. */
static int call(uint32_t va, uint32_t self, const uint32_t* args, int count, int caller_pops, uint32_t* result) {
    guest_regs_t regs;
    guest_regs_save(&regs);
    const int ok = guest_call(va, self, args, count, caller_pops, result);
    guest_regs_restore(&regs);
    return ok;
}

static int material_hash(const char* material, uint32_t* hash) {
    const uint32_t name = guest_keep(material, (uint32_t)strlen(material) + 1u);
    return name && call(MATERIAL_HASH, 0, &name, 1, 1, hash);
}

static int listed(uint32_t hash) {
    const uint32_t out = guest_scratch(0, 8u), key = guest_scratch(1, 4u);
    uint32_t found = 0, node = 0, header = 0;
    if (!out || !key || !guest_write32(key, hash)) return -1;
    const uint32_t args[2] = { out, key };
    if (!call(PARTICLES_FIND, PARTICLES_MAP, args, 2, 0, &found) || !guest_read32(found, &node) || !guest_read32(PARTICLES_MAP, &header)) return -1;
    return node != header;
}

static int add(const wood_sap_t* w, uint32_t hash) {
    const uint32_t definition = guest_scratch(2, DEFINITION_WORDS * 4u);
    uint32_t entry = 0;
    if (!definition) return 0;
    memcpy((void*)ADDR(definition), w->words, sizeof w->words);
    if (!call(PARTICLES_ADD, 0, &definition, 1, 1, &entry) || !entry) return 0;
    const uint32_t args[2] = { entry, hash };
    return call(PARTICLES_LINK, 0, args, 2, 1, NULL);
}

void ce_particles_install(void) { P.armed = 1; }

void ce_particles_level_ready(int ok) {
    const unsigned mask = P.armed && ok ? jpt_custom_level_wood_sap() : 0;
    for (size_t i = 0; mask && i < sizeof k_wood_sap / sizeof k_wood_sap[0]; i++) {
        const wood_sap_t* w = &k_wood_sap[i];
        uint32_t hash = 0;
        int there = 0;
        if (!(mask & w->bit)) continue;
        if (!material_hash(w->material, &hash) || (there = listed(hash)) < 0) {
            host_log("ce", "%s particles: the game's particle table could not be read; they stay off", w->material);
            continue;
        }
        if (there) continue;
        if (!add(w, hash)) {
            host_log("ce", "%s particles: the game's particle table would not take them; they stay off", w->material);
            continue;
        }
        P.added++;
        if (!(P.reported & w->bit)) host_log("ce", "%s particles: on (EnableWoodSapParticles)", w->material);
        P.reported |= w->bit;
    }
}

void ce_particles_summary(void) {
    if (P.added) host_log("ce", "wood and sap particles: added to the game's particle table %u time(s)", P.added);
}
