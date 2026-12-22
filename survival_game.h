#ifndef PVP_SURVIVAL_GAME_H
#define PVP_SURVIVAL_GAME_H

typedef struct {
    unsigned width, height;
    uint16_t cells[9];
    SurvivalStack output;
} SurvivalRecipe;

typedef struct {
    uint32_t id, viewers, owner;
    SurvivalStack stack;
    double x, y, z;
    uint64_t pick_up_at, expires_at;
} SurvivalDrop;

static SurvivalDrop survival_drops[128];

static bool survival_solid(unsigned block);
static WorldContainer *world_containers;
static bool save_world_container(const WorldContainer *container);
static void sync_world_container(const WorldContainer *container);

static unsigned furnace_fuel(unsigned item)
{
    return item == I_COAL ? 8 : item == I_LOG || item == I_PLANKS ? 1 : 0;
}

static unsigned smelt_result(unsigned item)
{
    return item == I_RAW_IRON ? I_IRON : item == I_MUTTON ? I_COOKED_MUTTON : 0;
}

static bool survival_drop_stack(Client *c, SurvivalStack *stack, unsigned count, uint64_t now)
{
    if (!count || count > stack->count || c->pending_teleport) return false;
    for (size_t i = 0; i < ARRAY_COUNT(survival_drops); ++i) {
        SurvivalDrop *drop = &survival_drops[i];
        if (drop->id) continue;
        double yaw = c->yaw / DEGREES_PER_RADIAN;
        double x = c->x - sin(yaw) * 1.55, z = c->z + cos(yaw) * 1.55;
        int bx = (int)floor(x), bz = (int)floor(z), by = (int)floor(c->y + 0.4);
        if (survival_solid(survival_block(bx, by, bz))) {
            x = c->x;
            z = c->z;
            bx = (int)floor(x);
            bz = (int)floor(z);
        }
        while (by > WORLD_MIN_Y + 1 && !survival_solid(survival_block(bx, by - 1, bz))) --by;
        *drop = (SurvivalDrop){.id = ++next_entity_id, .owner = c->id, .stack = {stack->item, (uint8_t)count},
            .x = x, .y = by + 0.1, .z = z, .pick_up_at = now + 650, .expires_at = now + 300000};
        decrease_stack(stack, count);
        return true;
    }
    message(c, "There are too many dropped items. Pick some up first.", false);
    return false;
}

static void show_survival_drop(Client *viewer, const SurvivalDrop *drop)
{
    Packet p = {.data = {CB_SPAWN}, .len = 1};
    var(&p, drop->id);
    be(&p, UINT64_C(0x4000), 8);
    be(&p, UINT64_C(0x8000000000000000) | drop->id, 8);
    var(&p, 70); /* Item entity. */
    f64(&p, drop->x);
    f64(&p, drop->y);
    f64(&p, drop->z);
    be(&p, 0, 4); /* Velocity and three angles. */
    var(&p, 0);
    send_packet(viewer, &p);
    p.len = 1;
    p.data[0] = CB_METADATA;
    var(&p, drop->id);
    u8(&p, 5);
    var(&p, 8); /* No gravity. */
    u8(&p, 1);
    u8(&p, 8);
    var(&p, 7); /* Item stack. */
    write_survival_stack(&p, drop->stack);
    u8(&p, 255);
    send_packet(viewer, &p);
}

static void clear_drop_visibility(const Client *c)
{
    uint32_t bit = UINT32_C(1) << (c - clients);
    for (size_t i = 0; i < ARRAY_COUNT(survival_drops); ++i)
        survival_drops[i].viewers &= ~bit;
}

static void tick_survival_drops(uint64_t now)
{
    for (size_t i = 0; i < ARRAY_COUNT(survival_drops); ++i) {
        SurvivalDrop *drop = &survival_drops[i];
        if (!drop->id) continue;
        Client *collector = NULL;
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            Client *c = &clients[j];
            if (!playing(c) || c->pending_teleport) continue;
            double dx = c->x - drop->x, dz = c->z - drop->z;
            if (now >= drop->pick_up_at + (c->id == drop->owner ? 800 : 0) && now < drop->expires_at &&
                dx * dx + dz * dz < 1.0 && fabs(c->y - drop->y) < 1.05 &&
                add_survival_item(c->survival.slots, drop->stack.item, drop->stack.count)) {
                collector = c;
                inventory(c);
                equipment(NULL, c);
                break;
            }
        }
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            Client *c = &clients[j];
            if (!playing(c)) continue;
            uint32_t bit = UINT32_C(1) << j;
            bool visible = !collector && now < drop->expires_at &&
                           fabs(c->x - drop->x) < 32 && fabs(c->z - drop->z) < 32;
            if (visible && !(drop->viewers & bit)) {
                show_survival_drop(c, drop);
                drop->viewers |= bit;
            } else if (!visible && (drop->viewers & bit)) {
                Packet p = {.data = {CB_COLLECT}, .len = 1};
                if (collector) {
                    var(&p, drop->id);
                    var(&p, collector->id);
                    var(&p, drop->stack.count);
                    send_packet(c, &p);
                }
                p.data[0] = CB_REMOVE;
                p.len = 1;
                var(&p, 1);
                var(&p, drop->id);
                send_packet(c, &p);
                drop->viewers &= ~bit;
            }
        }
        if (collector || now >= drop->expires_at) drop->id = 0;
    }
}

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
    {1, 3, {I_COBBLE,I_COBBLE,I_STICK}, {I_STONE_SWORD, 1}},
    {3, 3, {I_PLANKS,I_PLANKS,I_PLANKS, I_PLANKS,0,I_PLANKS, I_PLANKS,I_PLANKS,I_PLANKS}, {I_CHEST, 1}},
    {3, 3, {I_COBBLE,I_COBBLE,I_COBBLE, I_COBBLE,0,I_COBBLE, I_COBBLE,I_COBBLE,I_COBBLE}, {I_FURNACE, 1}},
    {3, 3, {I_IRON,I_IRON,I_IRON, 0,I_STICK,0, 0,I_STICK,0}, {I_IRON_PICK, 1}},
    {2, 3, {I_IRON,I_IRON, I_IRON,I_STICK, 0,I_STICK}, {I_IRON_AXE, 1}},
    {1, 3, {I_IRON,I_IRON,I_STICK}, {I_IRON_SWORD, 1}},
    {2, 3, {I_COBBLE,I_COBBLE, 0,I_STICK, 0,I_STICK}, {I_HOE, 1}},
    {3, 1, {I_WHEAT,I_WHEAT,I_WHEAT}, {I_BREAD, 1}},
    {2, 2, {I_STRING,I_STRING,I_STRING,I_STRING}, {I_WOOL, 1}},
    {3, 2, {I_WOOL,I_WOOL,I_WOOL, I_PLANKS,I_PLANKS,I_PLANKS}, {I_BED, 1}},
    {3, 2, {I_IRON,I_IRON,I_IRON, I_IRON,0,I_IRON}, {I_IRON_HELMET, 1}},
    {3, 3, {I_IRON,0,I_IRON, I_IRON,I_IRON,I_IRON, I_IRON,I_IRON,I_IRON}, {I_IRON_CHEST, 1}},
    {3, 3, {I_IRON,I_IRON,I_IRON, I_IRON,0,I_IRON, I_IRON,0,I_IRON}, {I_IRON_LEGS, 1}},
    {3, 2, {I_IRON,0,I_IRON, I_IRON,0,I_IRON}, {I_IRON_BOOTS, 1}}
};

