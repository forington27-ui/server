#ifndef PVP_SURVIVAL_GAME_H
#define PVP_SURVIVAL_GAME_H

typedef struct {
    unsigned width, height;
    uint16_t cells[9];
    SurvivalStack output;
} SurvivalRecipe;

static const SurvivalRecipe survival_recipes[] = {
    {1, 1, {I_LOG}, {I_PLANKS, 4}},
    {1, 2, {I_PLANKS, I_PLANKS}, {I_STICK, 4}},
    {2, 2, {I_PLANKS, I_PLANKS, I_PLANKS, I_PLANKS}, {I_TABLE, 1}},
    {1, 2, {I_COAL, I_STICK}, {I_TORCH, 4}},
    {3, 3, {I_PLANKS,I_PLANKS,I_PLANKS, 0,I_STICK,0, 0,I_STICK,0}, {I_WOOD_PICK, 1}},
    {3, 3, {I_COBBLE,I_COBBLE,I_COBBLE, 0,I_STICK,0, 0,I_STICK,0}, {I_STONE_PICK, 1}},
    {2, 3, {I_PLANKS,I_PLANKS, I_PLANKS,I_STICK, 0,I_STICK}, {I_WOOD_AXE, 1}},
    {2, 3, {I_COBBLE,I_COBBLE, I_COBBLE,I_STICK, 0,I_STICK}, {I_STONE_AXE, 1}},
    {1, 3, {I_PLANKS,I_PLANKS,I_STICK}, {I_WOOD_SWORD, 1}},
    {1, 3, {I_COBBLE,I_COBBLE,I_STICK}, {I_STONE_SWORD, 1}}
};

static bool survival_item_valid(unsigned item)
{
    return !item || placeable_state(item) || item == I_APPLE || item == I_COAL ||
        item == I_RAW_IRON || item == I_STICK || stack_limit(item) == 1;
}

static SurvivalStack *craft_grid(Client *c)
{
    return c->survival.crafting_table ? c->survival.table : c->survival.slots;
}

static SurvivalStack update_craft_result(Client *c)
{
    SurvivalStack *grid = craft_grid(c);
    unsigned side = c->survival.crafting_table ? 3 : 2;
    grid[0] = (SurvivalStack){0};
    for (size_t i = 0; i < ARRAY_COUNT(survival_recipes); ++i) {
        const SurvivalRecipe *recipe = &survival_recipes[i];
        if (recipe->width > side || recipe->height > side) continue;
        for (unsigned y = 0; y <= side - recipe->height; ++y)
            for (unsigned x = 0; x <= side - recipe->width; ++x) {
                for (unsigned mirror = 0; mirror < (recipe->width > 1 ? 2u : 1u); ++mirror) {
                    bool match = true;
                    for (unsigned j = 0; j < side * side; ++j) {
                        unsigned col = j % side, row = j / side, expected = 0;
                        if (col >= x && col < x + recipe->width && row >= y && row < y + recipe->height) {
                            unsigned local = mirror ? recipe->width - 1 - (col - x) : col - x;
                            expected = recipe->cells[(row - y) * recipe->width + local];
                        }
                        if (grid[1 + j].item != expected) { match = false; break; }
                    }
                    if (match) return grid[0] = recipe->output;
                }
            }
    }
    return grid[0];
}

static SurvivalStack *survival_slot(Client *c, unsigned index)
{
    if (!c->survival.crafting_table) return &c->survival.slots[index];
    return index < 10 ? &c->survival.table[index] : &c->survival.slots[index - 1];
}

static void take_craft_result(Client *c, bool shift)
{
    SurvivalStack output = update_craft_result(c);
    if (!output.count) return;
    SurvivalStack *cursor = &c->survival.cursor;
    if (shift) {
        if (!add_survival_item(c->survival.slots, output.item, output.count)) return;
    } else {
        if ((cursor->count && cursor->item != output.item) ||
            cursor->count + output.count > stack_limit(output.item)) return;
        *cursor = (SurvivalStack){output.item, (uint8_t)(cursor->count + output.count)};
    }
    SurvivalStack *grid = craft_grid(c);
    for (unsigned i = 1; i <= (c->survival.crafting_table ? 9u : 4u); ++i)
        if (grid[i].count) decrease_stack(&grid[i], 1);
}

