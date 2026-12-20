#ifndef PVP_SURVIVAL_H
#define PVP_SURVIVAL_H

#include <sys/file.h>

#define SURVIVAL_LIMIT 1000000
#define SURVIVAL_SLOTS 46
#define WORLD_MIN_Y (-64)
#define WORLD_MAX_Y 319

enum {
    S_STONE = 1, S_GRASS = 9, S_DIRT = 10, S_COBBLE = 14, S_PLANKS = 15,
    S_BEDROCK = 85, S_WATER = 86, S_SAND = 118, S_IRON_ORE = 131, S_COAL_ORE = 133,
    S_LOG = 137, S_LEAVES = 279, S_SANDSTONE = 578, S_TORCH = 3169,
    S_BED_HEAD = 1733, S_BED_FOOT = 1734, S_SHORT_GRASS = 2048, S_WOOL = 2093,
    S_TABLE = 5109, S_WHEAT = 5110, S_FARMLAND = 5125,
    S_CHEST = 3787, S_FURNACE = 5127, S_SNOW = 6727, S_ICE = 6726
};
enum {
    I_STONE = 1, I_DIRT = 28, I_COBBLE = 35, I_PLANKS = 36, I_SAND = 59,
    I_LOG = 134, I_TORCH = 322, I_TABLE = 332, I_APPLE = 893, I_COAL = 896,
    I_RAW_IRON = 903, I_WOOD_SWORD = 911, I_WOOD_PICK = 913, I_WOOD_AXE = 914,
    I_STONE_SWORD = 921, I_STONE_PICK = 923, I_STONE_AXE = 924, I_STICK = 946,
    I_SNOW = 339, I_ICE = 338, I_SANDSTONE = 198, I_CHEST = 331, I_FURNACE = 334,
    I_IRON = 904, I_IRON_SWORD = 931, I_IRON_PICK = 933, I_IRON_AXE = 934,
    I_HOE = 925, I_STRING = 948, I_SEEDS = 951, I_WHEAT = 952, I_BREAD = 953, I_WOOL = 213, I_BED = 1086,
    I_IRON_HELMET = 966, I_IRON_CHEST = 967, I_IRON_LEGS = 968, I_IRON_BOOTS = 969,
    I_MUTTON = 1259, I_COOKED_MUTTON = 1260, I_ROTTEN_FLESH = 1114
};
enum { BIOME_PLAINS, BIOME_FOREST, BIOME_DESERT, BIOME_TAIGA, BIOME_MEADOW,
       BIOME_SLOPES, BIOME_PEAKS, BIOME_OCEAN };

typedef struct { uint16_t item; uint8_t count; } SurvivalStack;
typedef struct { int x, y, z; unsigned state; bool used; } WorldEdit;
typedef struct WorldContainer {
    struct WorldContainer *next;
    int x, y, z;
    unsigned block, fuel;
    uint64_t cook_at;
    SurvivalStack slots[27];
} WorldContainer;

static bool survival_mode;
static FILE *world_journal;
static const char *world_path = "survival-world.txt";
static uint32_t world_seed = UINT32_C(817209);
static unsigned world_generator = 2;
static uint64_t world_started_at;
static uint64_t world_day_offset;
static WorldEdit *world_edits;
static size_t world_edit_capacity, world_edit_count;
static pthread_mutex_t world_edits_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t world_edit_revision;

static uint32_t world_hash(int x, int y, int z)
{
    uint32_t h = world_seed ^ (uint32_t)x * UINT32_C(374761393)
        ^ (uint32_t)y * UINT32_C(2246822519) ^ (uint32_t)z * UINT32_C(668265263);
    h = (h ^ (h >> 13)) * UINT32_C(1274126177);
    return h ^ (h >> 16);
}

static int floor_div(int value, int divisor)
{
    int quotient = value / divisor;
    return quotient - (value % divisor < 0);
}

static double blend(double a, double b, double t)
{
    return a + (b - a) * t;
}