static bool survival_item_valid(unsigned item)
{
    return !item || placeable_state(item) || item == I_APPLE || item == I_COAL ||
        item == I_RAW_IRON || item == I_IRON || item == I_STICK || item == I_SEEDS ||
        item == I_WHEAT || item == I_BREAD || item == I_STRING || item == I_MUTTON ||
        item == I_COOKED_MUTTON || item == I_ROTTEN_FLESH || stack_limit(item) == 1;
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

static bool take_craft_result(Client *c, bool shift)
{
    SurvivalStack output = update_craft_result(c);
    if (!output.count) return false;
    SurvivalStack *cursor = &c->survival.cursor;
    if (shift) {
        if (!add_survival_item(c->survival.slots, output.item, output.count)) return false;
    } else {
        if ((cursor->count && cursor->item != output.item) ||
            cursor->count + output.count > stack_limit(output.item)) return false;
        *cursor = (SurvivalStack){output.item, (uint8_t)(cursor->count + output.count)};
    }
    SurvivalStack *grid = craft_grid(c);
    for (unsigned i = 1; i <= (c->survival.crafting_table ? 9u : 4u); ++i)
        if (grid[i].count) decrease_stack(&grid[i], 1);
    return true;
}

static void skip_hashed_slot(Reader *r)
{
    uint64_t exists = read_be(r, 1);
    if (!exists) return;
    read_var(r);
    read_var(r);
    uint32_t count = read_var(r);
    if (exists != 1 || count > 128) { r->bad = true; return; }
    for (uint32_t i = 0; i < count && !r->bad; ++i) {
        read_var(r);
        read_be(r, 4);
    }
    count = read_var(r);
    if (count > 128) { r->bad = true; return; }
    for (uint32_t i = 0; i < count && !r->bad; ++i) read_var(r);
}

static bool usable_slot(int index)
{
    return index > 0 && index < SURVIVAL_SLOTS;
}

static bool accepts_armor(const Client *c, unsigned index, unsigned item)
{
    static const unsigned armor[] = {I_IRON_HELMET, I_IRON_CHEST, I_IRON_LEGS, I_IRON_BOOTS};
    return c->survival.crafting_table || index < 5 || index > 8 || !item || item == armor[index - 5];
}

static unsigned put_in_slot(SurvivalStack *slot, SurvivalStack *from, unsigned amount)
{
    if (slot == from || !from->count || (slot->count && slot->item != from->item)) return 0;
    unsigned room = stack_limit(from->item) - slot->count;
    if (amount > room) amount = room;
    if (amount > from->count) amount = from->count;
    if (!amount) return 0;
    *slot = (SurvivalStack){from->item, (uint8_t)(slot->count + amount)};
    decrease_stack(from, amount);
    return amount;
}

static bool container_accepts(const WorldContainer *container, unsigned index, unsigned item)
{
    if (container->block != S_FURNACE || index >= 3) return true;
    return index == 0 ? smelt_result(item) != 0 : index == 1 && furnace_fuel(item);
}

static void container_click(Client *c, int index, unsigned button, unsigned action)
{
    WorldContainer *container = c->survival.container;
    unsigned size = survival_menu_size(c);
    if (index < 0 || (unsigned)index >= size + 36) { inventory(c); return; }
    SurvivalStack *slot = survival_slot(c, (unsigned)index), *cursor = &c->survival.cursor;
    SurvivalStack prev_cursor = *cursor, prev_storage[27], prev_items[SURVIVAL_SLOTS];
    memcpy(prev_storage, container->slots, sizeof(prev_storage));
    memcpy(prev_items, c->survival.slots, sizeof(prev_items));
    bool output = container->block == S_FURNACE && index == 2;
    if (action == 0 && button <= 1) {
        if (output) put_in_slot(cursor, slot, slot->count);
        else if (!cursor->count && button == 1 && slot->count)
            put_in_slot(cursor, slot, (slot->count + 1) / 2);
        else if (!cursor->count || container_accepts(container, (unsigned)index, cursor->item)) {
            if (!cursor->count || (slot->count && slot->item != cursor->item)) {
                SurvivalStack previous = *slot;
                *slot = *cursor;
                *cursor = previous;
            } else put_in_slot(slot, cursor, button ? 1 : cursor->count);
        }
    } else if (action == 1 && slot->count) {
        if ((unsigned)index < size) {
            if (add_survival_item(c->survival.slots, slot->item, slot->count)) *slot = (SurvivalStack){0};
        } else {
            for (unsigned phase = 0; phase < 2; ++phase)
                for (unsigned i = 0; i < size && slot->count; ++i) {
                    SurvivalStack *dest = &container->slots[i];
                    if ((dest->count == 0) == (phase == 1) && container_accepts(container, i, slot->item))
                        put_in_slot(dest, slot, slot->count);
                }
        }
    } else if (action == 2 && button <= 8 && !output) {
        SurvivalStack *hotbar = &c->survival.slots[36 + button];
        if (!hotbar->count || container_accepts(container, (unsigned)index, hotbar->item)) {
            SurvivalStack previous = *slot;
            *slot = *hotbar;
            *hotbar = previous;
        }
    }
    if (memcmp(container->slots, prev_storage, sizeof(prev_storage))) {
        if (save_world_container(container)) {
            sync_world_container(container);
            equipment(NULL, c);
            return;
        }
        memcpy(container->slots, prev_storage, sizeof(prev_storage));
        memcpy(c->survival.slots, prev_items, sizeof(prev_items));
        *cursor = prev_cursor;
        message(c, "The container could not be saved.", false);
    }
    inventory(c);
    equipment(NULL, c);
}

static bool survival_drag(Client *c, int index, unsigned button)
{
    SurvivalStack *cursor = &c->survival.cursor;
    unsigned phase = button & 3, kind = (button >> 2) + 1;
    if (kind > 2 || !cursor->count) return false;
    if (phase == 0 && index == -999) {
        c->survival.drag_kind = kind;
        c->survival.drag_slots = 0;
        return true;
    }
    if (kind != c->survival.drag_kind) return false;
    if (phase == 1) {
        if (usable_slot(index)) {
            SurvivalStack *slot = survival_slot(c, (unsigned)index);
            if (accepts_armor(c, (unsigned)index, cursor->item) &&
                (!slot->count || (slot->item == cursor->item && slot->count < stack_limit(slot->item))))
                c->survival.drag_slots |= UINT64_C(1) << index;
        }
        return true;
    }
    if (phase == 2 && index == -999) {
        uint64_t slots = c->survival.drag_slots;
        unsigned count = 0;
        for (uint64_t remaining = slots; remaining; remaining &= remaining - 1) ++count;
        unsigned per_slot = kind == 1 && count ? cursor->count / count : 1;
        for (unsigned i = 1; i < SURVIVAL_SLOTS && cursor->count; ++i)
            if ((slots >> i) & 1) put_in_slot(survival_slot(c, i), cursor, per_slot);
    }
    return false;
}

static void survival_click(Client *c, Reader *r, uint64_t now)
{
    uint32_t window = read_var(r);
    read_var(r); /* The client's predicted revision. */
    int index = (int16_t)read_be(r, 2);
    unsigned button = (unsigned)read_be(r, 1);
    uint32_t action = read_var(r);
    uint32_t changed = read_var(r);
    unsigned menu = survival_menu_size(c);
    if (changed > (menu ? menu + 36 : SURVIVAL_SLOTS)) r->bad = true;
    for (uint32_t i = 0; i < changed && !r->bad; ++i) {
        read_be(r, 2);
        skip_hashed_slot(r);
    }
    skip_hashed_slot(r);
    if (!done(r) || window != (menu ? 1u : 0u)) {
        c->survival.drag_kind = 0;
        inventory(c);
        return;
    }
    if (c->survival.container) { container_click(c, index, button, action); return; }
    if (action == 5 && survival_drag(c, index, button)) return;
    c->survival.drag_kind = 0;
    SurvivalStack *cursor = &c->survival.cursor;
    if (index == 0) {
        if (action == 0 && button <= 1) take_craft_result(c, false);
        if (action == 1) while (take_craft_result(c, true)) {}
    } else if (index == -999 && action == 0 && button <= 1) {
        survival_drop_stack(c, cursor, button ? 1 : cursor->count, now);
    } else if (usable_slot(index)) {
        SurvivalStack *slot = survival_slot(c, (unsigned)index);
        if (action == 2 && (button <= 8 || button == 40)) {
            SurvivalStack *hotbar = &c->survival.slots[button == 40 ? 45 : 36 + button];
            if (accepts_armor(c, (unsigned)index, hotbar->item)) {
                SurvivalStack value = *hotbar;
                *hotbar = *slot;
                *slot = value;
            }
        } else if (action == 1 && slot->count) {
            if (!c->survival.crafting_table && index >= 9)
                for (unsigned i = 5; i <= 8; ++i)
                    if (!c->survival.slots[i].count && accepts_armor(c, i, slot->item))
                        put_in_slot(&c->survival.slots[i], slot, 1);
            bool source_hotbar = index >= (c->survival.crafting_table ? 37 : 36);
            unsigned begin = source_hotbar ? 9 : 36, end = source_hotbar ? 36 : 45;
            for (unsigned phase = 0; phase < 2; ++phase)
                for (unsigned n = begin; n < end && slot->count; ++n) {
                    SurvivalStack *dest = &c->survival.slots[n];
                    if ((dest->count == 0) == (phase == 1)) put_in_slot(dest, slot, slot->count);
                }
        } else if (action == 4 && button <= 1) {
            survival_drop_stack(c, slot, button ? slot->count : 1, now);
        } else if (action == 6 && cursor->count) {
            for (unsigned i = 1; i < SURVIVAL_SLOTS && cursor->count < stack_limit(cursor->item); ++i)
                if (usable_slot((int)i)) {
                    SurvivalStack *from = survival_slot(c, i);
                    if (from->item == cursor->item) put_in_slot(cursor, from, from->count);
                }
        } else if (action == 0 && button <= 1 && accepts_armor(c, (unsigned)index, cursor->item)) {
            if (!cursor->count && button == 1 && slot->count) {
                *cursor = (SurvivalStack){slot->item, (uint8_t)((slot->count + 1) / 2)};
                decrease_stack(slot, cursor->count);
            } else if (!cursor->count || (slot->count && slot->item != cursor->item)) {
                SurvivalStack temporary = *cursor;
                *cursor = *slot;
                *slot = temporary;
            } else {
                put_in_slot(slot, cursor, button == 1 ? 1 : cursor->count);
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

static void close_personal_crafting(Client *c, uint64_t now)
{
    c->survival.drag_kind = 0;
    for (unsigned i = 1; i <= 4; ++i) {
        SurvivalStack *slot = &c->survival.slots[i];
        if (slot->count && add_survival_item(c->survival.slots, slot->item, slot->count))
            *slot = (SurvivalStack){0};
        else if (slot->count) survival_drop_stack(c, slot, slot->count, now);
    }
    return_survival_cursor(c);
    if (c->survival.cursor.count)
        survival_drop_stack(c, &c->survival.cursor, c->survival.cursor.count, now);
    update_craft_result(c);
    inventory(c);
}

static void close_craft_table(Client *c, bool notify_client)
{
    if (!c->survival.crafting_table) return;
    c->survival.drag_kind = 0;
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

static void close_survival_menu(Client *c, bool notify_client)
{
    if (!c->survival.container) {
        close_craft_table(c, notify_client);
        return;
    }
    if (notify_client) {
        Packet p = {.data = {CB_CLOSE_WINDOW, 1}, .len = 2};
        send_packet(c, &p);
    }
    c->survival.container = NULL;
    c->survival.drag_kind = 0;
    return_survival_cursor(c);
    update_craft_result(c);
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
    while (y + 1 < WORLD_MAX_Y &&
           (survival_solid(survival_block(0, y, 0)) || survival_solid(survival_block(0, y + 1, 0)))) ++y;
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
    if (ok && c->survival.has_home)
        ok = fprintf(file, "HOME %.17g %.17g %.17g\n",
                     c->survival.home_x, c->survival.home_y, c->survival.home_z) > 0;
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

static void container_path(const WorldContainer *container, char path[1100])
{
    snprintf(path, 1100, "%s.%d_%d_%d.container", world_path, container->x, container->y, container->z);
}

static bool save_world_container(const WorldContainer *container)
{
    char path[1100], temporary[1110];
    container_path(container, path);
    snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path);
    int fd = mkstemp(temporary);
    if (fd < 0) return false;
    FILE *file = fdopen(fd, "w");
    if (!file) { close(fd); unlink(temporary); return false; }
    bool ok = fprintf(file, "CCONTAINER1 %u %u\n", container->block, container->fuel) > 0;
    for (unsigned i = 0; i < ARRAY_COUNT(container->slots) && ok; ++i)
        ok = fprintf(file, "%u %u\n", container->slots[i].item, container->slots[i].count) > 0;
    if (fclose(file)) ok = false;
    if (ok && rename(temporary, path) == 0) return true;
    unlink(temporary);
    return false;
}

static WorldContainer *world_container(int x, int y, int z, unsigned block)
{
    for (WorldContainer *entry = world_containers; entry; entry = entry->next)
        if (entry->x == x && entry->y == y && entry->z == z) return entry;
    WorldContainer *entry = calloc(1, sizeof(*entry));
    if (!entry) return NULL;
    *entry = (WorldContainer){.x = x, .y = y, .z = z, .block = block, .next = world_containers};
    char path[1100];
    container_path(entry, path);
    FILE *file = fopen(path, "r");
    if (file) {
        unsigned saved_block;
        bool ok = fscanf(file, "CCONTAINER1 %u %u", &saved_block, &entry->fuel) == 2 &&
                  saved_block == block && entry->fuel <= 8;
        for (unsigned i = 0; i < ARRAY_COUNT(entry->slots) && ok; ++i)
            ok = read_saved_stack(file, &entry->slots[i]);
        fclose(file);
        if (!ok) { free(entry); return NULL; }
    } else if (errno != ENOENT) { free(entry); return NULL; }
    world_containers = entry;
    return entry;
}

static void send_furnace_progress(Client *c, unsigned progress)
{
    const unsigned values[] = {progress ? 200 : 0, 200, progress, 200};
    Packet p;
    for (unsigned i = 0; i < ARRAY_COUNT(values); ++i) {
        p.len = 1;
        p.data[0] = CB_CONTAINER_DATA;
        var(&p, 1);
        be(&p, i, 2);
        be(&p, values[i], 2);
        send_packet(c, &p);
    }
}

static void sync_world_container(const WorldContainer *container)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[i]) && clients[i].survival.container == container) inventory(&clients[i]);
}

static void open_world_container(Client *c, int x, int y, int z, unsigned block)
{
    WorldContainer *container = world_container(x, y, z, block);
    if (!container) {
        message(c, "The container could not be loaded.", false);
        return;
    }
    close_survival_menu(c, true);
    c->survival.container = container;
    Packet p = {.data = {CB_OPEN_SCREEN}, .len = 1};
    var(&p, 1);
    var(&p, block == S_FURNACE ? 14 : 2); /* Furnace or generic 9x3. */
    nbt_text(&p, block == S_FURNACE ? "Furnace" : "Chest");
    send_packet(c, &p);
    inventory(c);
    if (block == S_FURNACE) send_furnace_progress(c, 0);
}

static void forget_world_container(WorldContainer *container)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[i]) && clients[i].survival.container == container)
            close_survival_menu(&clients[i], true);
    WorldContainer **link = &world_containers;
    while (*link && *link != container) link = &(*link)->next;
    if (!*link) return;
    *link = container->next;
    char path[1100];
    container_path(container, path);
    unlink(path);
    free(container);
}

