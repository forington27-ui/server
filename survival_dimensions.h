#ifndef PVP_SURVIVAL_DIMENSIONS_H
#define PVP_SURVIVAL_DIMENSIONS_H

/* Dimension separation and return portals are adapted from IronGingot.
 * The terrain uses our shared seeded noise and the 1.21.10 block registry. */
enum { S_LAVA = 102, S_OBSIDIAN = 3168, S_NETHERRACK = 6796, S_SOUL_SAND = 6797,
       S_GLOWSTONE = 6815, S_NETHER_PORTAL = 6816, S_END_PORTAL = 9267,
       S_END_FRAME = 9268, S_END_STONE = 9276, S_QUARTZ_ORE = 11110,
       S_NETHER_GOLD = 135, S_GRAVEL = 124,
       S_NETHER_BRICKS = 9133, S_BLACKSTONE = 21629, S_BLACKSTONE_BRICKS = 22041,
       S_PURPUR = 14510, S_PURPUR_PILLAR = 14512, S_END_BRICKS = 14594, S_END_ROD = 14438 };
enum { I_GRAVEL = 63, I_OBSIDIAN = 321, I_NETHERRACK = 359, I_SOUL_SAND = 360, I_GLOWSTONE = 367,
       I_END_FRAME = 434, I_END_STONE = 435, I_FLINT_STEEL = 891, I_QUARTZ = 901,
       I_FLINT = 982, I_PEARL = 1115, I_BLAZE_ROD = 1116, I_GHAST_TEAR = 1117,
       I_GOLD_NUGGET = 1118, I_BLAZE_POWDER = 1124, I_MAGMA_CREAM = 1125, I_EYE = 1128,
       I_BONE = 1083, I_SHULKER_SHELL = 1292 };

static const struct { unsigned block, item; } dimension_blocks[] = {
    {S_NETHER_BRICKS, 424}, {S_BLACKSTONE, 1368}, {S_BLACKSTONE_BRICKS, 1376},
    {S_PURPUR, 326}, {S_PURPUR_PILLAR, 327}, {S_END_BRICKS, 436}, {S_END_ROD, 323}
};

static const char *const dimension_names[] = {
    "minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"
};

static int world_min_y(void) { return active_dimension ? 0 : WORLD_MIN_Y; }
static int world_max_y(void) { return active_dimension ? 255 : WORLD_MAX_Y; }

static int dimension_surface(int x, int z)
{
    if (active_dimension == DIM_NETHER) {
        double basin = terrain_noise(x, z, 195, 312);
        return 46 + (int)(terrain_noise(x, z, 72, 301) * 25 + terrain_noise(x, z, 23, 302) * 7 -
                          160 * fmax(0, basin - .64));
    }
    return 59 + (int)(terrain_noise(x, z, 62, 321) * 16 + terrain_noise(x, z, 21, 322) * 7);
}

#define END_VAULT_X 96
#define END_VAULT_Z 96

static bool end_vault_column(int x, int z)
{
    return abs(x - END_VAULT_X) <= 4 && abs(z - END_VAULT_Z) <= 4;
}

static int end_vault_floor(void) { return base_surface_height(END_VAULT_X, END_VAULT_Z) - 27; }

static bool end_vault_block(int x, int y, int z, unsigned *state)
{
    if (!end_vault_column(x, z)) return false;
    int height = y - end_vault_floor();
    if (height < 0 || height > 5) return false;
    int dx = abs(x - END_VAULT_X), dz = abs(z - END_VAULT_Z);
    if (!height || height == 5 || dx == 4 || dz == 4) *state = S_STONE_BRICKS;
    else if (height == 1 && ((dx == 2 && dz <= 1) || (dz == 2 && dx <= 1)))
        *state = S_END_FRAME + 4 + (dx == 2 ? (x < END_VAULT_X ? 3 : 2) :
                                                   (z < END_VAULT_Z ? 1 : 0));
    else if (height == 4 && dx == 3 && dz == 3) *state = S_GLOWSTONE;
    else *state = 0;
    return true;
}

enum { NETHER_FORTRESS, NETHER_BASTION, END_CITY, STRUCTURE_COUNT };
typedef struct { int x, y, z, radius; } DimensionStructure;
static int structure_spacing(unsigned kind) { return kind == END_CITY ? 112 : 64; }