static double terrain_noise(int x, int z, int spacing, int layer)
{
    int gx = floor_div(x, spacing), gz = floor_div(z, spacing);
    double u = (double)(x - gx * spacing) / spacing;
    double v = (double)(z - gz * spacing) / spacing;
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    double a = blend(world_hash(gx, layer, gz), world_hash(gx + 1, layer, gz), u);
    double b = blend(world_hash(gx, layer, gz + 1), world_hash(gx + 1, layer, gz + 1), u);
    return blend(a, b, v) / UINT32_MAX;
}

static int raw_surface_height(int x, int z)
{
    double hills = terrain_noise(x, z, 96, 1);
    double detail = terrain_noise(x, z, 28, 2);
    double bump = terrain_noise(x, z, 9, 3);
    if (world_generator == 1) return 55 + (int)(23 * hills + 10 * detail + 4 * bump);

    double range = terrain_noise(x, z, 480, 101);
    double foothills = fmax(0, (range - 0.49) / 0.51);
    double ridge = 1.0 - fabs(2.0 * terrain_noise(x, z, 98, 102) - 1.0);
    double continental = terrain_noise(x, z, 520, 103);
    double ocean = fmax(0, (0.38 - continental) / 0.38);
    double height = 60 + 16 * hills + 10 * detail + 5 * bump - 52 * ocean +
                    foothills * foothills * (60 + 210 * ridge * ridge + 22 * detail);
    /* Keep the common spawn gently sloped so new players can reach each other. */
    double outside_spawn = fmin(1, hypot(x, z) / 112.0);
    height = blend(73 + 4 * hills, height, outside_spawn * outside_spawn);
    return (int)fmin(302, height);
}

typedef struct { int x, z, elevation; bool exists; } Cabin;

static Cabin nearby_cabin(int x, int z)
{
    int gx = floor_div(x, 192), gz = floor_div(z, 192);
    uint32_t random = world_hash(gx, 412, gz);
    if ((gx || gz) && random % 5) return (Cabin){0};
    int cx = gx * 192 + 32 + (int)(random >> 8 & 63);
    int cz = gz * 192 + 38 + (int)(random >> 16 & 63);
    if (abs(x - cx) > 17 || abs(z - cz) > 10) return (Cabin){0};
    int ground = raw_surface_height(cx, cz);
    if (ground < 65 || ground > 180) return (Cabin){0};
    return (Cabin){cx, cz, ground, true};
}

static int surface_height(int x, int z)
{
    int original = raw_surface_height(x, z);
    if (world_generator < 2) return original;
    Cabin cabin = nearby_cabin(x, z);
    if (!cabin.exists) return original;
    int distance = abs(abs(x - cabin.x) - 7);
    if (abs(z - cabin.z) > distance) distance = abs(z - cabin.z);
    if (distance <= 4) return cabin.elevation;
    if (distance >= 10) return original;
    return (int)blend(cabin.elevation, original, (distance - 4) / 6.0);
}

static unsigned biome_at_height(int x, int z, int surface)
{
    double climate = terrain_noise(x, z, 128, 29);
    if (world_generator == 1)
        return climate > 0.77 ? BIOME_DESERT : climate < 0.48 ? BIOME_FOREST : BIOME_PLAINS;
    if (surface < 57) return BIOME_OCEAN;
    if (surface >= 196) return BIOME_PEAKS;
    if (surface >= 146) return BIOME_SLOPES;
    if (surface >= 111) return BIOME_MEADOW;
    double moisture = terrain_noise(x, z, 218, 104);
    if (climate > 0.71 && moisture < 0.55) return BIOME_DESERT;
    if (climate < 0.31) return BIOME_TAIGA;
    return moisture > 0.53 ? BIOME_FOREST : BIOME_PLAINS;
}

static unsigned survival_biome(int x, int z) { return biome_at_height(x, z, surface_height(x, z)); }