static void survival_click(Client *c, Reader *r)
{
    uint32_t window = read_var(r);
    read_var(r); /* The client's predicted revision. */
    unsigned index = (unsigned)read_be(r, 2);
    unsigned button = (unsigned)read_be(r, 1);
    uint32_t action = read_var(r);
    if (r->bad || window != (c->survival.crafting_table ? 1u : 0u) || index >= SURVIVAL_SLOTS) {
        inventory(c);
        return;
    }
    if (index == 0) {
        if ((action == 0 && button <= 1) || action == 1) take_craft_result(c, action == 1);
    } else if (c->survival.crafting_table || index < 5 || (index >= 9 && index < 45)) {
        SurvivalStack *slot = survival_slot(c, index), *cursor = &c->survival.cursor;
        if (action == 2 && button <= 8) {
            SurvivalStack *hotbar = &c->survival.slots[36 + button];
            SurvivalStack value = *hotbar;
            *hotbar = *slot;
            *slot = value;
        } else if (action == 1 && slot->count) {
            bool source_hotbar = index >= (c->survival.crafting_table ? 37u : 36u);
            unsigned begin = source_hotbar ? 9 : 36;
            unsigned end = source_hotbar ? 36 : 45;
            for (unsigned n = begin; n < end && slot->count; ++n) {
                SurvivalStack *dest = &c->survival.slots[n];
                if (dest == slot || (dest->count && dest->item != slot->item)) continue;
                unsigned room = stack_limit(slot->item) - dest->count;
                unsigned amount = slot->count < room ? slot->count : room;
                if (!amount) continue;
                *dest = (SurvivalStack){slot->item, (uint8_t)(dest->count + amount)};
                decrease_stack(slot, amount);
            }
        } else if (action == 0 && button <= 1) {
            if (!cursor->count && button == 1 && slot->count) {
                *cursor = (SurvivalStack){slot->item, (uint8_t)((slot->count + 1) / 2)};
                decrease_stack(slot, cursor->count);
            } else if (!cursor->count || (slot->count && slot->item != cursor->item)) {
                SurvivalStack temporary = *cursor;
                *cursor = *slot;
                *slot = temporary;
            } else {
                unsigned room = stack_limit(cursor->item) - slot->count;
                unsigned amount = button == 1 ? 1 : cursor->count;
                if (amount > room) amount = room;
                if (amount) {
                    *slot = (SurvivalStack){cursor->item, (uint8_t)(slot->count + amount)};
                    decrease_stack(cursor, amount);
                }
            }
        }
    }
    update_craft_result(c);
    inventory(c);
    equipment(NULL, c);
}

static void return_survival_cursor(Client *c)
{
    SurvivalStack *cursor = &c->survival.cursor;
    if (cursor->count && add_survival_item(c->survival.slots, cursor->item, cursor->count)) {
        *cursor = (SurvivalStack){0};
        inventory(c);
    }
}

static void close_craft_table(Client *c, bool notify_client)
{
    if (!c->survival.crafting_table) return;
    if (notify_client) {
        Packet p = {.data = {CB_CLOSE_WINDOW, 1}, .len = 2};
        send_packet(c, &p);
    }
    for (unsigned i = 1; i <= 9; ++i) {
        SurvivalStack *slot = &c->survival.table[i];
        if (slot->count && add_survival_item(c->survival.slots, slot->item, slot->count))
            *slot = (SurvivalStack){0};
    }
    c->survival.crafting_table = false;
    update_craft_result(c);
    return_survival_cursor(c);
    inventory(c);
}

static void open_craft_table(Client *c, int x, int y, int z)
{
    if (c->survival.crafting_table) return;
    c->survival.crafting_table = true;
    c->survival.table_x = x;
    c->survival.table_y = y;
    c->survival.table_z = z;
    Packet p = {.data = {CB_OPEN_SCREEN, 1, 12, 8}, .len = 4};
    const char title[] = "Crafting";
    be(&p, sizeof(title) - 1, 2);
    bytes(&p, title, sizeof(title) - 1);
    send_packet(c, &p);
    update_craft_result(c);
    inventory(c);
}

static void survival_spawn(Client *c)
{
    c->x = 0.5;
    c->z = 0.5;
    int y = surface_height(0, 0) + 1;
    while (y + 1 < WORLD_MAX_Y && (survival_block(0, y, 0) || survival_block(0, y + 1, 0))) ++y;
    c->y = y;
    c->survival.fall_top = c->y;
    c->grounded = true;
}

static bool player_file_name(const Client *c, char *out, size_t n)
{
    int length = snprintf(out, n, "%s.%s.player", world_path, c->name);
    return length >= 0 && (size_t)length < n;
}

