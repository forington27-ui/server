#ifndef PVP_SURVIVAL_LIGHTING_H
#define PVP_SURVIVAL_LIGHTING_H

#define LIGHT_SECTIONS (SECTION_COUNT + 2)
#define LIGHT_BYTES 2048
#define LIGHT_HALO 15
#define LIGHT_SIDE (16 + 2 * LIGHT_HALO)
#define LIGHT_PLANE (LIGHT_SIDE * LIGHT_SIDE)
#define LIGHT_LAYERS (SECTION_COUNT * 16)
#define LIGHT_CELLS (LIGHT_PLANE * LIGHT_LAYERS)
#define RAW_CHUNK_CACHE 48
#define LIGHT_CHUNK_CACHE 48

typedef struct {
    bool valid;
    int x, z;
    unsigned dimension;
    unsigned highest;
    uint64_t used;
    uint16_t block[LIGHT_LAYERS][256];
} TerrainChunk;

typedef struct {
    bool valid;
    int x, z;
    unsigned dimension;
    uint64_t used, sky_mask, block_mask;
    uint8_t sky[LIGHT_SECTIONS][LIGHT_BYTES];
    uint8_t block[LIGHT_SECTIONS][LIGHT_BYTES];
} ChunkLighting;

static TerrainChunk terrain_cache[RAW_CHUNK_CACHE];
static ChunkLighting lighting_cache[LIGHT_CHUNK_CACHE];
static uint64_t terrain_clock, lighting_clock;
static WorldEdit *lighting_edits;
static size_t lighting_edit_capacity;
static uint64_t lighting_edit_revision;
static struct {
    uint8_t material[LIGHT_CELLS], level[LIGHT_CELLS];
    uint32_t next[LIGHT_CELLS], head[16];
} light_work;

enum { LIGHT_AIR, LIGHT_FILTER, LIGHT_SOLID, LIGHT_TORCH, LIGHT_EMITTER };

static TerrainChunk *terrain_chunk(int cx, int cz)
{
    TerrainChunk *slot = &terrain_cache[0];
    for (size_t i = 0; i < ARRAY_COUNT(terrain_cache); ++i) {
        TerrainChunk *c = &terrain_cache[i];
        if (c->valid && c->dimension == active_dimension && c->x == cx && c->z == cz) {
            c->used = ++terrain_clock;
            return c;
        }
        if (!c->valid || (slot->valid && c->used < slot->used)) slot = c;
    }

    memset(slot->block, 0, sizeof(slot->block));
    slot->valid = true;
    slot->x = cx;
    slot->dimension = active_dimension;
    slot->z = cz;
    slot->used = ++terrain_clock;
    slot->highest = 0;
    for (unsigned column = 0; column < 256; ++column) {
        int x = cx * 16 + (int)(column & 15), z = cz * 16 + (int)(column >> 4);
        int surface = surface_height(x, z);
        int last_layer = INT32_MIN;
        int vault_floor = !active_dimension && end_vault_column(x, z) ? end_vault_floor() : INT32_MIN;
        double tunnel = 0;
        DimensionStructure structures[STRUCTURE_COUNT] = {0};
        dimension_structure_columns(x, z, structures);
        int last_y = active_dimension == DIM_NETHER ? 127 : surface + 10;
        if (structures[END_CITY].radius && last_y < structures[END_CITY].y + 16)
            last_y = structures[END_CITY].y + 16;
        for (int y = world_min_y(); y <= last_y; ++y) {
            unsigned state;
            if (active_dimension) state = terrain_dimension_block(x, y, z, surface, structures);
            else if (y >= vault_floor && y <= vault_floor + 5) state = generated_block(x, y, z, surface);
            else if (y > WORLD_MIN_Y && y < surface - 3) {
                if (y > -49 && y < surface - 6) {
                    int layer = floor_div(y, 9);
                    if (last_layer != layer) {
                        tunnel = terrain_noise(x, z, 26, 700 + layer);
                        last_layer = layer;
                    }
                    int band = (y + 63) % 9;
                    if (band >= 2 && band <= 5 && tunnel > 0.81) {
                        if (y < -39) slot->block[y - WORLD_MIN_Y][column] = S_LAVA;
                        continue;
                    }
                }
                state = generated_ore(x, y, z);
            } else {
                state = generated_block(x, y, z, surface);
            }
            unsigned iy = (unsigned)(y - WORLD_MIN_Y);
            slot->block[iy][column] = (uint16_t)state;
            if (state && iy > slot->highest) slot->highest = iy;
        }
        if (!lighting_edit_capacity) continue;
        for (unsigned y = 1; y < LIGHT_LAYERS; ++y) {
            const WorldEdit *e = edit_slot(lighting_edits, lighting_edit_capacity, x, (int)y + WORLD_MIN_Y, z, active_dimension);
            if (!e->used) continue;
            slot->block[y][column] = (uint16_t)e->state;
            if (e->state && y > slot->highest) slot->highest = y;
        }
    }
    return slot;
}