static void tick_world_containers(uint64_t now)
{
    for (WorldContainer *entry = world_containers; entry; entry = entry->next) {
        if (entry->block != S_FURNACE) continue;
        SurvivalStack *input = &entry->slots[0], *fuel = &entry->slots[1], *out = &entry->slots[2];
        unsigned result = smelt_result(input->item);
        if (!result || (out->count && out->item != result) || out->count >= 64 ||
            (!entry->fuel && !furnace_fuel(fuel->item))) {
            if (entry->cook_at) {
                entry->cook_at = 0;
                for (size_t i = 0; i < MAX_CLIENTS; ++i)
                    if (playing(&clients[i]) && clients[i].survival.container == entry)
                        send_furnace_progress(&clients[i], 0);
            }
            continue;
        }
        if (!entry->cook_at) entry->cook_at = now + 10000;
        if (now >= entry->cook_at) {
            WorldContainer previous = *entry;
            if (!entry->fuel) {
                entry->fuel = furnace_fuel(fuel->item);
                decrease_stack(fuel, 1);
            }
            --entry->fuel;
            decrease_stack(input, 1);
            *out = (SurvivalStack){(uint16_t)result, (uint8_t)(out->count + 1)};
            if (save_world_container(entry)) sync_world_container(entry);
            else *entry = previous;
            entry->cook_at = 0;
        }
        if (entry->cook_at && (entry->cook_at - now) % 1000 < TICK_MS) {
            unsigned progress = (unsigned)((now + 10000 - entry->cook_at) / TICK_MS);
            for (size_t i = 0; i < MAX_CLIENTS; ++i)
                if (playing(&clients[i]) && clients[i].survival.container == entry)
                    send_furnace_progress(&clients[i], progress);
        }
    }
}

