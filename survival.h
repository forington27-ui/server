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
    S_LOG = 137, S_LEAVES = 279, S_TORCH = 3169, S_TABLE = 5109
};
enum {
    I_STONE = 1, I_DIRT = 28, I_COBBLE = 35, I_PLANKS = 36, I_SAND = 59,
    I_LOG = 134, I_TORCH = 322, I_TABLE = 332, I_APPLE = 893, I_COAL = 896,
    I_RAW_IRON = 903, I_WOOD_SWORD = 911, I_WOOD_PICK = 913, I_WOOD_AXE = 914,
    I_STONE_SWORD = 921, I_STONE_PICK = 923, I_STONE_AXE = 924, I_STICK = 946
};

typedef struct { uint16_t item; uint8_t count; } SurvivalStack;
typedef struct { int x, y, z; unsigned state; bool used; } WorldEdit;

static bool survival_mode;
static FILE *world_journal;
static const char *world_path = "survival-world.txt";
static uint32_t world_seed = UINT32_C(817209);
static uint64_t world_started_at;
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

static int surface_height(int x, int z)
{
    double hills = terrain_noise(x, z, 96, 1);
    double detail = terrain_noise(x, z, 28, 2);
    double bump = terrain_noise(x, z, 9, 3);
    return 55 + (int)(23 * hills + 10 * detail + 4 * bump);
}

static unsigned survival_biome(int x, int z)
{
    double climate = terrain_noise(x, z, 128, 29);
    return climate > 0.77 ? 2 : climate < 0.48 ? 1 : 0;
}

static unsigned generated_block(int x, int y, int z, int surface)
{
    if (y <= WORLD_MIN_Y) return S_BEDROCK;
    if (y == surface) return surface <= 62 || survival_biome(x, z) == 2 ? S_SAND : S_GRASS;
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
            if (ground <= 62 || survival_biome(px, pz) == 2) continue;
            int trunk = 4 + (int)((h >> 16) % 2), dy = y - ground;
            if (!dx && !dz && dy >= 1 && dy <= trunk) return S_LOG;
            int radius = dy >= trunk + 1 ? 1 : 2;
            if (dy >= trunk - 1 && dy <= trunk + 2 && dx <= radius && dz <= radius &&
                dx + dz <= radius + 1) leaves = S_LEAVES;
        }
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

static bool reserve_world_edit(void)
{
    if (world_edit_capacity && (world_edit_count + 1) * 4 <= world_edit_capacity * 3) return true;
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

static bool store_world_edit(int x, int y, int z, unsigned state, bool persist)
{
    if (!world_coordinates(x, y, z) || y == WORLD_MIN_Y) return false;
    pthread_mutex_lock(&world_edits_mutex);
    bool reserved = reserve_world_edit();
    pthread_mutex_unlock(&world_edits_mutex);
    if (!reserved) return false;
    if (persist && world_journal) {
        off_t before = ftello(world_journal);
        if (before < 0 || fprintf(world_journal, "%d %d %d %u\n", x, y, z, state) < 0 ||
            fflush(world_journal) != 0) {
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
    WorldEdit *e = edit_slot(world_edits, world_edit_capacity, x, y, z);
    if (!e->used) ++world_edit_count;
    *e = (WorldEdit){x, y, z, state, true};
    ++world_edit_revision;
    pthread_mutex_unlock(&world_edits_mutex);
    return true;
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
    default: return 0;
    }
}

static bool editable_state(unsigned state)
{
    return state == 0 || state == S_STONE || state == S_DIRT || state == S_COBBLE ||
           state == S_PLANKS || state == S_SAND || state == S_LOG || state == S_TABLE ||
           state == S_TORCH;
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
        return !ferror(world_journal) &&
            fprintf(world_journal, "CSURVIVAL1 %u\n", world_seed) > 0 && !fflush(world_journal);
    }
    char extra;
    if (sscanf(line, "CSURVIVAL1 %u %c", &world_seed, &extra) != 1 || !strchr(line, '\n')) return false;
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