static unsigned generated_block(int x, int y, int z, int surface)
{
    if (y <= WORLD_MIN_Y) return S_BEDROCK;
    if (world_generator == 1 && y == surface)
        return surface <= 62 || biome_at_height(x, z, surface) == BIOME_DESERT ? S_SAND : S_GRASS;
    if (world_generator >= 2 && y <= surface && y >= surface - 3) {
        unsigned biome = biome_at_height(x, z, surface);
        if (biome == BIOME_PEAKS || biome == BIOME_SLOPES) {
            double cover = terrain_noise(x, z, 18, 109);
            if (y == surface && (cover > 0.24 || biome == BIOME_SLOPES))
                return biome == BIOME_PEAKS && cover < 0.37 ? S_ICE : S_SNOW;
            return S_STONE;
        }
        if (surface <= 63 || biome == BIOME_DESERT) return y >= surface - 1 ? S_SAND : S_SANDSTONE;
        return y == surface ? S_GRASS : S_DIRT;
    }
    if (y < surface) {
        if (y >= surface - 3) return S_DIRT;
        if (y > -49 && y < surface - 6) {
            double tunnel = terrain_noise(x, z, 26, 700 + floor_div(y, 9));
            int band = (y + 63) % 9;
            if ((band >= 2 && band <= 5) && tunnel > 0.81) return 0;
        }
        uint32_t ore = world_hash(x, y, z) % 500;
        if (y < 38 && ore < 5) return S_IRON_ORE;
        if (ore >= 5 && ore < 16) return S_COAL_ORE;
        return S_STONE;
    }
    if (y <= 62) return S_WATER;
    if (y > surface + 10) return 0;
    if (world_generator >= 2) {
        Cabin cabin = nearby_cabin(x, z);
        if (cabin.exists) {
            int dx = abs(x - cabin.x) - 7, dz = z - cabin.z, height = y - cabin.elevation;
            if (abs(dx) <= 3 && abs(dz) <= 3) {
                if (height == 1) return S_PLANKS;
                if (height >= 2 && height <= 4) {
                    if (abs(dx) == 3 && abs(dz) == 3) return S_LOG;
                    if ((dz == 3 && !dx && height <= 3) ||
                        (abs(dx) == 3 && !dz && height == 3)) return 0;
                    if (abs(dx) == 3 || abs(dz) == 3) return S_PLANKS;
                    return height == 2 && dx == -2 && dz == -2 ? S_TABLE : 0;
                }
                int roof = 7 - abs(dx);
                if (height >= 5 && height <= roof + 1)
                    return height == roof || (abs(dz) == 3 && height < roof) ? S_COBBLE : 0;
            }
        }
    }
    int gx = floor_div(x, 8), gz = floor_div(z, 8);
    unsigned leaves = 0;
    for (int tz = gz - 1; tz <= gz + 1; ++tz) {
        for (int tx = gx - 1; tx <= gx + 1; ++tx) {
            uint32_t h = world_hash(tx, 130, tz);
            if (h % 7 >= 3) continue;
            int px = tx * 8 + 1 + (int)((h >> 4) % 6);
            int pz = tz * 8 + 1 + (int)((h >> 10) % 6);
            int dx = abs(x - px), dz = abs(z - pz);
            if (dx > 2 || dz > 2 || (abs(px) < 4 && abs(pz) < 4)) continue;
            int ground = surface_height(px, pz);
            unsigned biome = biome_at_height(px, pz, ground);
            if (ground <= 62 || biome == BIOME_DESERT || biome == BIOME_SLOPES || biome == BIOME_PEAKS ||
                (world_generator >= 2 && biome == BIOME_MEADOW && h % 3)) continue;
            int trunk = 4 + (int)((h >> 16) % 2), dy = y - ground;
            if (!dx && !dz && dy >= 1 && dy <= trunk) return S_LOG;
            int radius = dy >= trunk + 1 ? 1 : 2;
            if (dy >= trunk - 1 && dy <= trunk + 2 && dx <= radius && dz <= radius &&
                dx + dz <= radius + 1) leaves = S_LEAVES;
        }
    }
    if (!leaves && world_generator >= 2 && y == surface + 1 && surface > 63 && surface < 146) {
        unsigned biome = biome_at_height(x, z, surface);
        if (biome != BIOME_DESERT && world_hash(x, 151, z) % 17 == 0) return S_SHORT_GRASS;
    }
    return leaves;
}