static bool survival_solid(unsigned block)
{
    return block && block != S_TORCH && block != S_WATER && block != S_SHORT_GRASS &&
           (block < S_WHEAT || block > S_WHEAT + 7);
}

static bool survival_body_clear(double x, double y, double z, bool sneaking)
{
    int bottom = (int)floor(y + 0.015), top = (int)floor(y + (sneaking ? 1.48 : 1.78));
    for (int bx = (int)floor(x - 0.29); bx <= (int)floor(x + 0.29); ++bx)
        for (int bz = (int)floor(z - 0.29); bz <= (int)floor(z + 0.29); ++bz) {
            int surface = surface_height(bx, bz);
            for (int by = bottom; by <= top; ++by) {
                unsigned block = survival_block_at(bx, by, bz, surface);
                if (!survival_solid(block)) continue;
                double height = block == S_BED_FOOT || block == S_BED_HEAD ? 0.5625 :
                    block == S_FARMLAND ? 0.9375 : block == S_CHEST ? 0.875 : 1;
                if (y + 0.015 < by + height) return false;
            }
        }
    return true;
}

static void set_survival_home(Client *c)
{
    c->survival.has_home = true;
    c->survival.home_x = c->x;
    c->survival.home_y = c->y;
    c->survival.home_z = c->z;
    save_survival_player(c);
}