static void save_survival_player(const Client *c)
{
    char path[1024], temp[1040];
    if (!player_file_name(c, path, sizeof(path))) return;
    snprintf(temp, sizeof(temp), "%s.XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd < 0) goto failed;
    FILE *file = fdopen(fd, "w");
    if (!file) {
        close(fd);
        unlink(temp);
        goto failed;
    }
    bool ok = fprintf(file, "CPLAYER1 %.17g %.17g %.17g %.5g %u\n",
        c->x, c->y, c->z, c->health, c->survival.food) > 0;
    for (unsigned i = 1; i < SURVIVAL_SLOTS && ok; ++i)
        ok = fprintf(file, "%u %u\n", c->survival.slots[i].item, c->survival.slots[i].count) > 0;
    for (unsigned i = 1; i <= 9 && ok; ++i)
        ok = fprintf(file, "%u %u\n", c->survival.table[i].item, c->survival.table[i].count) > 0;
    if (ok) ok = fprintf(file, "%u %u\n", c->survival.cursor.item, c->survival.cursor.count) > 0;
    if (fclose(file)) ok = false;
    if (ok && rename(temp, path) == 0) return;
    unlink(temp);
failed:
    fprintf(stderr, "Could not save survival inventory for %s\n", c->name);
}

static bool read_saved_stack(FILE *file, SurvivalStack *stack)
{
    unsigned item, count;
    if (fscanf(file, "%u %u", &item, &count) != 2 ||
        !survival_item_valid(item) || (item == 0) != (count == 0) || count > stack_limit(item)) return false;
    *stack = (SurvivalStack){(uint16_t)item, (uint8_t)count};
    return true;
}

static bool survival_solid(unsigned block)
{
    return block && block != S_TORCH && block != S_WATER;
}

static bool survival_body_clear(double x, double y, double z, bool sneaking)
{
    for (int bx = (int)floor(x - 0.29); bx <= (int)floor(x + 0.29); ++bx)
        for (int by = (int)floor(y + 0.015); by <= (int)floor(y + (sneaking ? 1.48 : 1.78)); ++by)
            for (int bz = (int)floor(z - 0.29); bz <= (int)floor(z + 0.29); ++bz)
                if (survival_solid(survival_block(bx, by, bz))) return false;
    return true;
}

static void load_survival_player(Client *c)
{
    c->health = 20;
    c->survival.food = 20;
    survival_spawn(c);
    char path[1024];
    if (!player_file_name(c, path, sizeof(path))) return;
    FILE *file = fopen(path, "r");
    if (!file) return;
    double x, y, z;
    float health;
    unsigned food;
    SurvivalStack slots[SURVIVAL_SLOTS] = {{0}}, table[10] = {{0}}, cursor = {0};
    bool ok = fscanf(file, "CPLAYER1 %lf %lf %lf %f %u", &x, &y, &z, &health, &food) == 5 &&
        isfinite(x) && isfinite(y) && isfinite(z) && fabs(x) <= SURVIVAL_LIMIT &&
        fabs(z) <= SURVIVAL_LIMIT && y >= WORLD_MIN_Y && y <= WORLD_MAX_Y &&
        isfinite(health) && health > 0 && health <= 20 && food <= 20;
    for (unsigned i = 1; i < SURVIVAL_SLOTS && ok; ++i) ok = read_saved_stack(file, &slots[i]);
    for (unsigned i = 1; i <= 9 && ok; ++i) ok = read_saved_stack(file, &table[i]);
    if (ok) ok = read_saved_stack(file, &cursor);
    fclose(file);
    if (!ok) {
        fprintf(stderr, "Invalid survival save for %s\n", c->name);
        return;
    }
    memcpy(c->survival.slots, slots, sizeof(slots));
    memcpy(c->survival.table, table, sizeof(table));
    c->survival.cursor = cursor;
    c->health = health;
    c->survival.food = food;
    if (survival_body_clear(x, y, z, false)) {
        c->x = x; c->y = y; c->z = z; c->survival.fall_top = y;
    }
    update_craft_result(c);
}

static void survival_death(Client *c, uint64_t now)
{
    close_craft_table(c, true);
    c->survival.digging = false;
    c->survival.food = 20;
    c->survival.exertion = 0;
    survival_spawn(c);
    set_health(c, 20);
    teleport(c, now);
    c->moved = true;
    send_chunks(c);
    message(c, "You returned to spawn. Your inventory was kept.", false);
}

static bool survival_move(Client *c, double x, double y, double z, double distance, bool grounded,
                          uint64_t now)
{
    if (fabs(x) > SURVIVAL_LIMIT || fabs(z) > SURVIVAL_LIMIT || y < WORLD_MIN_Y ||
        y > WORLD_MAX_Y || fabs(y - c->y) > 5.0 || distance > c->move_budget ||
        !survival_body_clear(x, y, z, c->sneaking)) {
        teleport(c, now);
        return false;
    }
    if (distance >= 0.12) c->survival.exertion += c->sprinting ? 2 : 1;
    if (survival_block((int)floor(x), (int)floor(y + 0.05), (int)floor(z)) == S_WATER) {
        c->survival.fall_top = y;
        return true;
    }
    if (grounded) {
        double fall = floor(c->survival.fall_top - y - 3 + 0.999999);
        c->survival.fall_top = y;
        if (fall >= c->health) {
            survival_death(c, now);
            return false;
        }
        if (fall > 0) set_health(c, c->health - (float)fall);
    } else {
        c->survival.fall_top = fmax(c->survival.fall_top, y);
    }
    return true;
}

static void survival_time(Client *c, uint64_t now)
{
    uint64_t age = (now - world_started_at) / TICK_MS;
    Packet p = {.data = {CB_TIME}, .len = 1};
    be(&p, age, 8);
    be(&p, (age + 1000) % 24000, 8);
    u8(&p, 1);
    send_packet(c, &p);
}

static bool survival_can_reach(const Client *c, int x, int y, int z)
{
    double dx = x + 0.5 - c->x, dy = y + 0.5 - (c->y + 1.62), dz = z + 0.5 - c->z;
    return !c->pending_teleport && world_coordinates(x, y, z) && dx * dx + dy * dy + dz * dz <= 5.25 * 5.25;
}

static void survival_stop_eating(Client *c)
{
    if (!c->eating) return;
    c->eating = false;
    active_item(c);
}

static void survival_tick(Client *c, uint64_t now)
{
    send_chunks(c);
    if (c->eating && now >= c->survival.next_meal) {
        SurvivalStack *held = &c->survival.slots[36 + c->slot];
        if (held->item == I_APPLE && c->survival.food < 20) {
            decrease_stack(held, 1);
            c->survival.food = c->survival.food >= 16 ? 20 : c->survival.food + 4;
            entity_status(c, 9);
            set_health(c, c->health);
            inventory(c);
            equipment(NULL, c);
        }
        survival_stop_eating(c);
    }
    if (c->survival.crafting_table &&
        (!survival_can_reach(c, c->survival.table_x, c->survival.table_y, c->survival.table_z) ||
         survival_block(c->survival.table_x, c->survival.table_y, c->survival.table_z) != S_TABLE))
        close_craft_table(c, true);
    if (now >= c->survival.last_time_sync) {
        survival_time(c, now);
        c->survival.last_time_sync = now + 2000;
    }
    if (now >= c->survival.next_food_tick) {
        c->survival.next_food_tick = now + 4000;
        float health = c->health;
        unsigned food = c->survival.food;
        if (food && c->survival.exertion >= 240) {
            c->survival.exertion -= 240;
            --c->survival.food;
        }
        if (!c->survival.food && health > 1) health = fmaxf(1, health - 1);
        else if (c->survival.food >= 18 && health < 20) {
            health = fminf(20, health + 1);
            c->survival.exertion += 20;
        }
        if (health != c->health || food != c->survival.food) set_health(c, health);
    }
    if (now >= c->survival.next_save) {
        c->survival.next_save = now + 15000;
        save_survival_player(c);
    }
}

static void survival_use_held(Client *c, uint64_t now)
{
    SurvivalStack *held = &c->survival.slots[36 + c->slot];
    if (held->item != I_APPLE || c->survival.food >= 20 || c->eating || c->pending_teleport) return;
    c->eating = true;
    c->survival.next_meal = now + 1600;
    active_item(c);
}

static uint64_t block_break_time(unsigned state, unsigned tool)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK;
    bool axe = tool == I_WOOD_AXE || tool == I_STONE_AXE;
    switch (state) {
    case S_STONE: case S_COBBLE: case S_COAL_ORE: case S_IRON_ORE:
        return pick ? (tool == I_STONE_PICK ? 250 : 450) : 2400;
    case S_LOG: case S_PLANKS: case S_TABLE: return axe ? 220 : 850;
    case S_TORCH: return 0;
    default: return 120;
    }
}