static WorldEdit *edit_slot(WorldEdit *table, size_t capacity, int x, int y, int z)
{
    size_t i = world_hash(x, y, z) & (capacity - 1);
    while (table[i].used && (table[i].x != x || table[i].y != y || table[i].z != z))
        i = (i + 1) & (capacity - 1);
    return &table[i];
}

static bool reserve_world_edits(unsigned count)
{
    if (world_edit_capacity && (world_edit_count + count) * 4 <= world_edit_capacity * 3) return true;
    size_t capacity = world_edit_capacity ? world_edit_capacity * 2 : 1024;
    WorldEdit *table = calloc(capacity, sizeof(*table));
    if (!table) return false;
    for (size_t i = 0; i < world_edit_capacity; ++i) {
        WorldEdit e = world_edits[i];
        if (e.used) *edit_slot(table, capacity, e.x, e.y, e.z) = e;
    }
    free(world_edits);
    world_edits = table;
    world_edit_capacity = capacity;
    return true;
}

static bool world_coordinates(int x, int y, int z)
{
    return x >= -SURVIVAL_LIMIT && x <= SURVIVAL_LIMIT &&
           z >= -SURVIVAL_LIMIT && z <= SURVIVAL_LIMIT && y >= WORLD_MIN_Y && y <= WORLD_MAX_Y;
}

static unsigned survival_block_at(int x, int y, int z, int surface)
{
    if (world_edit_capacity) {
        const WorldEdit *e = edit_slot(world_edits, world_edit_capacity, x, y, z);
        if (e->used) return e->state;
    }
    return generated_block(x, y, z, surface);
}

static unsigned survival_block(int x, int y, int z)
{
    return survival_block_at(x, y, z, surface_height(x, z));
}

static bool store_world_edits(const WorldEdit *edits, unsigned count, bool persist)
{
    for (unsigned i = 0; i < count; ++i)
        if (!world_coordinates(edits[i].x, edits[i].y, edits[i].z) || edits[i].y == WORLD_MIN_Y)
            return false;
    pthread_mutex_lock(&world_edits_mutex);
    bool reserved = reserve_world_edits(count);
    pthread_mutex_unlock(&world_edits_mutex);
    if (!reserved) return false;
    if (persist && world_journal) {
        off_t before = ftello(world_journal);
        bool written = before >= 0;
        for (unsigned i = 0; i < count && written; ++i)
            written = fprintf(world_journal, "%d %d %d %u\n", edits[i].x, edits[i].y, edits[i].z,
                              edits[i].state) > 0;
        if (!written || fflush(world_journal) != 0) {
            if (before >= 0) {
                clearerr(world_journal);
                if (ftruncate(fileno(world_journal), before) != 0 ||
                    fseeko(world_journal, 0, SEEK_END) != 0) {
                    fclose(world_journal);
                    world_journal = NULL;
                }
            }
            return false;
        }
    } else if (persist) {
        return false;
    }
    pthread_mutex_lock(&world_edits_mutex);
    for (unsigned i = 0; i < count; ++i) {
        WorldEdit *e = edit_slot(world_edits, world_edit_capacity, edits[i].x, edits[i].y, edits[i].z);
        if (!e->used) ++world_edit_count;
        *e = edits[i];
        e->used = true;
    }
    ++world_edit_revision;
    pthread_mutex_unlock(&world_edits_mutex);
    return true;
}

static bool store_world_edit(int x, int y, int z, unsigned state, bool persist)
{
    const WorldEdit edit = {.x = x, .y = y, .z = z, .state = state};
    return store_world_edits(&edit, 1, persist);
}