static void move_to_survival_home(Client *c)
{
    c->x = c->survival.home_x;
    c->y = c->survival.home_y;
    c->z = c->survival.home_z;
    c->survival.fall_top = c->y;
    c->grounded = true;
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
    double hx, hy, hz;
    if (ok && fscanf(file, " HOME %lf %lf %lf", &hx, &hy, &hz) == 3 &&
        isfinite(hx) && isfinite(hy) && isfinite(hz) && fabs(hx) <= SURVIVAL_LIMIT &&
        fabs(hz) <= SURVIVAL_LIMIT && hy >= WORLD_MIN_Y && hy <= WORLD_MAX_Y) {
        c->survival.has_home = true;
        c->survival.home_x = hx; c->survival.home_y = hy; c->survival.home_z = hz;
    }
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
    close_survival_menu(c, true);
    c->survival.digging = false;
    c->survival.food = 20;
    c->survival.exertion = 0;
    if (c->survival.has_home &&
        survival_body_clear(c->survival.home_x, c->survival.home_y, c->survival.home_z, false) &&
        survival_solid(survival_block((int)floor(c->survival.home_x), (int)floor(c->survival.home_y - 0.1),
                                      (int)floor(c->survival.home_z)))) move_to_survival_home(c);
    else survival_spawn(c);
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
        y > WORLD_MAX_Y || (anticheat_enabled && (fabs(y - c->y) > 5.0 || distance > c->move_budget)) ||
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
    if (distance >= 0.12) c->survival.sleep_until = 0;
    return true;
}

enum { SURVIVAL_SHEEP = 108, SURVIVAL_ZOMBIE = 147 };

typedef struct {
    uint32_t id, viewers, attacker_id;
    unsigned type;
    int health;
    double x, y, z;
    float yaw;
    uint64_t next_attack, angry_until, next_sound, next_step_sound, unobserved_since;
} SurvivalMob;

static SurvivalMob survival_mobs[40];

static void clear_mob_visibility(const Client *c)
{
    uint32_t bit = UINT32_C(1) << (c - clients);
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i)
        survival_mobs[i].viewers &= ~bit;
}

static void remove_survival_mob(Client *viewer, uint32_t id)
{
    Packet p = {.data = {CB_REMOVE, 1}, .len = 2};
    var(&p, id);
    send_packet(viewer, &p);
}

static void spawn_mob_packet(Client *viewer, const SurvivalMob *mob)
{
    Packet p;
    p.len = 0;
    u8(&p, CB_SPAWN);
    var(&p, mob->id);
    be(&p, UINT64_C(0x4000), 8);
    be(&p, UINT64_C(0x8000000000000000) | mob->id, 8);
    var(&p, mob->type);
    f64(&p, mob->x);
    f64(&p, mob->y);
    f64(&p, mob->z);
    u8(&p, 0);
    u8(&p, 0);
    u8(&p, packed_angle(mob->yaw));
    u8(&p, packed_angle(mob->yaw));
    var(&p, 0);
    send_packet(viewer, &p);
}

static void mob_sound(const SurvivalMob *mob, const char *action, float volume, uint64_t now)
{
    bool hostile = mob->type == SURVIVAL_ZOMBIE;
    char sound[64];
    snprintf(sound, sizeof(sound), "minecraft:entity.%s.%s", hostile ? "zombie" : "sheep", action);
    float pitch = 0.9f + (float)((now + mob->id * 31u) % 21) * 0.01f;
    play_sound(mob->x, mob->y, mob->z, sound, hostile ? SOUND_HOSTILE : SOUND_NEUTRAL, volume, pitch, now);
}

static bool survival_attack_clear(double x, double y, double z, double dx, double dy, double dz)
{
    for (unsigned j = 1; j <= 8; ++j) {
        double t = j / 8.0;
        if (survival_solid(survival_block((int)floor(x + dx * t),
            (int)floor(y + dy * t), (int)floor(z + dz * t)))) return false;
    }
    return true;
}

static void survival_mob_loot(const SurvivalMob *mob, unsigned item, unsigned count, uint64_t now)
{
    for (size_t i = 0; i < ARRAY_COUNT(survival_drops); ++i)
        if (!survival_drops[i].id) {
            survival_drops[i] = (SurvivalDrop){.id = ++next_entity_id,
                .stack = {(uint16_t)item, (uint8_t)count}, .x = mob->x, .y = mob->y + 0.1, .z = mob->z,
                .pick_up_at = now + 300, .expires_at = now + 300000};
            return;
        }
}

static void attack_survival_mob(Client *c, uint32_t id, uint64_t now)
{
    if (!id || c->pending_teleport || now < c->charge_at) return;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (mob->id != id || !(mob->viewers & (UINT32_C(1) << (c - clients)))) continue;
        double dx = mob->x - c->x, dy = mob->y + 0.9 - (c->y + 1.62), dz = mob->z - c->z;
        if (dx * dx + dy * dy + dz * dz > 10.24) return;
        if (!survival_attack_clear(c->x, c->y + 1.62, c->z, dx, dy, dz)) return;
        unsigned weapon = c->survival.slots[36 + c->slot].item;
        int harm = weapon == I_IRON_SWORD ? 6 : weapon == I_STONE_SWORD ? 5 : weapon == I_WOOD_SWORD ? 4 : 2;
        c->charge_at = now + 600;
        mob->health -= harm;
        combat_sound(c, "minecraft:entity.player.attack.strong", now);
        if (mob->type == SURVIVAL_ZOMBIE) {
            mob->attacker_id = c->id;
            mob->angry_until = now + 15000;
        }
        if (mob->health > 0) {
            mob_sound(mob, "hurt", 1, now);
            Packet p = {.data = {CB_HURT}, .len = 1};
            var(&p, mob->id);
            f32(&p, 0);
            for (size_t j = 0; j < MAX_CLIENTS; ++j)
                if ((mob->viewers >> j) & 1) send_packet(&clients[j], &p);
            return;
        }
        mob_sound(mob, "death", 1, now);
        if (mob->type == SURVIVAL_SHEEP) {
            survival_mob_loot(mob, I_WOOL, 1, now);
            survival_mob_loot(mob, I_MUTTON, 2, now);
        } else survival_mob_loot(mob, I_ROTTEN_FLESH, 1, now);
        for (size_t j = 0; j < MAX_CLIENTS; ++j)
            if ((mob->viewers >> j) & 1) remove_survival_mob(&clients[j], mob->id);
        mob->id = 0;
        return;
    }
}

static double mob_distance_squared(const SurvivalMob *mob, const Client *c)
{
    double dx = c->x - mob->x, dz = c->z - mob->z;
    return dx * dx + dz * dz;
}

