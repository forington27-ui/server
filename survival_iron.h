#ifndef PVP_SURVIVAL_IRON_H
#define PVP_SURVIVAL_IRON_H

/* Adapted from TheShovel/irongingot, src/crafting.c and src/special_block.c.
 * The registry constants here are for Java 1.21.10 (protocol 773).
 * See LICENSE and THIRD_PARTY.md for attribution and licensing. */
enum {
    S_GOLD_ORE = 129, S_DIAMOND_ORE = 5106, S_GLASS = 562,
    S_IRON_BLOCK = 2138, S_GOLD_BLOCK = 2137, S_COAL_BLOCK = 12711, S_STONE_BRICKS = 7553,
    S_OAK_DOOR_MIN = 5454, S_OAK_DOOR_MAX = 5517, S_OAK_SLAB = 13131,
    S_STONE_SLAB = 13197, S_COBBLE_SLAB = 13227
};

enum {
    I_GOLD_ORE = 70, I_DIAMOND_ORE = 78, I_COAL_BLOCK = 83, I_IRON_BLOCK = 90,
    I_GOLD_BLOCK = 92, I_GLASS = 195, I_OAK_SLAB = 270, I_STONE_SLAB = 283,
    I_COBBLE_SLAB = 288, I_STONE_BRICKS = 375, I_OAK_DOOR = 780, I_CHARCOAL = 897,
    I_DIAMOND = 898, I_EMERALD = 899, I_RAW_GOLD = 907, I_GOLD_INGOT = 908,
    I_DIAMOND_SWORD = 936, I_DIAMOND_PICK = 938, I_DIAMOND_AXE = 939,
    I_BUCKET = 1012, I_WATER_BUCKET = 1013, I_LAVA_BUCKET = 1014, I_PORK = 983, I_COOKED_PORK = 984,
    I_BEEF = 1110, I_COOKED_BEEF = 1111, I_CHICKEN = 1112, I_COOKED_CHICKEN = 1113,
    I_FEATHER = 949, I_LEATHER = 1017
};

static bool oak_door_state(unsigned state)
{
    return state >= S_OAK_DOOR_MIN && state <= S_OAK_DOOR_MAX;
}

static bool oak_door_upper(unsigned state) { return ((state - S_OAK_DOOR_MIN) & 8) == 0; }

static unsigned slab_bottom(unsigned state)
{
    static const unsigned bottom[] = {S_OAK_SLAB, S_STONE_SLAB, S_COBBLE_SLAB};
    for (size_t i = 0; i < sizeof(bottom) / sizeof(*bottom); ++i)
        if (state == bottom[i] || state == bottom[i] - 2 || state == bottom[i] + 2)
            return bottom[i];
    return 0;
}

static unsigned furnace_fuel(unsigned item)
{
    switch (item) {
    case I_COAL: case I_CHARCOAL: return 8;
    case I_COAL_BLOCK: return 80;
    case I_LAVA_BUCKET: return 100;
    case I_LOG: case I_PLANKS: case I_TABLE: case I_OAK_SLAB: case I_OAK_DOOR:
    case I_WOOD_SWORD: case I_WOOD_AXE: case I_WOOD_PICK: return 1;
    default: return 0;
    }
}

static unsigned smelt_result(unsigned item)
{
    switch (item) {
    case I_COBBLE: return I_STONE;
    case I_LOG: return I_CHARCOAL;
    case I_RAW_IRON: return I_IRON;
    case I_RAW_GOLD: case I_GOLD_ORE: return I_GOLD_INGOT;
    case I_SAND: return I_GLASS;
    case I_MUTTON: return I_COOKED_MUTTON;
    case I_BEEF: return I_COOKED_BEEF;
    case I_PORK: return I_COOKED_PORK;
    case I_CHICKEN: return I_COOKED_CHICKEN;
    default: return 0;
    }
}
#endif