static unsigned mined_item(unsigned state, unsigned tool, int x, int y, int z)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK;
    switch (state) {
    case S_STONE: case S_COBBLE: return pick ? I_COBBLE : 0;
    case S_COAL_ORE: return pick ? I_COAL : 0;
    case S_IRON_ORE: return tool == I_STONE_PICK ? I_RAW_IRON : 0;
    case S_GRASS: case S_DIRT: return I_DIRT;
    case S_LOG: return I_LOG;
    case S_PLANKS: return I_PLANKS;
    case S_SAND: return I_SAND;
    case S_TABLE: return I_TABLE;
    case S_TORCH: return I_TORCH;
    case S_LEAVES: return world_hash(x, y, z) % 20 == 0 ? I_APPLE : I_STICK;
    default: return 0;
    }
}

static uint64_t block_position(int x, int y, int z)
{
    return ((uint64_t)((uint32_t)x & 0x3ffffff) << 38) |
           ((uint64_t)((uint32_t)z & 0x3ffffff) << 12) | ((uint32_t)y & 0xfff);
}

static void survival_block_packet(Client *viewer, int x, int y, int z, unsigned state)
{
    Packet p = {.data = {CB_BLOCK_UPDATE}, .len = 1};
    be(&p, block_position(x, y, z), 8);
    var(&p, state);
    if (viewer) send_packet(viewer, &p);
    else {
        survival_lighting_changed(x, z);
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *c = &clients[i];
            int dx = floor_div(x, 16) - c->survival.chunk_x;
            int dz = floor_div(z, 16) - c->survival.chunk_z;
            if (playing(c) && c->survival.chunks_sent && abs(dx) <= survival_view_distance &&
                abs(dz) <= survival_view_distance &&
                c->survival.chunk_state[chunk_window_index(dx, dz)] != CHUNK_WAITING) send_packet(c, &p);
        }
    }
}