static bool mob_chunk_visible(const SurvivalMob *mob, const Client *c)
{
    int dx = floor_div((int)floor(mob->x), 16) - c->survival.chunk_x;
    int dz = floor_div((int)floor(mob->z), 16) - c->survival.chunk_z;
    return c->survival.chunks_sent && abs(dx) <= survival_view_distance && abs(dz) <= survival_view_distance &&
           c->survival.chunk_state[chunk_window_index(dx, dz)] != CHUNK_WAITING;
}

static Client *survival_mob_target(const SurvivalMob *mob, uint64_t now)
{
    Client *nearest = NULL;
    double closest = 72 * 72;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c) || c->pending_teleport) continue;
        double distance = mob_distance_squared(mob, c);
        if (c->id == mob->attacker_id && now < mob->angry_until &&
            distance < 44 * 44 && fabs(c->y - mob->y) <= 6) return c;
        if (distance < closest) {
            nearest = c;
            closest = distance;
        }
    }
    return nearest;
}

static bool mob_has_floor(double x, int y, double z)
{
    for (int bx = (int)floor(x - 0.25); bx <= (int)floor(x + 0.25); ++bx)
        for (int bz = (int)floor(z - 0.25); bz <= (int)floor(z + 0.25); ++bz)
            if (survival_solid(survival_block(bx, y - 1, bz))) return true;
    return false;
}

static void walk_survival_mob(SurvivalMob *mob, bool pursuing)
{
    static const int turns[] = {0, -40, 40, -80, 80};
    static const int heights[] = {0, 1, -1};
    double step = pursuing ? 0.245 : 0.10;
    for (size_t i = 0; i < (pursuing ? ARRAY_COUNT(turns) : 1); ++i) {
        double yaw = (mob->yaw + turns[i]) / DEGREES_PER_RADIAN;
        double x = mob->x - sin(yaw) * step, z = mob->z + cos(yaw) * step;
        if (fabs(x) > SURVIVAL_LIMIT || fabs(z) > SURVIVAL_LIMIT) continue;
        for (size_t j = 0; j < ARRAY_COUNT(heights); ++j) {
            int y = (int)mob->y + heights[j];
            if (y <= WORLD_MIN_Y || y >= WORLD_MAX_Y ||
                !mob_has_floor(x, y, z) || !survival_body_clear(x, y, z, false)) continue;
            mob->x = x;
            mob->y = y;
            mob->z = z;
            return;
        }
    }
}

static void survival_zombie_hit(SurvivalMob *mob, Client *target, uint64_t now)
{
    if (now < mob->next_attack || now < target->hurt_until) return;
    double dx = target->x - mob->x, dz = target->z - mob->z;
    unsigned armor = 0;
    for (unsigned slot = 5; slot <= 8; ++slot) armor += target->survival.slots[slot].count != 0;
    float damage = 3 - 0.45f * armor;
    mob->next_attack = now + 1000;
    target->hurt_until = now + HURT_WINDOW_MS;
    bool dead = target->health <= damage;
    combat_sound(target, dead ? "minecraft:entity.player.death" : "minecraft:entity.player.hurt", now);
    if (dead) {
        survival_death(target, now);
        return;
    }
    set_health(target, target->health - damage);
    Packet p = {.data = {CB_HURT}, .len = 1};
    var(&p, target->id);
    f32(&p, (float)(atan2(-dz, -dx) * DEGREES_PER_RADIAN - target->yaw));
    send_packet(target, &p);
    double distance = hypot(dx, dz);
    if (distance > 0.001) send_velocity(target,
        (Velocity){0.27 * dx / distance, target->grounded ? 0.23 : 0, 0.27 * dz / distance}, now);
}

static void spawn_survival_mob(uint64_t now, bool night)
{
    static size_t next_client;
    size_t start = next_client++ % MAX_CLIENTS;
    Client *c = NULL;
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[(start + i) % MAX_CLIENTS])) {
            c = &clients[(start + i) % MAX_CLIENTS];
            next_client = start + i + 1;
            break;
        }
    if (!c || c->pending_teleport) return;
    unsigned type = night ? SURVIVAL_ZOMBIE : SURVIVAL_SHEEP, local_count = 0;
    SurvivalMob *slot = NULL;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (!mob->id) slot = mob;
        else if (mob->type == type && hypot(mob->x - c->x, mob->z - c->z) < 32) ++local_count;
    }
    if (!slot || local_count >= 3) return;
    uint32_t h = world_hash((int)floor(c->x), (int)(now / 1000), (int)floor(c->z));
    double angle = (h % 360) / DEGREES_PER_RADIAN;
    int x = (int)floor(c->x + cos(angle) * 23), z = (int)floor(c->z + sin(angle) * 23);
    int y = surface_height(x, z) + 1;
    unsigned ground = survival_block(x, y - 1, z);
    if ((ground != S_GRASS && (!night || (ground != S_SNOW && ground != S_SAND))) ||
        fabs(c->y - y) > 16 || !survival_body_clear(x + 0.5, y, z + 0.5, false)) return;
    *slot = (SurvivalMob){.id = ++next_entity_id, .type = type, .health = night ? 20 : 8,
                          .x = x + 0.5, .y = y, .z = z + 0.5, .yaw = (float)(h % 360),
                          .next_sound = now + 400 + h % 1800};
}