static unsigned placeable_state(unsigned item)
{
    switch (item) {
    case I_STONE: return S_STONE;
    case I_DIRT: return S_DIRT;
    case I_COBBLE: return S_COBBLE;
    case I_PLANKS: return S_PLANKS;
    case I_SAND: return S_SAND;
    case I_LOG: return S_LOG;
    case I_TABLE: return S_TABLE;
    case I_TORCH: return S_TORCH;
    case I_SNOW: return S_SNOW;
    case I_ICE: return S_ICE;
    case I_SANDSTONE: return S_SANDSTONE;
    case I_CHEST: return S_CHEST;
    case I_FURNACE: return S_FURNACE;
    case I_WOOL: return S_WOOL;
    default: return 0;
    }
}

static bool editable_state(unsigned state)
{
    return state == 0 || state == S_STONE || state == S_DIRT || state == S_COBBLE ||
           state == S_PLANKS || state == S_SAND || state == S_LOG || state == S_TABLE ||
           state == S_TORCH || state == S_SNOW || state == S_ICE || state == S_SANDSTONE ||
           state == S_CHEST || state == S_FURNACE || state == S_WOOL ||
           state == S_BED_FOOT || state == S_BED_HEAD || state == S_FARMLAND ||
           (state >= S_WHEAT && state <= S_WHEAT + 7);
}

static bool open_survival_world(void)
{
    int fd = open(world_path, O_RDWR | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return false;
    }
    world_journal = fdopen(fd, "a+");
    if (!world_journal) {
        close(fd);
        return false;
    }
    setvbuf(world_journal, NULL, _IONBF, 0);
    rewind(world_journal);
    char line[96];
    if (!fgets(line, sizeof(line), world_journal)) {
        world_generator = 2;
        world_seed = UINT32_C(817209);
        return !ferror(world_journal) &&
            fprintf(world_journal, "CSURVIVAL2 %u\n", world_seed) > 0 && !fflush(world_journal);
    }
    char extra;
    if (!strchr(line, '\n') ||
        sscanf(line, "CSURVIVAL%u %u %c", &world_generator, &world_seed, &extra) != 2 ||
        (world_generator != 1 && world_generator != 2)) return false;
    off_t previous = ftello(world_journal);
    while (fgets(line, sizeof(line), world_journal)) {
        if (!strchr(line, '\n')) {
            if (!feof(world_journal) || previous < 0 || ftruncate(fd, previous) != 0) return false;
            break;
        }
        int x, y, z;
        unsigned state;
        if (sscanf(line, "%d %d %d %u %c", &x, &y, &z, &state, &extra) != 4 ||
            !editable_state(state) || !store_world_edit(x, y, z, state, false)) return false;
        previous = ftello(world_journal);
    }
    return !ferror(world_journal) && fseeko(world_journal, 0, SEEK_END) == 0;
}

static unsigned stack_limit(unsigned item)
{
    switch (item) {
    case I_WOOD_PICK: case I_STONE_PICK: case I_WOOD_AXE: case I_STONE_AXE:
    case I_WOOD_SWORD: case I_STONE_SWORD: return 1;
    case I_IRON_SWORD: case I_IRON_PICK: case I_IRON_AXE: return 1;
    case I_HOE: case I_BED: return 1;
    case I_IRON_HELMET: case I_IRON_CHEST: case I_IRON_LEGS: case I_IRON_BOOTS: return 1;
    default: return 64;
    }
}

static bool add_survival_item(SurvivalStack *slots, unsigned item, unsigned count)
{
    SurvivalStack updated[SURVIVAL_SLOTS];
    memcpy(updated, slots, sizeof(updated));
    for (unsigned phase = 0; phase < 2 && count; ++phase) {
        for (unsigned i = 0; i < 36 && count; ++i) {
            SurvivalStack *slot = &updated[9 + (i + 27) % 36];
            if (phase == 0 ? slot->item != item : slot->count != 0) continue;
            unsigned room = stack_limit(item) - slot->count;
            unsigned added = count < room ? count : room;
            *slot = (SurvivalStack){(uint16_t)item, (uint8_t)(slot->count + added)};
            count -= added;
        }
    }
    if (count) return false;
    memcpy(slots, updated, sizeof(updated));
    return true;
}

static void decrease_stack(SurvivalStack *slot, unsigned amount)
{
    slot->count -= amount;
    if (!slot->count) slot->item = 0;
}

#endif