/* Seeded grid and support patterns adapted from IronGingot src/worldgen.c. */
static DimensionStructure dimension_structure(unsigned kind, int gx, int gz)
{
    int spacing = structure_spacing(kind);
    uint32_t key = world_hash(gx, 351 + (int)kind, gz);
    if (kind == END_CITY) {
        if (key % 3 && (gx != 4 || gz != 0)) return (DimensionStructure){0};
    } else {
        uint32_t terrain = world_hash(gx, 354, gz);
        unsigned selected = (terrain >> 8) & 1 ? NETHER_FORTRESS : NETHER_BASTION;
        if (gx == 0 && gz == 0) selected = NETHER_FORTRESS;
        else if (gx == 0 && gz == -1) selected = NETHER_BASTION;
        else if (terrain % 3) return (DimensionStructure){0};
        if (kind != selected) return (DimensionStructure){0};
    }
    int x = gx * spacing + spacing / 2 + (int)((key >> 8) & 15) - 7;
    int z = gz * spacing + spacing / 2 + (int)((key >> 16) & 15) - 7;
    if (kind == END_CITY && (gx != 4 || gz != 0) &&
        ((int64_t)x * x + (int64_t)z * z < 490 * 490 || terrain_noise(x, z, 88, 330) < .71))
        return (DimensionStructure){0};
    int y = dimension_surface(x, z) + (kind == END_CITY ? 1 : 3);
    if (kind != END_CITY && y < 39) y = 39;
    int radius = kind == NETHER_FORTRESS ? 9 + 2 * (int)(key >> 30) : kind == NETHER_BASTION ? 9 : 6;
    return (DimensionStructure){x, y, z, radius};
}

static DimensionStructure structure_column(unsigned kind, int x, int z)
{
    int spacing = structure_spacing(kind);
    DimensionStructure s = dimension_structure(kind, floor_div(x, spacing), floor_div(z, spacing));
    if (abs(x - s.x) > s.radius || abs(z - s.z) > s.radius) s.radius = 0;
    return s;
}

static unsigned structure_block(DimensionStructure s, unsigned kind, int x, int y, int z, int surface)
{
    if (!s.radius) return UINT32_MAX;
    int dx = x - s.x, dz = z - s.z, h = y - s.y;
    int ax = abs(dx), az = abs(dz), r = s.radius;
    bool wall = ax == r || az == r;
    bool corner = ax >= r - 2 && az >= r - 2;
    bool entrance = ax <= 1 || az <= 1;
    unsigned brick = kind == END_CITY ? S_PURPUR : kind == NETHER_BASTION ? S_BLACKSTONE_BRICKS : S_NETHER_BRICKS;
    unsigned pier = kind == END_CITY ? S_END_BRICKS : kind == NETHER_BASTION ? S_BLACKSTONE : S_NETHER_BRICKS;
    if (h < 0) {
        bool support = (ax % 4 == 0 && az % 4 == 0) || corner;
        return y > surface && h >= -18 && support ? pier : UINT32_MAX;
    }
    if (kind == END_CITY) {
        if (h > 16) return UINT32_MAX;
        if (h == 0 || h == 16) return brick;
        if (wall && !(h <= 3 && entrance) && !(h % 7 == 4 && (ax == 3 || az == 3)))
            return corner ? S_PURPUR_PILLAR : brick;
        if ((dz == 4 && h <= 7 && dx == h - 4) ||
            (dz == -4 && h >= 8 && h <= 14 && dx == 11 - h)) return brick;
        if ((h == 7 && (dz < 3 || dx >= 3)) || (h == 14 && (dz > -3 || dx <= -3))) return brick;
        if ((h == 8 || h == 15) && ax == 3 && dz == -3) return S_END_ROD;
        return 0;
    }
    if (h > 8) return UINT32_MAX;
    if (!h) return pier;
    if (h <= 3 && wall && !entrance) return brick;
    if (kind == NETHER_FORTRESS) {
        if (h == 5) return brick;
        if (h < 5 && ax == r - 3 && az == r - 3) return brick;
        if (h == 4 && ax == r - 3 && !dz) return S_GLOWSTONE;
        return 0;
    }
    if (corner && (h <= 6 && (wall || h == 6))) return brick;
    if (h == 1 && ax < 2 && az < 2) return S_BLACKSTONE_BRICKS;
    if (h == 2 && !dx && !dz) return S_GOLD_BLOCK;
    return 0;
}