static bool place_in_player(int x, int y, int z)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        const Client *other = &clients[i];
        if (playing(other) && other->x + 0.3 > x && other->x - 0.3 < x + 1 &&
            other->z + 0.3 > z && other->z - 0.3 < z + 1 &&
            other->y + (other->sneaking ? 1.5 : 1.8) > y && other->y < y + 1) return true;
    }
    return false;
}

static void survival_edit(Client *c, uint32_t packet, uint32_t action, unsigned face,
                          int x, int y, int z, uint64_t now)
{
    if (!survival_can_reach(c, x, y, z)) return;
    unsigned state = survival_block(x, y, z);
    SurvivalStack *held = &c->survival.slots[36 + c->slot];
    if (packet == SB_USE_ON && action == 0 && face < 6 && state) {
        if (state == S_TABLE && !c->sneaking) {
            open_craft_table(c, x, y, z);
            return;
        }
        static const int normals[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};
        x += normals[face][0]; y += normals[face][1]; z += normals[face][2];
        if (!world_coordinates(x, y, z)) return;
        state = survival_block(x, y, z);
        unsigned block = placeable_state(held->item);
        bool torch_supported = block != S_TORCH || (face == 1 && survival_solid(survival_block(x, y - 1, z)));
        if (block && (state == 0 || (state == S_WATER && block != S_TORCH)) &&
            torch_supported && now >= c->survival.next_edit &&
            !place_in_player(x, y, z) && store_world_edit(x, y, z, block, true)) {
            decrease_stack(held, 1);
            c->survival.next_edit = now + 75;
            survival_block_packet(NULL, x, y, z, block);
            inventory(c);
            equipment(NULL, c);
            return;
        }
    } else if (packet == SB_DIG) {
        if (action == 1) c->survival.digging = false;
        uint64_t required = block_break_time(state, held->item);
        if (action == 0) {
            c->survival.digging = true;
            c->survival.dig_x = x; c->survival.dig_y = y; c->survival.dig_z = z;
            c->survival.dig_state = state; c->survival.dig_at = now;
        }
        if ((action == 2 || (action == 0 && !required)) && c->survival.digging &&
            c->survival.dig_x == x && c->survival.dig_y == y && c->survival.dig_z == z &&
            c->survival.dig_state == state && state && state != S_BEDROCK && state != S_WATER &&
            now - c->survival.dig_at >= required && now >= c->survival.next_edit) {
            c->survival.digging = false;
            SurvivalStack result[SURVIVAL_SLOTS];
            memcpy(result, c->survival.slots, sizeof(result));
            unsigned drop = mined_item(state, held->item, x, y, z);
            if ((!drop || add_survival_item(result, drop, 1)) && store_world_edit(x, y, z, 0, true)) {
                memcpy(c->survival.slots, result, sizeof(result));
                c->survival.next_edit = now + 100;
                survival_block_packet(NULL, x, y, z, 0);
                inventory(c);
                equipment(NULL, c);
                return;
            }
        }
    }
    survival_block_packet(c, x, y, z, state);
    if (packet == SB_USE_ON) inventory(c);
}

#endif
