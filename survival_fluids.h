#ifndef PVP_SURVIVAL_FLUIDS_H
#define PVP_SURVIVAL_FLUIDS_H

/* Neighbor updates and downward-first flow adapted from IronGingot, src/procedures.c.
 * Saved states use Java 1.21.10's fluid levels, including falling water and lava. */
typedef struct { int x, y, z; unsigned dimension; } FluidPosition;
static const int fluid_neighbors[6][3] = {{1,0,0},{-1,0,0},{0,0,1},{0,0,-1},{0,-1,0},{0,1,0}};
static FluidPosition fluid_queue[4096];
static unsigned fluid_head, fluid_count;
static size_t fluid_recover_cursor, fluid_recover_left;
static bool fluid_bootstrapped;

static void queue_fluid_cell(int x, int y, int z)
{
    if (!world_coordinates(x, y, z) || y == world_min_y()) return;
    for (unsigned i = 0; i < fluid_count; ++i) {
        const FluidPosition *p = &fluid_queue[(fluid_head + i) % ARRAY_COUNT(fluid_queue)];
        if (p->dimension == active_dimension && p->x == x && p->y == y && p->z == z) return;
    }
    if (fluid_count == ARRAY_COUNT(fluid_queue)) {
        fluid_recover_left = world_edit_capacity;
        return;
    }
    fluid_queue[(fluid_head + fluid_count++) % ARRAY_COUNT(fluid_queue)] =
        (FluidPosition){x,y,z,active_dimension};
}

static void enqueue_fluid_neighbors(int x, int y, int z)
{
    queue_fluid_cell(x, y, z);
    for (size_t i = 0; i < ARRAY_COUNT(fluid_neighbors); ++i)
        queue_fluid_cell(x + fluid_neighbors[i][0], y + fluid_neighbors[i][1], z + fluid_neighbors[i][2]);
}

static bool fluid_replaceable(unsigned block)
{
    return !block || block == S_SHORT_GRASS || block == S_TORCH ||
           (block >= S_WHEAT && block <= S_WHEAT + 7);
}

static unsigned spread_fluid(int x, int y, int z, unsigned base)
{
    if (y < world_max_y() && fluid_state(survival_block(x, y + 1, z), base)) return base + 8;
    unsigned step = base == S_LAVA && active_dimension != DIM_NETHER ? 2 : 1;
    unsigned level = 8;
    unsigned sources = 0;
    for (unsigned i = 0; i < 4; ++i) {
        int nx = x + fluid_neighbors[i][0], nz = z + fluid_neighbors[i][2];
        unsigned neighbor = survival_block(nx, y, nz);
        if (!fluid_state(neighbor, base)) continue;
        if (neighbor == base) ++sources;
        unsigned below = survival_block(nx, y - 1, nz);
        if (fluid_replaceable(below) || (fluid_state(below, base) && below != base) ||
            (base == S_LAVA && water_state(below))) continue;
        unsigned candidate = neighbor >= base + 8 ? step : neighbor - base + step;
        if (candidate < level) level = candidate;
    }
    if (base == S_WATER && sources >= 2) {
        unsigned below = survival_block(x, y - 1, z);
        if (below == S_WATER || survival_solid(below)) return S_WATER;
    }
    return level < 8 ? base + level : 0;
}

static unsigned next_fluid_state(int x, int y, int z, unsigned current)
{
    if (lava_state(current)) {
        for (unsigned i = 0; i < ARRAY_COUNT(fluid_neighbors); ++i) {
            if (i == 4) continue;
            if (water_state(survival_block(x + fluid_neighbors[i][0], y + fluid_neighbors[i][1],
                                           z + fluid_neighbors[i][2])))
                return current == S_LAVA ? S_OBSIDIAN : S_COBBLE;
        }
        return current == S_LAVA ? current : spread_fluid(x, y, z, S_LAVA);
    }
    if (water_state(current)) {
        if (y < world_max_y() && lava_state(survival_block(x, y + 1, z))) return S_STONE;
        return current == S_WATER ? current : spread_fluid(x, y, z, S_WATER);
    }
    if (!fluid_replaceable(current)) return current;
    unsigned water = active_dimension == DIM_NETHER ? 0 : spread_fluid(x, y, z, S_WATER);
    unsigned lava = spread_fluid(x, y, z, S_LAVA);
    if (water && lava) return lava == S_LAVA + 8 ? S_STONE : S_COBBLE;
    return water ? water : lava ? lava : current;
}

static void tick_survival_fluids(uint64_t now)
{
    static uint64_t next_tick;
    if (!fluid_bootstrapped) {
        fluid_bootstrapped = true;
        fluid_recover_left = world_edit_capacity;
    }
    if (now < next_tick || (!fluid_count && !fluid_recover_left)) return;
    next_tick = now + 75;
    unsigned previous = active_dimension;
    for (unsigned i = 0; i < 96 && fluid_recover_left && fluid_count < ARRAY_COUNT(fluid_queue) / 2; ++i) {
        WorldEdit edit = world_edits[fluid_recover_cursor++ % world_edit_capacity];
        --fluid_recover_left;
        if (edit.used && (water_state(edit.state) || lava_state(edit.state))) {
            active_dimension = edit.dimension;
            enqueue_fluid_neighbors(edit.x, edit.y, edit.z);
        }
    }
    uint64_t deadline = monotonic_ns() + 2200000;
    unsigned pending = fluid_count < 64 ? fluid_count : 64;
    for (unsigned i = 0; i < pending && monotonic_ns() < deadline; ++i) {
        FluidPosition p = fluid_queue[fluid_head];
        fluid_head = (fluid_head + 1) % ARRAY_COUNT(fluid_queue);
        --fluid_count;
        active_dimension = p.dimension;
        unsigned before = survival_block(p.x, p.y, p.z);
        unsigned after = next_fluid_state(p.x, p.y, p.z, before);
        if (after != before && store_world_edit(p.x, p.y, p.z, after, true))
            survival_block_packet(NULL, p.x, p.y, p.z, after);
    }
    active_dimension = previous;
}
#endif