static unsigned terrain_dimension_block(int x, int y, int z, int surface, const DimensionStructure structures[STRUCTURE_COUNT])
{
    if (y < 0 || y > 255) return 0;
    if (active_dimension == DIM_NETHER) {
        if (y == 0 || y == 127) return S_BEDROCK;
        bool arrival = abs(x) <= 5 && abs(z) <= 5;
        if (arrival && y >= 64 && y <= 72) {
            if (y == 64) return S_NETHERRACK;
            if (z == 0 && x >= -1 && x <= 2 && y <= 69)
                return y == 65 || y == 69 || x == -1 || x == 2 ? S_OBSIDIAN : S_NETHER_PORTAL;
            return 0;
        }
        if (y > 127) return 0;
        for (unsigned kind = NETHER_FORTRESS; kind <= NETHER_BASTION; ++kind) {
            unsigned state = structure_block(structures[kind], kind, x, y, z, surface);
            if (state != UINT32_MAX) return state;
        }
        int ceiling = 83 + (int)(terrain_noise(x, z, 51, 307) * 25);
        if (y > surface && y < ceiling) return y <= 32 ? S_LAVA : 0;
        if (y > 15 && y < surface - 4 && terrain_noise(x, z, 32, 340 + y / 8) > .84)
            return y <= 32 ? S_LAVA : 0;
        unsigned roll = world_hash(x, y, z) % 200;
        if (y == ceiling && roll < 10) return S_GLOWSTONE;
        if (roll < 5) return S_QUARTZ_ORE;
        if (roll < 7) return S_NETHER_GOLD;
        if (y == surface && terrain_noise(x, z, 95, 304) > .72) return S_SOUL_SAND;
        return S_NETHERRACK;
    }
    /* Walk-through gateways connect the arrival island and the first outer city. */
    if (abs(x) <= 4 && abs(z) <= 4 && y >= 64 && y <= 69) {
        if (y == 64) return S_END_STONE;
        if (y == 65 && ((abs(x) <= 1 && z >= 2 && z <= 3) || (x == 3 && z == -3)))
            return S_END_PORTAL;
        if (y == 66 && x == 3 && z == -4) return S_END_ROD;
        return 0;
    }
    unsigned structure = structure_block(structures[END_CITY], END_CITY, x, y, z, surface);
    if (structure != UINT32_MAX) {
        DimensionStructure city = structures[END_CITY];
        if (floor_div(city.x, 112) == 4 && floor_div(city.z, 112) == 0 && x == city.x && z == city.z) {
            if (y == city.y + 1) return S_END_PORTAL;
            if (y == city.y + 2) return S_END_ROD;
        }
        return structure;
    }
    if (structures[END_CITY].radius && y < structures[END_CITY].y && y > structures[END_CITY].y - 8)
        return S_END_STONE;
    double distance = hypot(x, z);
    double mass = terrain_noise(x, z, 88, 330);
    if ((distance >= 150 && (distance < 470 || mass < .66)) ||
        y > surface || y < surface - (int)(16 + 19 * mass)) return 0;
    return S_END_STONE;
}
static void dimension_structure_columns(int x, int z, DimensionStructure structures[STRUCTURE_COUNT])
{
    if (active_dimension == DIM_NETHER) {
        structures[NETHER_FORTRESS] = structure_column(NETHER_FORTRESS, x, z);
        structures[NETHER_BASTION] = structure_column(NETHER_BASTION, x, z);
    } else if (active_dimension == DIM_END) structures[END_CITY] = structure_column(END_CITY, x, z);
}

static unsigned dimension_block(int x, int y, int z, int surface)
{
    DimensionStructure structures[STRUCTURE_COUNT] = {0};
    dimension_structure_columns(x, z, structures);
    return terrain_dimension_block(x, y, z, surface, structures);
}
#endif