static uint8_t light_material(unsigned block)
{
    if (block == AIR || block == S_GLASS || oak_door_state(block) || block == S_SHORT_GRASS || (block >= S_WHEAT && block <= S_WHEAT + 7)) return LIGHT_AIR;
    if (block == S_LEAVES || water_state(block) || block == S_ICE) return LIGHT_FILTER;
    if (block == S_TORCH || block == S_END_ROD) return LIGHT_TORCH;
    if (block == S_GLOWSTONE || (block >= S_LAVA && block < S_LAVA + 16)) return LIGHT_EMITTER;
    return LIGHT_SOLID;
}

static unsigned light_neighbours(uint32_t cell, unsigned layers, uint32_t out[6])
{
    unsigned count = 0;
    unsigned x = cell % LIGHT_SIDE, z = cell / LIGHT_SIDE % LIGHT_SIDE;
    if (x) out[count++] = cell - 1;
    if (x + 1 < LIGHT_SIDE) out[count++] = cell + 1;
    if (z) out[count++] = cell - LIGHT_SIDE;
    if (z + 1 < LIGHT_SIDE) out[count++] = cell + LIGHT_SIDE;
    if (cell >= LIGHT_PLANE) out[count++] = cell - LIGHT_PLANE;
    if (cell < (layers - 1) * LIGHT_PLANE) out[count++] = cell + LIGHT_PLANE;
    return count;
}

static void queue_light(uint32_t cell, uint8_t level)
{
    light_work.level[cell] = level;
    light_work.next[cell] = light_work.head[level];
    light_work.head[level] = cell;
}

static void spread_light(unsigned layers)
{
    for (uint8_t level = 15; level > 1; --level) {
        for (uint32_t cell = light_work.head[level]; cell != UINT32_MAX; cell = light_work.next[cell]) {
            uint32_t around[6];
            unsigned count = light_neighbours(cell, layers, around);
            for (unsigned i = 0; i < count; ++i) {
                uint32_t neighbour = around[i];
                if (!light_work.level[neighbour] && light_work.material[neighbour] != LIGHT_SOLID)
                    queue_light(neighbour, level - 1);
            }
        }
    }
}

static uint64_t pack_light(uint8_t dest[LIGHT_SECTIONS][LIGHT_BYTES], unsigned layers, bool sky)
{
    uint64_t mask = 0;
    memset(dest, 0, LIGHT_SECTIONS * LIGHT_BYTES);
    for (unsigned section = 1; section < LIGHT_SECTIONS; ++section) {
        unsigned first_y = (section - 1) * 16;
        if (first_y >= layers) {
            if (sky) {
                memset(dest[section], 255, LIGHT_BYTES);
                mask |= UINT64_C(1) << section;
            }
            continue;
        }
        bool lit = false;
        for (unsigned i = 0; i < 4096; i += 2) {
            unsigned y = first_y + (i >> 8);
            unsigned z = ((i >> 4) & 15) + LIGHT_HALO;
            unsigned x = (i & 15) + LIGHT_HALO;
            uint32_t cell = y * LIGHT_PLANE + z * LIGHT_SIDE + x;
            uint8_t value = y < layers ? (uint8_t)(light_work.level[cell] |
                                  (light_work.level[cell + 1] << 4)) : sky ? 255 : 0;
            dest[section][i / 2] = value;
            lit |= value != 0;
        }
        if (lit) mask |= UINT64_C(1) << section;
    }
    return mask;
}