static void tick_survival_mobs(uint64_t now)
{
    static uint64_t next_spawn;
    static unsigned slice;
    uint64_t phase = ((now - world_started_at) / TICK_MS + 1000 + world_day_offset) % 24000;
    if (live_players && now >= next_spawn) {
        spawn_survival_mob(now, phase >= 12542);
        next_spawn = now + 3000;
    }
    const size_t start = slice++ & 1;
    for (size_t i = start; i < ARRAY_COUNT(survival_mobs); i += 2) {
        SurvivalMob *mob = &survival_mobs[i];
        if (!mob->id) continue;
        Client *target = survival_mob_target(mob, now);
        if (target) mob->unobserved_since = 0;
        else if (!mob->unobserved_since) mob->unobserved_since = now;
        bool keep = !mob->unobserved_since || now - mob->unobserved_since < 30000;
        SurvivalMob previous = *mob;
        if (target) {
            bool hostile = mob->type == SURVIVAL_ZOMBIE;
            double dx = target->x - mob->x, dz = target->z - mob->z;
            double distance = dx * dx + dz * dz;
            bool angry = target->id == mob->attacker_id && now < mob->angry_until;
            double reach = angry ? 44 : 26;
            bool pursuing = hostile && distance < reach * reach && fabs(target->y - mob->y) < 6;
            if (pursuing) mob->yaw = (float)(atan2(-dx, dz) * DEGREES_PER_RADIAN);
            else if (now >= mob->next_step_sound)
                mob->yaw = remainderf(mob->yaw + (float)((int)(world_hash((int)mob->id, (int)(now / 1000), 137) % 81) - 40), 360);
            if (pursuing && distance < 2.25 && fabs(target->y - mob->y) < 1 && mob_chunk_visible(mob, target) &&
                survival_attack_clear(mob->x, mob->y + 1.25, mob->z, dx, target->y - mob->y + 0.05, dz))
                survival_zombie_hit(mob, target, now);
            else walk_survival_mob(mob, pursuing);

            if (now >= mob->next_sound) {
                mob_sound(mob, "ambient", hostile ? 0.65f : 0.8f, now);
                mob->next_sound = now + 4800 + world_hash((int)mob->id, 917, (int)(now / 1000)) % 4500;
            }
            if (now >= mob->next_step_sound && (mob->x != previous.x || mob->z != previous.z)) {
                mob_sound(mob, "step", 0.15f, now);
                mob->next_step_sound = now + (pursuing ? 430 : 610);
            }
        }

        uint8_t yaw = packed_angle(mob->yaw);
        bool turned = yaw != packed_angle(previous.yaw);
        bool moved = mob->x != previous.x || mob->y != previous.y || mob->z != previous.z;
        Packet motion;
        if (turned || moved) {
            motion.len = 0;
            u8(&motion, CB_MOVE_LOOK);
            var(&motion, mob->id);
            be(&motion, (uint16_t)((int64_t)floor(mob->x * 4096) - (int64_t)floor(previous.x * 4096)), 2);
            be(&motion, (uint16_t)((int64_t)floor(mob->y * 4096) - (int64_t)floor(previous.y * 4096)), 2);
            be(&motion, (uint16_t)((int64_t)floor(mob->z * 4096) - (int64_t)floor(previous.z * 4096)), 2);
            u8(&motion, yaw);
            u8(&motion, 0);
            u8(&motion, 1);
        }
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            Client *viewer = &clients[j];
            uint32_t bit = UINT32_C(1) << j;
            bool seen = (mob->viewers & bit) != 0;
            if (!playing(viewer)) { mob->viewers &= ~bit; continue; }
            double range = seen ? 56 : 46;
            bool show = keep && mob_distance_squared(mob, viewer) < range * range && mob_chunk_visible(mob, viewer);
            if (show && !seen) {
                spawn_mob_packet(viewer, mob);
                mob->viewers |= bit;
            } else if (show && (turned || moved)) {
                send_packet(viewer, &motion);
                if (turned) {
                    Packet head;
                    head.len = 0;
                    u8(&head, CB_HEAD);
                    var(&head, mob->id);
                    u8(&head, yaw);
                    send_packet(viewer, &head);
                }
            } else if (!show && seen) {
                remove_survival_mob(viewer, mob->id);
                mob->viewers &= ~bit;
            }
        }
        if (!keep) mob->id = 0;
    }
}

static void survival_time(Client *c, uint64_t now)
{
    uint64_t age = (now - world_started_at) / TICK_MS;
    Packet p = {.data = {CB_TIME}, .len = 1};
    be(&p, age, 8);
    be(&p, (age + 1000 + world_day_offset) % 24000, 8);
    u8(&p, 1);
    send_packet(c, &p);
}

static void tick_survival_sleep(uint64_t now)
{
    if (!live_players) return;
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[i]) && now >= clients[i].survival.sleep_until) return;
    uint64_t time = ((now - world_started_at) / TICK_MS + 1000 + world_day_offset) % 24000;
    if (time < 12542) return;
    world_day_offset += 24000 - time;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        if (!playing(&clients[i])) continue;
        clients[i].survival.sleep_until = 0;
        survival_time(&clients[i], now);
    }
    message(NULL, "Everyone rested. Good morning!", false);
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

static unsigned survival_nutrition(unsigned item)
{
    switch (item) {
    case I_APPLE: case I_ROTTEN_FLESH: return 4;
    case I_BREAD: return 5;
    case I_MUTTON: return 2;
    case I_COOKED_MUTTON: return 6;
    default: return 0;
    }
}