static void calculate_chunk_light(ChunkLighting *result, int cx, int cz)
{
    const TerrainChunk *neighbours[3][3];
    unsigned highest = 0;
    for (int z = 0; z < 3; ++z)
        for (int x = 0; x < 3; ++x) {
            const TerrainChunk *c = terrain_chunk(cx + x - 1, cz + z - 1);
            neighbours[z][x] = c;
            if (c->highest > highest) highest = c->highest;
        }
    unsigned layers = highest + 16;
    if (layers > LIGHT_LAYERS) layers = LIGHT_LAYERS;
    for (unsigned y = 0; y < layers; ++y) {
        uint8_t *row = light_work.material + y * LIGHT_PLANE;
        for (unsigned z = 0; z < LIGHT_SIDE; ++z) {
            unsigned iz = z + 16 - LIGHT_HALO;
            const TerrainChunk *const *strip = neighbours[iz >> 4];
            unsigned offset = (iz & 15) * 16;
            for (unsigned x = 0; x < LIGHT_SIDE; ++x) {
                unsigned ix = x + 16 - LIGHT_HALO;
                *row++ = light_material(strip[ix >> 4]->block[y][offset + (ix & 15)]);
            }
        }
    }

    result->sky_mask = 0;
    if (!active_dimension) {
    memset(light_work.level, 0, layers * LIGHT_PLANE);
    memset(light_work.head, 255, sizeof(light_work.head));
    for (uint32_t column = 0; column < LIGHT_PLANE; ++column)
        for (unsigned y = layers; y > 0; --y) {
            uint32_t cell = (y - 1) * LIGHT_PLANE + column;
            if (light_work.material[cell] == LIGHT_SOLID || light_work.material[cell] == LIGHT_FILTER) break;
            light_work.level[cell] = 15;
        }
    unsigned seed_rows = highest + 2 < layers ? highest + 2 : layers;
    for (uint32_t cell = 0; cell < seed_rows * LIGHT_PLANE; ++cell) {
        if (light_work.level[cell] != 15) continue;
        uint32_t around[6];
        unsigned count = light_neighbours(cell, layers, around);
        for (unsigned i = 0; i < count; ++i) {
            if (!light_work.level[around[i]] && light_work.material[around[i]] != LIGHT_SOLID) {
                queue_light(cell, 15);
                break;
            }
        }
    }
    spread_light(layers);
    result->sky_mask = pack_light(result->sky, layers, true);
    }

    memset(light_work.level, 0, layers * LIGHT_PLANE);
    memset(light_work.head, 255, sizeof(light_work.head));
    for (uint32_t cell = 0; cell < (highest + 1) * LIGHT_PLANE; ++cell)
        if (light_work.material[cell] == LIGHT_TORCH) queue_light(cell, 14);
        else if (light_work.material[cell] == LIGHT_EMITTER) queue_light(cell, 15);
    spread_light(layers);
    result->block_mask = pack_light(result->block, layers, false);
}

static ChunkLighting *chunk_lighting(int cx, int cz)
{
    ChunkLighting *slot = &lighting_cache[0];
    for (size_t i = 0; i < ARRAY_COUNT(lighting_cache); ++i) {
        ChunkLighting *c = &lighting_cache[i];
        if (c->valid && c->dimension == active_dimension && c->x == cx && c->z == cz) {
            c->used = ++lighting_clock;
            return c;
        }
        if (!c->valid || (slot->valid && c->used < slot->used)) slot = c;
    }
    calculate_chunk_light(slot, cx, cz);
    slot->x = cx;
    slot->dimension = active_dimension;
    slot->z = cz;
    slot->valid = true;
    slot->used = ++lighting_clock;
    return slot;
}

static void light_bitset(Packet *p, uint64_t mask)
{
    var(p, mask ? 1 : 0);
    if (mask) be(p, mask, 8);
}

static void light_arrays(Packet *p, uint64_t mask, uint8_t sections[LIGHT_SECTIONS][LIGHT_BYTES])
{
    unsigned count = 0;
    for (unsigned i = 0; i < LIGHT_SECTIONS; ++i) count += (unsigned)((mask >> i) & 1);
    var(p, count);
    for (unsigned i = 0; i < LIGHT_SECTIONS; ++i) {
        if (!(mask & (UINT64_C(1) << i))) continue;
        var(p, LIGHT_BYTES);
        bytes(p, sections[i], LIGHT_BYTES);
    }
}

static void write_survival_lighting(Packet *p, int x, int z)
{
    ChunkLighting *light = chunk_lighting(x, z);
    unsigned skip = active_dimension ? 4 : 0;
    uint64_t sections = (UINT64_C(1) << (active_dimension ? 18 : LIGHT_SECTIONS)) - 1;
    uint64_t sky = (light->sky_mask >> skip) & sections;
    uint64_t block = (light->block_mask >> skip) & sections;
    light_bitset(p, sky);
    light_bitset(p, block);
    light_bitset(p, sections ^ sky);
    light_bitset(p, sections ^ block);
    light_arrays(p, sky, light->sky + skip);
    light_arrays(p, block, light->block + skip);
}

#endif