static void survival_tick(Client *c, uint64_t now)
{
    send_chunks(c);
    const WorldContainer *container = c->survival.container;
    if (container && (!survival_can_reach(c, container->x, container->y, container->z) ||
        survival_block(container->x, container->y, container->z) != container->block))
        close_survival_menu(c, true);
    if (c->eating && now >= c->survival.next_meal) {
        SurvivalStack *held = &c->survival.slots[36 + c->slot];
        unsigned nutrition = survival_nutrition(held->item);
        if (nutrition && c->survival.food < 20) {
            unsigned food = c->survival.food + nutrition;
            decrease_stack(held, 1);
            c->survival.food = food < 20 ? food : 20;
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
    if (!survival_nutrition(held->item) || c->survival.food >= 20 || c->eating || c->pending_teleport) return;
    c->eating = true;
    c->survival.next_meal = now + 1600;
    active_item(c);
}

static uint64_t block_break_time(unsigned state, unsigned tool)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK || tool == I_IRON_PICK;
    bool axe = tool == I_WOOD_AXE || tool == I_STONE_AXE || tool == I_IRON_AXE;
    switch (state) {
    case S_STONE: case S_COBBLE: case S_COAL_ORE: case S_IRON_ORE: case S_FURNACE: case S_SANDSTONE:
        return pick ? (tool == I_IRON_PICK ? 180 : tool == I_STONE_PICK ? 250 : 450) : 2400;
    case S_LOG: case S_PLANKS: case S_TABLE: case S_CHEST: return axe ? 220 : 850;
    case S_TORCH: case S_SHORT_GRASS: return 0;
    default: return 120;
    }
}

static unsigned mined_item(unsigned state, unsigned tool, int x, int y, int z)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK || tool == I_IRON_PICK;
    switch (state) {
    case S_STONE: case S_COBBLE: return pick ? I_COBBLE : 0;
    case S_COAL_ORE: return pick ? I_COAL : 0;
    case S_IRON_ORE: return tool == I_STONE_PICK || tool == I_IRON_PICK ? I_RAW_IRON : 0;
    case S_GRASS: case S_DIRT: return I_DIRT;
    case S_LOG: return I_LOG;
    case S_PLANKS: return I_PLANKS;
    case S_SAND: return I_SAND;
    case S_TABLE: return I_TABLE;
    case S_CHEST: return I_CHEST;
    case S_FURNACE: return I_FURNACE;
    case S_SNOW: return I_SNOW;
    case S_ICE: return I_ICE;
    case S_SANDSTONE: return pick ? I_SANDSTONE : 0;
    case S_TORCH: return I_TORCH;
    case S_WOOL: return I_WOOL;
    case S_FARMLAND: return I_DIRT;
    case S_SHORT_GRASS: return I_SEEDS;
    case S_BED_HEAD: case S_BED_FOOT: return I_BED;
    case S_WHEAT + 7: return I_WHEAT;
    case S_WHEAT: case S_WHEAT + 1: case S_WHEAT + 2: case S_WHEAT + 3:
    case S_WHEAT + 4: case S_WHEAT + 5: case S_WHEAT + 6: return I_SEEDS;
    case S_LEAVES: {
        unsigned loot = world_hash(x, y, z) % 20;
        return loot == 0 ? I_APPLE : loot < 5 ? I_STRING : loot < 7 ? I_SEEDS : I_STICK;
    }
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

static void tick_survival_crops(uint64_t now)
{
    static size_t cursor;
    static uint64_t next_growth;
    if (!live_players || now < next_growth) return;
    next_growth = now + 1000;
    size_t limit = world_edit_capacity < 256 ? world_edit_capacity : 256;
    for (size_t i = 0; i < limit; ++i) {
        WorldEdit entry = world_edits[cursor++ % world_edit_capacity];
        if (!entry.used || entry.state < S_WHEAT || entry.state > S_WHEAT + 7) continue;
        unsigned next = entry.state;
        if (survival_block(entry.x, entry.y - 1, entry.z) != S_FARMLAND) next = 0;
        else if (entry.state < S_WHEAT + 7 &&
                 world_hash(entry.x, (int)(now / 1000), entry.z) % 6 == 0) ++next;
        if (next != entry.state && store_world_edit(entry.x, entry.y, entry.z, next, true))
            survival_block_packet(NULL, entry.x, entry.y, entry.z, next);
    }
}

static void survival_edit(Client *c, uint32_t packet, uint32_t action, unsigned face,
                          int x, int y, int z, uint64_t now)
{
    if (!survival_can_reach(c, x, y, z)) return;
    unsigned state = survival_block(x, y, z);
    SurvivalStack *held = &c->survival.slots[36 + c->slot];
    if (packet == SB_USE_ON && action == 0 && face < 6 && state) {
        if ((state == S_BED_FOOT || state == S_BED_HEAD) && !c->sneaking) {
            if (c->grounded && survival_body_clear(c->x, c->y, c->z, false))
                set_survival_home(c);
            uint64_t time = ((now - world_started_at) / TICK_MS + 1000 + world_day_offset) % 24000;
            if (time >= 12542) {
                c->survival.sleep_until = now + 20000;
                message(c, "Waiting for everyone to rest.", false);
            } else message(c, "Use this bed at night to rest.", false);
            return;
        }
        if (face == 1 && now >= c->survival.next_edit && survival_block(x, y + 1, z) == 0) {
            if ((state == S_GRASS || state == S_DIRT) && held->item == I_HOE &&
                store_world_edit(x, y, z, S_FARMLAND, true)) {
                c->survival.next_edit = now + 75;
                survival_block_packet(NULL, x, y, z, S_FARMLAND);
                return;
            }
            if (state == S_FARMLAND && held->item == I_SEEDS &&
                store_world_edit(x, y + 1, z, S_WHEAT, true)) {
                decrease_stack(held, 1);
                c->survival.next_edit = now + 75;
                survival_block_packet(NULL, x, y + 1, z, S_WHEAT);
                inventory(c);
                equipment(NULL, c);
                return;
            }
        }
        if ((state == S_CHEST || state == S_FURNACE) && !c->sneaking) {
            open_world_container(c, x, y, z, state);
            return;
        }
        if (state == S_TABLE && !c->sneaking) {
            close_survival_menu(c, true);
            open_craft_table(c, x, y, z);
            return;
        }
        static const int normals[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};
        x += normals[face][0]; y += normals[face][1]; z += normals[face][2];
        if (!world_coordinates(x, y, z)) return;
        state = survival_block(x, y, z);
        if (held->item == I_BED && face == 1 && now >= c->survival.next_edit && !state &&
            !survival_block(x, y, z - 1) && survival_solid(survival_block(x, y - 1, z - 1)) &&
            !place_in_player(x, y, z) && !place_in_player(x, y, z - 1)) {
            const WorldEdit bed[] = {
                {.x = x, .y = y, .z = z, .state = S_BED_FOOT},
                {.x = x, .y = y, .z = z - 1, .state = S_BED_HEAD}
            };
            if (store_world_edits(bed, 2, true)) {
                decrease_stack(held, 1);
                c->survival.next_edit = now + 75;
                survival_block_packet(NULL, x, y, z, S_BED_FOOT);
                survival_block_packet(NULL, x, y, z - 1, S_BED_HEAD);
                inventory(c);
                equipment(NULL, c);
                return;
            }
        }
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
            WorldContainer *container = NULL;
            if (state == S_CHEST || state == S_FURNACE) {
                container = world_container(x, y, z, state);
                if (!container) { survival_block_packet(c, x, y, z, state); return; }
                for (unsigned i = 0; i < ARRAY_COUNT(container->slots); ++i)
                    if (container->slots[i].count) {
                        message(c, "Empty the container before breaking it.", false);
                        survival_block_packet(c, x, y, z, state);
                        return;
                    }
            }
            SurvivalStack result[SURVIVAL_SLOTS];
            memcpy(result, c->survival.slots, sizeof(result));
            unsigned drop = mined_item(state, held->item, x, y, z);
            bool has_room = !drop || add_survival_item(result, drop, 1);
            if (has_room && state == S_WHEAT + 7) add_survival_item(result, I_SEEDS, 2);
            bool bed = state == S_BED_HEAD || state == S_BED_FOOT;
            int bed_z = z + (state == S_BED_HEAD ? 1 : -1);
            unsigned mate = state == S_BED_HEAD ? S_BED_FOOT : S_BED_HEAD;
            bool pair = bed && survival_block(x, y, bed_z) == mate;
            const WorldEdit removed[] = {{.x = x, .y = y, .z = z}, {.x = x, .y = y, .z = bed_z}};
            if (has_room && store_world_edits(removed, pair ? 2 : 1, true)) {
                if (container) forget_world_container(container);
                memcpy(c->survival.slots, result, sizeof(result));
                c->survival.next_edit = now + 100;
                survival_block_packet(NULL, x, y, z, 0);
                if (pair) survival_block_packet(NULL, x, y, bed_z, 0);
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
