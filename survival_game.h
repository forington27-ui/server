#ifndef PVP_SURVIVAL_GAME_H
#define PVP_SURVIVAL_GAME_H

typedef struct {
    unsigned width, height;
    uint16_t cells[9];
    SurvivalStack output;
} SurvivalRecipe;

typedef struct {
    uint32_t id, viewers, owner;
    unsigned dimension;
    SurvivalStack stack;
    double x, y, z;
    uint64_t pick_up_at, expires_at;
} SurvivalDrop;

static SurvivalDrop survival_drops[128];

static bool survival_solid(unsigned block);
static WorldContainer *world_containers;
static bool save_world_container(const WorldContainer *container);
static void sync_world_container(const WorldContainer *container);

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
        while (by > world_min_y() + 1 && !survival_solid(survival_block(bx, by - 1, bz))) --by;
        *drop = (SurvivalDrop){.id = ++next_entity_id, .owner = c->id, .dimension = c->dimension, .stack = {stack->item, (uint8_t)count},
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
            if (!playing(c) || c->dimension != drop->dimension || c->pending_teleport) continue;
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
            bool visible = !collector && c->dimension == drop->dimension && now < drop->expires_at &&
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
    {2, 1, {I_IRON,I_FLINT}, {I_FLINT_STEEL, 1}},
    {1, 2, {I_IRON,I_FLINT}, {I_FLINT_STEEL, 1}},
    {1, 2, {I_FLINT,I_IRON}, {I_FLINT_STEEL, 1}},
    {1, 1, {I_BLAZE_ROD}, {I_BLAZE_POWDER, 2}},
    {2, 1, {I_PEARL,I_BLAZE_POWDER}, {I_EYE, 1}},
    {1, 2, {I_PEARL,I_BLAZE_POWDER}, {I_EYE, 1}},
    {1, 2, {I_BLAZE_POWDER,I_PEARL}, {I_EYE, 1}},
    {1, 2, {I_PLANKS, I_PLANKS}, {I_STICK, 4}},
    {2, 2, {I_PLANKS, I_PLANKS, I_PLANKS, I_PLANKS}, {I_TABLE, 1}},
    {1, 2, {I_COAL, I_STICK}, {I_TORCH, 4}},
    {1, 2, {I_CHARCOAL, I_STICK}, {I_TORCH, 4}},
    {2, 3, {I_PLANKS,I_PLANKS, I_PLANKS,I_PLANKS, I_PLANKS,I_PLANKS}, {I_OAK_DOOR, 3}},
    {3, 1, {I_PLANKS,I_PLANKS,I_PLANKS}, {I_OAK_SLAB, 6}},
    {3, 1, {I_STONE,I_STONE,I_STONE}, {I_STONE_SLAB, 6}},
    {3, 1, {I_COBBLE,I_COBBLE,I_COBBLE}, {I_COBBLE_SLAB, 6}},
    {2, 2, {I_STONE,I_STONE,I_STONE,I_STONE}, {I_STONE_BRICKS, 4}},
    {3, 2, {I_IRON,0,I_IRON, 0,I_IRON,0}, {I_BUCKET, 1}},
    {3, 3, {I_COAL,I_COAL,I_COAL, I_COAL,I_COAL,I_COAL, I_COAL,I_COAL,I_COAL}, {I_COAL_BLOCK, 1}},
    {3, 3, {I_IRON,I_IRON,I_IRON, I_IRON,I_IRON,I_IRON, I_IRON,I_IRON,I_IRON}, {I_IRON_BLOCK, 1}},
    {3, 3, {I_GOLD_INGOT,I_GOLD_INGOT,I_GOLD_INGOT, I_GOLD_INGOT,I_GOLD_INGOT,I_GOLD_INGOT, I_GOLD_INGOT,I_GOLD_INGOT,I_GOLD_INGOT}, {I_GOLD_BLOCK, 1}},
    {1, 1, {I_COAL_BLOCK}, {I_COAL, 9}},
    {1, 1, {I_IRON_BLOCK}, {I_IRON, 9}},
    {1, 1, {I_GOLD_BLOCK}, {I_GOLD_INGOT, 9}},
    {3, 3, {I_DIAMOND,I_DIAMOND,I_DIAMOND, 0,I_STICK,0, 0,I_STICK,0}, {I_DIAMOND_PICK, 1}},
    {2, 3, {I_DIAMOND,I_DIAMOND, I_DIAMOND,I_STICK, 0,I_STICK}, {I_DIAMOND_AXE, 1}},
    {1, 3, {I_DIAMOND,I_DIAMOND,I_STICK}, {I_DIAMOND_SWORD, 1}},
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
        item == I_OAK_DOOR || item == I_CHARCOAL || item == I_RAW_GOLD || item == I_GOLD_INGOT ||
        item == I_DIAMOND || item == I_EMERALD || item == I_FLINT || item == I_QUARTZ ||
        item == I_BONE || item == I_BLAZE_ROD || item == I_GHAST_TEAR || item == I_MAGMA_CREAM ||
        item == I_SHULKER_SHELL || item == I_GOLD_NUGGET || item == I_PEARL || item == I_BLAZE_POWDER || item == I_EYE || item == I_BUCKET || item == I_BEEF || item == I_COOKED_BEEF ||
        item == I_CHICKEN || item == I_COOKED_CHICKEN || item == I_PORK || item == I_COOKED_PORK ||
        item == I_FEATHER || item == I_LEATHER ||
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

static void survival_trade_click(Client *c, int index, unsigned button, unsigned action, uint64_t now);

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
    if (!done(r) || window != (c->survival.merchant_id ? 2u : menu ? 1u : 0u)) {
        c->survival.drag_kind = 0;
        inventory(c);
        return;
    }
    if (c->survival.merchant_id) { survival_trade_click(c, index, button, action, now); return; }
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
    if (!c->survival.container && !c->survival.merchant_id) {
        close_craft_table(c, notify_client);
        return;
    }
    if (notify_client) {
        Packet p = {.data = {CB_CLOSE_WINDOW, c->survival.merchant_id ? 2 : 1}, .len = 2};
        send_packet(c, &p);
    }
    if (c->survival.merchant_id) {
        c->survival.merchant_id = 0;
        return_survival_cursor(c);
        if (c->survival.slots[1].count &&
            add_survival_item(c->survival.slots, c->survival.slots[1].item, c->survival.slots[1].count))
            c->survival.slots[1] = (SurvivalStack){0};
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
    c->yaw = -90 + 90 * (int)spawn_mountain_direction;
    c->pitch = -24;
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
    if (ok) ok = fprintf(file, "DIM %u %u %.17g %.17g %.17g\n", c->dimension,
                         c->survival.has_return, c->survival.return_x,
                         c->survival.return_y, c->survival.return_z) > 0;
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
    if (container->dimension)
        snprintf(path, 1100, "%s.d%u.%d_%d_%d.container", world_path, container->dimension,
                 container->x, container->y, container->z);
    else snprintf(path, 1100, "%s.%d_%d_%d.container", world_path, container->x, container->y, container->z);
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
        if (entry->dimension == active_dimension && entry->x == x && entry->y == y && entry->z == z) return entry;
    WorldContainer *entry = calloc(1, sizeof(*entry));
    if (!entry) return NULL;
    *entry = (WorldContainer){.x = x, .y = y, .z = z, .block = block, .dimension = active_dimension, .next = world_containers};
    char path[1100];
    container_path(entry, path);
    FILE *file = fopen(path, "r");
    if (file) {
        unsigned saved_block;
        bool ok = fscanf(file, "CCONTAINER1 %u %u", &saved_block, &entry->fuel) == 2 &&
                  saved_block == block && entry->fuel <= 100;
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
        if (entry->cooking_item != input->item) {
            entry->cooking_item = input->item;
            entry->cook_at = 0;
        }
        if (!entry->cook_at) entry->cook_at = now + 10000;
        if (now >= entry->cook_at) {
            WorldContainer previous = *entry;
            if (!entry->fuel) {
                entry->fuel = furnace_fuel(fuel->item);
                if (fuel->item == I_LAVA_BUCKET) *fuel = (SurvivalStack){I_BUCKET, 1};
                else decrease_stack(fuel, 1);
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
    return block && block != S_NETHER_PORTAL && block != S_NETHER_PORTAL + 1 &&
           block != S_END_PORTAL && block != S_END_ROD && !lava_state(block) && block != S_TORCH && !water_state(block) && block != S_SHORT_GRASS &&
           (block < S_WHEAT || block > S_WHEAT + 7);
}

typedef struct { double min_x, min_y, min_z, max_x, max_y, max_z; } BlockBounds;

static BlockBounds survival_block_bounds(unsigned block)
{
    BlockBounds box = {0, 0, 0, 1, 1, 1};
    if (oak_door_state(block)) {
        static const uint8_t door_planes[32] = {
            0,1,2,1, 0,1,2,1, 2,3,0,3, 2,3,0,3,
            1,2,3,2, 1,2,3,2, 3,0,1,0, 3,0,1,0
        };
        switch (door_planes[(block - S_OAK_DOOR_MIN) / 2]) {
        case 0: box.max_x = 0.1875; break;
        case 1: box.min_z = 0.8125; break;
        case 2: box.min_x = 0.8125; break;
        case 3: box.max_z = 0.1875; break;
        }
    } else if (block == S_BED_FOOT || block == S_BED_HEAD) box.max_y = 0.5625;
    else if (block == S_FARMLAND) box.max_y = 0.9375;
    else if (block >= S_END_FRAME && block <= S_END_FRAME + 7) box.max_y = 0.8125;
    else if (block == S_CHEST) box.max_y = 0.875;
    else {
        unsigned bottom = slab_bottom(block);
        if (bottom && block == bottom) box.max_y = 0.5;
        if (bottom && block == bottom - 2) box.min_y = 0.5;
    }
    return box;
}

static bool survival_volume_clear(double x, double y, double z, double radius, double height)
{
    int bottom = (int)floor(y + 0.001), top = (int)floor(y + height);
    for (int bx = (int)floor(x - radius); bx <= (int)floor(x + radius); ++bx)
        for (int bz = (int)floor(z - radius); bz <= (int)floor(z + radius); ++bz) {
            int surface = surface_height(bx, bz);
            for (int by = bottom; by <= top; ++by) {
                unsigned block = survival_block_at(bx, by, bz, surface);
                if (!survival_solid(block)) continue;
                BlockBounds box = survival_block_bounds(block);
                if (x + radius > bx + box.min_x && x - radius < bx + box.max_x &&
                    z + radius > bz + box.min_z && z - radius < bz + box.max_z &&
                    y + height > by + box.min_y && y + .001 < by + box.max_y) return false;
            }
        }
    return true;
}

static bool survival_body_clear(double x, double y, double z, bool sneaking)
{
    return survival_volume_clear(x, y + .014, z, .29, sneaking ? 1.466 : 1.766);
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
    unsigned dimension, has_return;
    double rx, ry, rz;
    if (ok && fscanf(file, " DIM %u %u %lf %lf %lf", &dimension, &has_return, &rx, &ry, &rz) == 5 &&
        dimension < DIM_COUNT) {
        c->dimension = dimension;
        active_dimension = dimension;
        if (has_return && isfinite(rx) && isfinite(ry) && isfinite(rz) &&
            fabs(rx) <= SURVIVAL_LIMIT && fabs(rz) <= SURVIVAL_LIMIT && ry >= WORLD_MIN_Y && ry <= WORLD_MAX_Y) {
            c->survival.has_return = true;
            c->survival.return_x = rx; c->survival.return_y = ry; c->survival.return_z = rz;
        }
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
    if (y >= world_min_y() && y <= world_max_y() && survival_body_clear(x, y, z, false)) {
        c->x = x; c->y = y; c->z = z; c->survival.fall_top = y;
        if (c->dimension || x*x + z*z > 16*16) { c->yaw = 0; c->pitch = 0; }
    } else if (c->dimension) {
        c->x = .5; c->y = 65; c->z = 1.5;
        c->survival.fall_top = c->y;
    }
    update_craft_result(c);
}

static void survival_change_dimension(Client *c, unsigned target, bool portal, uint64_t now);

static void sync_survival_air(Client *c)
{
    Packet p = {.data = {CB_METADATA}, .len = 1};
    var(&p, c->id);
    u8(&p, 1); /* Air supply, VarInt. */
    var(&p, 1);
    var(&p, 300 - (c->survival.air_used < 300 ? c->survival.air_used : 300));
    u8(&p, 255);
    send_packet(c, &p);
}

static bool survival_in_water(double x, double y, double z)
{
    int bx = (int)floor(x), by = (int)floor(y), bz = (int)floor(z);
    unsigned state = survival_block(bx, by, bz);
    if (!water_state(state)) return false;
    if (water_state(survival_block(bx, by + 1, bz))) return true;
    unsigned level = state - S_WATER;
    double height = level >= 8 ? 8.0 / 9 : (8.0 - level) / 9;
    return y - by < height;
}

static double survival_eye_height(const Client *c)
{
    return c->swimming ? .4 : c->sneaking ? 1.27 : 1.62;
}

static void survival_death(Client *c, uint64_t now)
{
    close_survival_menu(c, true);
    c->survival.digging = false;
    c->survival.food = 20;
    c->survival.exertion = 0;
    if (c->survival.air_used) { c->survival.air_used = 0; sync_survival_air(c); }
    if (c->swimming) { c->swimming = false; pose_packet(c, NULL); }
    if (c->dimension != DIM_OVERWORLD) {
        set_health(c, 20);
        survival_change_dimension(c, DIM_OVERWORLD, false, now);
        return;
    }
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
    if (c->dimension == DIM_END && y < 0 && c->y < 2) {
        survival_death(c, now);
        return false;
    }
    if (fabs(x) > SURVIVAL_LIMIT || fabs(z) > SURVIVAL_LIMIT || y < world_min_y() ||
        y > world_max_y() || (anticheat_enabled && (fabs(y - c->y) > 5.0 || distance > c->move_budget))) {
        teleport(c, now);
        return false;
    }
    bool swimming = c->sprinting && survival_in_water(x, y + .35, z);
    bool clear = swimming ? survival_volume_clear(x, y, z, .29, .6) :
                            survival_body_clear(x, y, z, c->sneaking);
    if (!clear) { teleport(c, now); return false; }
    if (distance >= 0.12) c->survival.exertion += c->sprinting ? 2 : 1;
    if (survival_in_water(x, y + 0.05, z)) {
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

enum { SURVIVAL_BLAZE = 14, SURVIVAL_CHICKEN = 25, SURVIVAL_COW = 29, SURVIVAL_ENDERMAN = 40,
       SURVIVAL_GHAST = 56, SURVIVAL_MAGMA_CUBE = 79, SURVIVAL_PIG = 97, SURVIVAL_PIGLIN = 98,
       SURVIVAL_SHEEP = 108, SURVIVAL_SHULKER = 109, SURVIVAL_SKELETON = 112, SURVIVAL_SPIDER = 121,
       SURVIVAL_VILLAGER = 136, SURVIVAL_WITHER_SKELETON = 143, SURVIVAL_ZOMBIE = 147,
       SURVIVAL_ZOMBIFIED_PIGLIN = 150 };

typedef struct {
    unsigned type, health, loot, projectile;
    float height, damage;
    bool neutral;
    const char *sound;
} SurvivalEnemy;

/* Realm spawn and combat rules adapted from IronGingot src/procedures.c. */
static const SurvivalEnemy survival_enemies[] = {
    {SURVIVAL_ZOMBIE, 20, I_ROTTEN_FLESH, 0, 1.95f, 3, false, "zombie"},
    {SURVIVAL_SKELETON, 20, I_BONE, 6, 1.99f, 4, false, "skeleton"},
    {SURVIVAL_SPIDER, 16, I_STRING, 0, .9f, 2, false, "spider"},
    {SURVIVAL_ENDERMAN, 40, I_PEARL, 0, 2.9f, 7, true, "enderman"},
    {SURVIVAL_ZOMBIFIED_PIGLIN, 20, I_GOLD_NUGGET, 0, 1.95f, 5, true, "zombified_piglin"},
    {SURVIVAL_PIGLIN, 16, I_GOLD_NUGGET, 0, 1.95f, 5, false, "piglin"},
    {SURVIVAL_BLAZE, 20, I_BLAZE_ROD, 115, 1.8f, 5, false, "blaze"},
    {SURVIVAL_GHAST, 10, I_GHAST_TEAR, 51, 4, 6, false, "ghast"},
    {SURVIVAL_MAGMA_CUBE, 16, I_MAGMA_CREAM, 0, 1.04f, 4, false, "magma_cube"},
    {SURVIVAL_WITHER_SKELETON, 20, I_COAL, 0, 2.4f, 5, false, "wither_skeleton"},
    {SURVIVAL_SHULKER, 30, I_SHULKER_SHELL, 110, 1, 4, false, "shulker"}
};

static const SurvivalEnemy *survival_enemy(unsigned type)
{
    for (size_t i = 0; i < ARRAY_COUNT(survival_enemies); ++i)
        if (survival_enemies[i].type == type) return &survival_enemies[i];
    return NULL;
}
static const struct {
    unsigned type, health, meat, byproduct;
    const char *sound;
} survival_animals[] = {
    {SURVIVAL_SHEEP, 8, I_MUTTON, I_WOOL, "sheep"},
    {SURVIVAL_COW, 10, I_BEEF, I_LEATHER, "cow"},
    {SURVIVAL_PIG, 10, I_PORK, 0, "pig"},
    {SURVIVAL_CHICKEN, 4, I_CHICKEN, I_FEATHER, "chicken"}
};

typedef struct {
    uint32_t id, viewers, attacker_id;
    unsigned type, dimension;
    int health;
    double x, y, z;
    Velocity motion;
    bool recoiling;
    float yaw;
    uint64_t next_attack, angry_until, next_sound, next_step_sound, unobserved_since;
    unsigned trade_uses[6];
    uint64_t restock_at;
} SurvivalMob;

static SurvivalMob survival_mobs[40];

typedef struct {
    uint32_t id, viewers;
    unsigned type, dimension;
    float damage;
    Velocity position, motion;
    uint64_t expires_at;
} SurvivalProjectile;

static SurvivalProjectile survival_projectiles[48];

static void clear_mob_visibility(const Client *c)
{
    uint32_t bit = UINT32_C(1) << (c - clients);
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i)
        survival_mobs[i].viewers &= ~bit;
    for (size_t i = 0; i < ARRAY_COUNT(survival_projectiles); ++i)
        survival_projectiles[i].viewers &= ~bit;
}

static void remove_survival_mob(Client *viewer, uint32_t id)
{
    Packet p = {.data = {CB_REMOVE, 1}, .len = 2};
    var(&p, id);
    send_packet(viewer, &p);
}

static void survival_entity_spawn(Client *viewer, uint32_t id, unsigned type, double x, double y, double z, float yaw)
{
    Packet p = {.data = {CB_SPAWN}, .len = 1};
    var(&p, id);
    be(&p, UINT64_C(0x4000), 8);
    be(&p, UINT64_C(0x8000000000000000) | id, 8);
    var(&p, type);
    f64(&p, x);
    f64(&p, y);
    f64(&p, z);
    u8(&p, 0);
    u8(&p, 0);
    u8(&p, packed_angle(yaw));
    u8(&p, packed_angle(yaw));
    var(&p, 0);
    send_packet(viewer, &p);
}

static void spawn_mob_packet(Client *viewer, const SurvivalMob *mob)
{
    survival_entity_spawn(viewer, mob->id, mob->type, mob->x, mob->y, mob->z, mob->yaw);
    unsigned held = mob->type == SURVIVAL_SKELETON ? 894 :
                    mob->type == SURVIVAL_WITHER_SKELETON ? I_STONE_SWORD :
                    mob->type == SURVIVAL_PIGLIN ? 926 : 0;
    if (held) {
        Packet p = {.data = {CB_EQUIPMENT}, .len = 1};
        var(&p, mob->id);
        u8(&p, 0);
        write_survival_stack(&p, (SurvivalStack){(uint16_t)held, 1});
        send_packet(viewer, &p);
    }
    if (mob->type == SURVIVAL_MAGMA_CUBE) {
        Packet p = {.data = {CB_METADATA}, .len = 1};
        var(&p, mob->id);
        u8(&p, 16);
        var(&p, 1); /* VarInt size. */
        var(&p, 2);
        u8(&p, 255);
        send_packet(viewer, &p);
    }
}

static void mob_sound(const SurvivalMob *mob, const char *action, float volume, uint64_t now)
{
    const SurvivalEnemy *enemy = survival_enemy(mob->type);
    const char *name = enemy ? enemy->sound : "villager";
    for (size_t i = 0; i < ARRAY_COUNT(survival_animals); ++i)
        if (survival_animals[i].type == mob->type) name = survival_animals[i].sound;
    char sound[64];
    snprintf(sound, sizeof(sound), "minecraft:entity.%s.%s", name, action);
    float pitch = 0.9f + (float)((now + mob->id * 31u) % 21) * 0.01f;
    play_sound(mob->x, mob->y, mob->z, sound, enemy ? SOUND_HOSTILE : SOUND_NEUTRAL, volume, pitch, now);
}

static bool survival_attack_clear(double x, double y, double z, double dx, double dy, double dz)
{
    unsigned samples = (unsigned)ceil(fmax(fmax(fabs(dx), fabs(dz)), fabs(dy)) * 5);
    for (unsigned j = 1; j <= samples; ++j) {
        double t = (double)j / samples;
        double tx = x + dx * t, ty = y + dy * t, tz = z + dz * t;
        int bx = (int)floor(tx), by = (int)floor(ty), bz = (int)floor(tz);
        unsigned state = survival_block(bx, by, bz);
        if (!survival_solid(state)) continue;
        BlockBounds box = survival_block_bounds(state);
        if (tx >= bx + box.min_x && tx <= bx + box.max_x &&
            ty >= by + box.min_y && ty <= by + box.max_y &&
            tz >= bz + box.min_z && tz <= bz + box.max_z) return false;
    }
    return true;
}

static void survival_mob_loot(const SurvivalMob *mob, unsigned item, unsigned count, uint64_t now)
{
    for (size_t i = 0; i < ARRAY_COUNT(survival_drops); ++i)
        if (!survival_drops[i].id) {
            survival_drops[i] = (SurvivalDrop){.id = ++next_entity_id,
                .dimension = mob->dimension, .stack = {(uint16_t)item, (uint8_t)count},
                .x = mob->x, .y = mob->y + 0.1, .z = mob->z,
                .pick_up_at = now + 300, .expires_at = now + 300000};
            return;
        }
}

static bool survival_mob_clear(const SurvivalMob *mob, double x, double y, double z)
{
    const SurvivalEnemy *enemy = survival_enemy(mob->type);
    double radius = .30, height = enemy ? enemy->height : 1.8;
    switch (mob->type) {
    case SURVIVAL_GHAST: radius = 1.99; break;
    case SURVIVAL_SPIDER: radius = .69; break;
    case SURVIVAL_MAGMA_CUBE: case SURVIVAL_SHULKER: radius = .50; break;
    case SURVIVAL_SHEEP: case SURVIVAL_COW: radius = .44; height = mob->type == SURVIVAL_COW ? 1.4 : 1.3; break;
    case SURVIVAL_PIG: radius = .44; height = .9; break;
    case SURVIVAL_CHICKEN: radius = .19; height = .7; break;
    default: break;
    }
    return fabs(x) <= SURVIVAL_LIMIT && fabs(z) <= SURVIVAL_LIMIT &&
           y < world_max_y() + 1 && survival_volume_clear(x, y, z, radius, height);
}

static void knockback_survival_mob(SurvivalMob *mob, Client *attacker, double dx, double dz)
{
    if (mob->type == SURVIVAL_SHULKER) return;
    double yaw = attacker->yaw / DEGREES_PER_RADIAN;
    double facing_x = -sin(yaw), facing_z = cos(yaw);
    if (hypot(dx, dz) < 0.0001) { dx = facing_x; dz = facing_z; }
    bool grounded = !survival_mob_clear(mob, mob->x, mob->y - .03, mob->z);
    mob->motion = take_knockback(mob->motion, grounded, .4, dx, dz);
    if (attacker->sprinting) {
        if (dx * facing_x + dz * facing_z <= 0) { facing_x = dx; facing_z = dz; }
        mob->motion = take_knockback(mob->motion, grounded, .5, facing_x, facing_z);
    }
    mob->recoiling = true;
    Packet p = {.data = {CB_VELOCITY}, .len = 1};
    var(&p, mob->id);
    write_velocity(&p, mob->motion);
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if ((mob->viewers >> i) & 1) send_packet(&clients[i], &p);
}

static void attack_survival_mob(Client *c, uint32_t id, uint64_t now)
{
    if (!id || c->pending_teleport || now < c->charge_at) return;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (mob->id != id || mob->dimension != c->dimension || !(mob->viewers & (UINT32_C(1) << (c - clients)))) continue;
        const SurvivalEnemy *enemy = survival_enemy(mob->type);
        double height = enemy ? enemy->height : 1.8;
        double aim_y = fmax(mob->y + 0.1, fmin(c->y + 1.62, mob->y + height - 0.1));
        double dx = mob->x - c->x, dy = aim_y - (c->y + 1.62), dz = mob->z - c->z;
        if (dx * dx + dy * dy + dz * dz > 10.24) return;
        if (!survival_attack_clear(c->x, c->y + 1.62, c->z, dx, dy, dz)) return;
        unsigned weapon = c->survival.slots[36 + c->slot].item;
        int harm = weapon == I_DIAMOND_SWORD ? 7 : weapon == I_IRON_SWORD ? 6 : weapon == I_STONE_SWORD ? 5 : weapon == I_WOOD_SWORD ? 4 : 2;
        c->charge_at = now + 600;
        mob->health -= harm;
        combat_sound(c, "minecraft:entity.player.attack.strong", now);
        if (enemy) {
            mob->attacker_id = c->id;
            mob->angry_until = now + 15000;
        }
        if (mob->health > 0) {
            knockback_survival_mob(mob, c, dx, dz);
            mob_sound(mob, "hurt", 1, now);
            Packet p = {.data = {CB_HURT}, .len = 1};
            var(&p, mob->id);
            f32(&p, (float)(atan2(-dz, -dx) * DEGREES_PER_RADIAN - mob->yaw));
            for (size_t j = 0; j < MAX_CLIENTS; ++j)
                if ((mob->viewers >> j) & 1) send_packet(&clients[j], &p);
            return;
        }
        mob_sound(mob, "death", 1, now);
        if (enemy) survival_mob_loot(mob, enemy->loot, 1, now);
        else for (size_t j = 0; j < ARRAY_COUNT(survival_animals); ++j) {
            if (survival_animals[j].type != mob->type) continue;
            if (survival_animals[j].byproduct) survival_mob_loot(mob, survival_animals[j].byproduct, 1, now);
            survival_mob_loot(mob, survival_animals[j].meat, mob->type == SURVIVAL_CHICKEN ? 1 : 2, now);
            break;
        }
        for (size_t j = 0; j < MAX_CLIENTS; ++j)
            if ((mob->viewers >> j) & 1) remove_survival_mob(&clients[j], mob->id);
        mob->id = 0;
        return;
    }
}

#include "survival_trade.h"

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
        if (!playing(c) || c->dimension != mob->dimension || c->pending_teleport) continue;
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

static void walk_survival_mob(SurvivalMob *mob, bool pursuing)
{
    static const int turns[] = {0, -40, 40, -80, 80};
    static const double heights[] = {0, .5, 1, -.5, -1};
    double step = pursuing ? 0.245 : 0.10;
    for (size_t i = 0; i < (pursuing ? ARRAY_COUNT(turns) : 1); ++i) {
        double yaw = (mob->yaw + turns[i]) / DEGREES_PER_RADIAN;
        double x = mob->x - sin(yaw) * step, z = mob->z + cos(yaw) * step;
        for (size_t j = 0; j < ARRAY_COUNT(heights); ++j) {
            double y = mob->y + heights[j];
            if (y <= world_min_y() || y >= world_max_y() ||
                survival_mob_clear(mob, x, y - .04, z) || !survival_mob_clear(mob, x, y, z) ||
                lava_state(survival_block((int)floor(x), (int)floor(y), (int)floor(z)))) continue;
            mob->x = x;
            mob->y = y;
            mob->z = z;
            return;
        }
    }
}

static bool move_mob_axis(SurvivalMob *mob, unsigned axis, double delta)
{
    if (fabs(delta) < 0.00001) return true;
    double *coordinate = axis == 0 ? &mob->x : axis == 1 ? &mob->y : &mob->z;
    double start = *coordinate;
    *coordinate = start + delta;
    if (survival_mob_clear(mob, mob->x, mob->y, mob->z)) return true;
    double low = 0, high = 1;
    for (unsigned i = 0; i < 8; ++i) {
        double middle = (low + high) / 2;
        *coordinate = start + delta * middle;
        if (survival_mob_clear(mob, mob->x, mob->y, mob->z)) low = middle;
        else high = middle;
    }
    *coordinate = start + delta * low;
    return false;
}

static bool tick_mob_knockback(SurvivalMob *mob)
{
    Velocity *v = &mob->motion;
    if (!move_mob_axis(mob, 1, v->y)) v->y = 0;
    if (!move_mob_axis(mob, 0, v->x)) v->x = 0;
    if (!move_mob_axis(mob, 2, v->z)) v->z = 0;
    bool floating = mob->type == SURVIVAL_GHAST;
    bool grounded = !survival_mob_clear(mob, mob->x, mob->y - .03, mob->z);
    bool in_water = survival_in_water(mob->x, mob->y + .15, mob->z);
    double drag = in_water ? .80 : grounded ? .546 : .91;
    v->x *= drag;
    v->z *= drag;
    if (floating) v->y *= .8;
    else if (in_water) v->y = v->y * .8 - .02;
    else v->y = (v->y - .08) * .98;
    if ((grounded || floating || in_water) && hypot(v->x, v->z) < .035 && fabs(v->y) < .15) {
        mob->motion = (Velocity){0};
        mob->recoiling = false;
    }
    return grounded;
}

static void survival_enemy_hit(Client *target, double x, double z, float damage, uint64_t now)
{
    if (now < target->hurt_until) return;
    double dx = target->x - x, dz = target->z - z;
    unsigned armor = 0;
    for (unsigned slot = 5; slot <= 8; ++slot) armor += target->survival.slots[slot].count != 0;
    damage *= 1 - 0.15f * armor;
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

static void shoot_survival_projectile(SurvivalMob *mob, const SurvivalEnemy *enemy, Client *target, uint64_t now)
{
    double y = mob->y + enemy->height * .65;
    double dx = target->x - mob->x, dy = target->y + 1.0 - y, dz = target->z - mob->z;
    double distance = sqrt(dx * dx + dy * dy + dz * dz);
    if (distance < 0.001 || !survival_attack_clear(mob->x, y, mob->z, dx, dy, dz)) return;
    for (size_t i = 0; i < ARRAY_COUNT(survival_projectiles); ++i) {
        SurvivalProjectile *shot = &survival_projectiles[i];
        if (shot->id) continue;
        double speed = enemy->projectile == 6 ? .95 : enemy->projectile == 110 ? .35 : .55;
        double scale = speed / distance;
        *shot = (SurvivalProjectile){.id = ++next_entity_id, .dimension = mob->dimension, .type = enemy->projectile,
            .damage = enemy->damage, .position = {mob->x, y, mob->z},
            .motion = {dx * scale, dy * scale, dz * scale}, .expires_at = now + 4500};
        mob_sound(mob, "shoot", 0.8f, now);
        mob->next_attack = now + (mob->type == SURVIVAL_GHAST ? 3600 : 2000);
        return;
    }
}

static void tick_survival_projectiles(uint64_t now)
{
    unsigned previous_dimension = active_dimension;
    for (size_t i = 0; i < ARRAY_COUNT(survival_projectiles); ++i) {
        SurvivalProjectile *shot = &survival_projectiles[i];
        if (!shot->id) continue;
        active_dimension = shot->dimension;
        Velocity pos = shot->position, vel = shot->motion;
        bool expired = now >= shot->expires_at ||
            !survival_attack_clear(pos.x, pos.y, pos.z, vel.x, vel.y, vel.z);
        for (unsigned step = 1; step <= 5 && !expired; ++step) {
            double t = step / 5.0;
            double x = pos.x + vel.x * t, y = pos.y + vel.y * t, z = pos.z + vel.z * t;
            for (size_t j = 0; j < MAX_CLIENTS; ++j) {
                Client *c = &clients[j];
                if (!playing(c) || c->dimension != shot->dimension || c->pending_teleport) continue;
                if (fabs(x - c->x) > .42 || fabs(z - c->z) > .42 ||
                    y < c->y - .1 || y > c->y + (c->sneaking ? 1.6 : 1.9)) continue;
                survival_enemy_hit(c, pos.x, pos.z, shot->damage, now);
                expired = true;
                break;
            }
        }
        shot->position = (Velocity){pos.x + vel.x, pos.y + vel.y, pos.z + vel.z};
        if (shot->type == 6) shot->motion.y -= .012;
        SurvivalMob marker = {.x = shot->position.x, .z = shot->position.z};
        float yaw = (float)(atan2(-vel.x, vel.z) * DEGREES_PER_RADIAN);
        Packet move = {.data = {CB_MOVE_LOOK}, .len = 1};
        var(&move, shot->id);
        be(&move, (uint16_t)((int64_t)floor(shot->position.x * 4096) - (int64_t)floor(pos.x * 4096)), 2);
        be(&move, (uint16_t)((int64_t)floor(shot->position.y * 4096) - (int64_t)floor(pos.y * 4096)), 2);
        be(&move, (uint16_t)((int64_t)floor(shot->position.z * 4096) - (int64_t)floor(pos.z * 4096)), 2);
        u8(&move, packed_angle(yaw));
        u8(&move, packed_angle(atan2(-vel.y, hypot(vel.x, vel.z)) * DEGREES_PER_RADIAN));
        u8(&move, 0);
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            Client *c = &clients[j];
            uint32_t bit = UINT32_C(1) << j;
            bool seen = (shot->viewers & bit) != 0;
            bool show = !expired && playing(c) && c->dimension == shot->dimension &&
                        mob_distance_squared(&marker, c) < 48 * 48 && mob_chunk_visible(&marker, c);
            if (show && seen) send_packet(c, &move);
            else if (show) {
                survival_entity_spawn(c, shot->id, shot->type, shot->position.x, shot->position.y, shot->position.z, yaw);
                shot->viewers |= bit;
            } else if (seen) {
                if (playing(c)) remove_survival_mob(c, shot->id);
                shot->viewers &= ~bit;
            }
        }
        if (expired) shot->id = 0;
    }
    active_dimension = previous_dimension;
}

static bool looking_at_enderman(const Client *target, const SurvivalMob *mob)
{
    double yaw = target->yaw / DEGREES_PER_RADIAN, pitch = target->pitch / DEGREES_PER_RADIAN;
    double y = target->y + (target->sneaking ? 1.27 : 1.62);
    double dx = mob->x - target->x, dy = mob->y + 2.55 - y, dz = mob->z - target->z;
    double distance = sqrt(dx * dx + dy * dy + dz * dz);
    double dot = -sin(yaw) * cos(pitch) * dx - sin(pitch) * dy + cos(yaw) * cos(pitch) * dz;
    return distance <= 24 && dot > distance - .012 &&
           survival_attack_clear(target->x, y, target->z, dx, dy, dz);
}

static void spawn_survival_mob(uint64_t now, bool night)
{
    static size_t next_client;
    size_t start = next_client++ % MAX_CLIENTS;
    Client *c = NULL;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *candidate = &clients[(start + i) % MAX_CLIENTS];
        if (!playing(candidate) || candidate->pending_teleport) continue;
        c = candidate;
        next_client = start + i + 1;
        break;
    }
    if (!c) return;
    active_dimension = c->dimension;
    if (!active_dimension && spawn_village_merchant(c, now)) return;
    uint32_t h = world_hash((int)floor(c->x), (int)(now / 1000), (int)floor(c->z));
    size_t animal = (h >> 20) % ARRAY_COUNT(survival_animals);
    double angle = (h % 360) / DEGREES_PER_RADIAN;
    double spawn_radius = active_dimension ? 10 + (h >> 24) % 15 : 21;
    int x = (int)floor(c->x + cos(angle) * spawn_radius);
    int z = (int)floor(c->z + sin(angle) * spawn_radius);
    if (!world_coordinates(x, (int)c->y, z)) return;
    int y = surface_height(x, z) + 1;
    unsigned type = survival_animals[animal].type;
    if (active_dimension == DIM_NETHER) {
        static const unsigned types[] = {SURVIVAL_ZOMBIFIED_PIGLIN, SURVIVAL_PIGLIN, SURVIVAL_MAGMA_CUBE,
                                        SURVIVAL_GHAST, SURVIVAL_ZOMBIFIED_PIGLIN, SURVIVAL_PIGLIN};
        type = types[(h >> 10) % ARRAY_COUNT(types)];
        DimensionStructure fortress = structure_column(NETHER_FORTRESS, x, z);
        if (fortress.radius) {
            y = fortress.y + 1;
            type = h & 1 ? SURVIVAL_BLAZE : SURVIVAL_WITHER_SKELETON;
        } else {
            DimensionStructure bastion = structure_column(NETHER_BASTION, x, z);
            if (bastion.radius) y = bastion.y + 1;
        }
    } else if (active_dimension == DIM_END) {
        type = SURVIVAL_ENDERMAN;
        DimensionStructure city = structure_column(END_CITY, x, z);
        if (city.radius && h % 2) {
            type = SURVIVAL_SHULKER;
            y = city.y + 1;
        }
    } else if (night) {
        static const unsigned types[] = {SURVIVAL_ZOMBIE, SURVIVAL_SKELETON, SURVIVAL_ZOMBIE, SURVIVAL_SPIDER, SURVIVAL_ENDERMAN};
        type = types[(h >> 10) % ARRAY_COUNT(types)];
    }
    const SurvivalEnemy *enemy = survival_enemy(type);
    unsigned local_count = 0;
    SurvivalMob *slot = NULL;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (!mob->id) slot = mob;
        else if (mob->dimension == c->dimension && mob->type != SURVIVAL_VILLAGER &&
            (active_dimension || (survival_enemy(mob->type) != NULL) == (enemy != NULL)) &&
            mob_distance_squared(mob, c) < 38 * 38) ++local_count;
    }
    if (!slot || local_count >= (active_dimension ? 5u : 3u)) return;
    unsigned ground = survival_block(x, y - 1, z);
    if (!survival_solid(ground) || (!active_dimension && ground != S_GRASS &&
        (!night || (ground != S_SNOW && ground != S_SAND))) || fabs(c->y - y) > 24 ||
        lava_state(survival_block(x, y, z))) return;
    if (type == SURVIVAL_GHAST) y += 5;
    if (!survival_mob_clear(&(SurvivalMob){.type = type}, x + .5, y, z + .5)) return;
    *slot = (SurvivalMob){.id = ++next_entity_id, .type = type, .dimension = active_dimension,
                          .health = enemy ? (int)enemy->health : (int)survival_animals[animal].health,
                          .x = x + 0.5, .y = y, .z = z + 0.5, .yaw = (float)(h % 360),
                          .next_attack = now + 1000, .next_sound = now + 400 + h % 1800};
}

static void tick_survival_mobs(uint64_t now)
{
    static uint64_t next_spawn;
    static unsigned slice;
    unsigned previous_dimension = active_dimension;
    uint64_t phase = ((now - world_started_at) / TICK_MS + 1000 + world_day_offset) % 24000;
    if (live_players && now >= next_spawn) {
        spawn_survival_mob(now, phase >= 12542);
        next_spawn = now + 3000;
    }
    const size_t start = slice++ & 1;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (!mob->id || (!mob->recoiling && (i & 1) != start)) continue;
        active_dimension = mob->dimension;
        Client *target = survival_mob_target(mob, now);
        if (target) mob->unobserved_since = 0;
        else if (!mob->unobserved_since) mob->unobserved_since = now;
        bool keep = !mob->unobserved_since || now - mob->unobserved_since < 30000;
        SurvivalMob previous = *mob;
        bool on_ground = !mob->recoiling || tick_mob_knockback(mob);
        if (mob->y < world_min_y() - 2) keep = false;
        if (mob->type == SURVIVAL_VILLAGER) restock_village_merchant(mob, now);
        if (target && keep && !previous.recoiling) {
            const SurvivalEnemy *enemy = survival_enemy(mob->type);
            double dx = target->x - mob->x, dz = target->z - mob->z;
            double distance = dx * dx + dz * dz;
            if (mob->type == SURVIVAL_ENDERMAN && looking_at_enderman(target, mob)) {
                mob->attacker_id = target->id;
                mob->angry_until = now + 15000;
            }
            bool angry = target->id == mob->attacker_id && now < mob->angry_until;
            double reach = angry ? 44 : 26;
            bool ranged = enemy && enemy->projectile;
            bool pursuing = enemy && (!enemy->neutral || angry) && distance < reach * reach &&
                            fabs(target->y - mob->y) < (ranged ? 14 : 6);
            if (pursuing) mob->yaw = (float)(atan2(-dx, dz) * DEGREES_PER_RADIAN);
            else if (now >= mob->next_step_sound)
                mob->yaw = remainderf(mob->yaw + (float)((int)(world_hash((int)mob->id, (int)(now / 1000), 137) % 81) - 40), 360);
            bool can_attack = pursuing && mob_chunk_visible(mob, target);
            if (ranged && can_attack && now >= mob->next_attack && distance < 20 * 20)
                shoot_survival_projectile(mob, enemy, target, now);
            if (!ranged && can_attack && distance < 2.25 && fabs(target->y - mob->y) < 1 &&
                survival_attack_clear(mob->x, mob->y + fmin(1.25, enemy->height * .75), mob->z,
                                      dx, target->y - mob->y + .05, dz)) {
                if (now >= mob->next_attack && now >= target->hurt_until) {
                    mob->next_attack = now + 1000;
                    survival_enemy_hit(target, mob->x, mob->z, enemy->damage, now);
                }
            } else if (mob->type != SURVIVAL_VILLAGER && mob->type != SURVIVAL_SHULKER &&
                       mob->type != SURVIVAL_GHAST && (!ranged || !can_attack || distance > 12 * 12))
                walk_survival_mob(mob, pursuing);

            if (now >= mob->next_sound) {
                mob_sound(mob, "ambient", enemy ? 0.65f : 0.8f, now);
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
            u8(&motion, on_ground);
        }
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            Client *viewer = &clients[j];
            uint32_t bit = UINT32_C(1) << j;
            bool seen = (mob->viewers & bit) != 0;
            if (!playing(viewer)) { mob->viewers &= ~bit; continue; }
            double range = seen ? 56 : 46;
            bool show = keep && viewer->dimension == mob->dimension && mob_distance_squared(mob, viewer) < range * range && mob_chunk_visible(mob, viewer);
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
    active_dimension = previous_dimension;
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
    bool sleepers = false;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        if (!playing(&clients[i]) || clients[i].dimension) continue;
        if (now >= clients[i].survival.sleep_until) return;
        sleepers = true;
    }
    if (!sleepers) return;
    uint64_t time = ((now - world_started_at) / TICK_MS + 1000 + world_day_offset) % 24000;
    if (time < 12542) return;
    world_day_offset += 24000 - time;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        if (!playing(&clients[i]) || clients[i].dimension) continue;
        clients[i].survival.sleep_until = 0;
        survival_time(&clients[i], now);
    }
    message(NULL, "Everyone rested. Good morning!", false);
}

static bool survival_can_reach(const Client *c, int x, int y, int z)
{
    double dx = x + 0.5 - c->x, dy = y + 0.5 - (c->y + survival_eye_height(c)), dz = z + 0.5 - c->z;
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
    case I_COOKED_MUTTON: case I_COOKED_CHICKEN: return 6;
    case I_COOKED_BEEF: case I_COOKED_PORK: return 8;
    case I_BEEF: case I_PORK: return 3;
    case I_CHICKEN: return 2;
    default: return 0;
    }
}

static void survival_block_packet(Client *viewer, int x, int y, int z, unsigned state);
#include "survival_portals.h"

static bool tick_survival_air(Client *c, uint64_t now)
{
    if (c->pending_teleport) return false;
    bool swimming = c->sprinting && survival_in_water(c->x, c->y + .35, c->z);
    if (c->swimming != swimming) {
        c->swimming = swimming;
        pose_packet(c, NULL);
    }
    unsigned previous = c->survival.air_used;
    bool submerged = survival_in_water(c->x, c->y + survival_eye_height(c), c->z);
    if (submerged) {
        ++c->survival.air_used;
        if (c->survival.air_used >= 320) {
            c->survival.air_used = 300;
            if (c->health <= 2) {
                survival_death(c, now);
                return true;
            }
            set_health(c, c->health - 2);
            combat_sound(c, "minecraft:entity.player.hurt_drown", now);
        }
    } else if (previous) {
        unsigned used = previous < 300 ? previous : 300;
        c->survival.air_used = used > 4 ? used - 4 : 0;
    }
    if (previous != c->survival.air_used && (c->survival.air_used == 0 ||
        c->survival.air_used / 5 != previous / 5)) sync_survival_air(c);
    return false;
}

static void survival_tick(Client *c, uint64_t now)
{
    if (tick_survival_portals(c, now) || tick_survival_air(c, now)) return;
    send_chunks(c);
    if (c->survival.merchant_id && !trade_merchant(c)) close_survival_menu(c, true);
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

static void survival_block_packet(Client *viewer, int x, int y, int z, unsigned state);

static const int block_face_normal[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};

static bool bucket_item(unsigned item)
{
    return item == I_BUCKET || item == I_WATER_BUCKET || item == I_LAVA_BUCKET;
}

static bool fluid_replaceable(unsigned block);

static void survival_bucket_at(Client *c, SurvivalStack *held, int x, int y, int z, uint64_t now)
{
    if (c->pending_teleport || now < c->survival.next_edit || !world_coordinates(x, y, z)) return;
    const char *sound;
    unsigned state = survival_block(x, y, z), next;
    if (held->item == I_BUCKET) {
        if (state != S_WATER && state != S_LAVA) return;
        SurvivalStack slots[SURVIVAL_SLOTS];
        memcpy(slots, c->survival.slots, sizeof(slots));
        SurvivalStack *selected = &slots[held - c->survival.slots];
        unsigned filled = state == S_LAVA ? I_LAVA_BUCKET : I_WATER_BUCKET;
        decrease_stack(selected, 1);
        if (!selected->count) *selected = (SurvivalStack){(uint16_t)filled, 1};
        else if (!add_survival_item(slots, filled, 1)) return;
        if (!store_world_edit(x, y, z, 0, true)) return;
        memcpy(c->survival.slots, slots, sizeof(slots));
        next = 0;
        sound = state == S_LAVA ? "minecraft:item.bucket.fill_lava" : "minecraft:item.bucket.fill";
    } else {
        next = held->item == I_LAVA_BUCKET ? S_LAVA : S_WATER;
        if (!fluid_replaceable(state) && !(fluid_state(state, next) && state != next)) {
            survival_block_packet(c, x, y, z, state);
            inventory(c);
            return;
        }
        if (active_dimension == DIM_NETHER && next == S_WATER) {
            *held = (SurvivalStack){I_BUCKET, 1};
            c->survival.next_edit = now + 200;
            play_sound(x + .5, y + .5, z + .5, "minecraft:block.fire.extinguish", 4, 1, 1, now);
            survival_block_packet(c, x, y, z, state);
            inventory(c);
            equipment(NULL, c);
            return;
        }
        if (!store_world_edit(x, y, z, next, true)) return;
        *held = (SurvivalStack){I_BUCKET, 1};
        sound = next == S_LAVA ? "minecraft:item.bucket.empty_lava" : "minecraft:item.bucket.empty";
    }
    c->survival.next_edit = now + 200;
    survival_block_packet(NULL, x, y, z, next);
    play_sound(x + .5, y + .5, z + .5, sound, 4, 1, 1, now);
    inventory(c);
    equipment(NULL, c);
}

static void survival_use_bucket(Client *c, SurvivalStack *held, float yaw, float pitch, uint64_t now)
{
    if (c->pending_teleport || now < c->survival.next_edit) return;
    double a = yaw / DEGREES_PER_RADIAN, b = pitch / DEGREES_PER_RADIAN;
    double origin[3] = {c->x, c->y + survival_eye_height(c), c->z};
    double direction[3] = {-sin(a) * cos(b), -sin(b), cos(a) * cos(b)};
    int cell[3], previous[3], step[3];
    double crossing[3], stride[3];
    for (unsigned axis = 0; axis < 3; ++axis) {
        cell[axis] = previous[axis] = (int)floor(origin[axis]);
        step[axis] = direction[axis] < 0 ? -1 : 1;
        stride[axis] = fabs(direction[axis]) < 1e-9 ? INFINITY : 1 / fabs(direction[axis]);
        double relative = step[axis] > 0 ? cell[axis] + 1 - origin[axis] : origin[axis] - cell[axis];
        crossing[axis] = isfinite(stride[axis]) ? relative * stride[axis] : INFINITY;
    }
    double from = 0;
    for (;;) {
        unsigned axis = crossing[0] < crossing[1] ? 0 : 1;
        if (crossing[2] < crossing[axis]) axis = 2;
        int x = cell[0], y = cell[1], z = cell[2];
        if (!world_coordinates(x, y, z)) return;
        unsigned block = survival_block(x, y, z);
        if (held->item == I_BUCKET && (block == S_WATER || block == S_LAVA)) {
            survival_bucket_at(c, held, x, y, z, now);
            return;
        }
        if (survival_solid(block)) {
            const BlockBounds shape = survival_block_bounds(block);
            const double low[] = {shape.min_x, shape.min_y, shape.min_z};
            const double high[] = {shape.max_x, shape.max_y, shape.max_z};
            double enter = from, leave = fmin(5, crossing[axis]);
            for (unsigned side = 0; side < 3; ++side) {
                double start = cell[side] + low[side] - origin[side];
                double end = cell[side] + high[side] - origin[side];
                if (!isfinite(stride[side])) {
                    if (start > 0 || end < 0) { enter = 1; leave = 0; break; }
                } else {
                    double near = start / direction[side], far = end / direction[side];
                    enter = fmax(enter, fmin(near, far));
                    leave = fmin(leave, fmax(near, far));
                }
            }
            if (enter <= leave) {
                if (held->item != I_BUCKET) survival_bucket_at(c, held, previous[0], previous[1], previous[2], now);
                return;
            }
        }
        if (crossing[axis] > 5) return;
        memcpy(previous, cell, sizeof(previous));
        cell[axis] += step[axis];
        from = crossing[axis];
        crossing[axis] += stride[axis];
    }
}

static void survival_use_held(Client *c, unsigned hand, float yaw, float pitch, uint64_t now)
{
    SurvivalStack *held = &c->survival.slots[hand ? 45u : 36u + c->slot];
    if (bucket_item(held->item)) {
        survival_use_bucket(c, held, yaw, pitch, now);
        return;
    }
    if (hand || !survival_nutrition(held->item) || c->survival.food >= 20 || c->eating || c->pending_teleport) return;
    c->eating = true;
    c->survival.next_meal = now + 1600;
    active_item(c);
}

static uint64_t block_break_time(unsigned state, unsigned tool)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK || tool == I_IRON_PICK || tool == I_DIAMOND_PICK;
    bool axe = tool == I_WOOD_AXE || tool == I_STONE_AXE || tool == I_IRON_AXE || tool == I_DIAMOND_AXE;
    unsigned slab = slab_bottom(state);
    if (oak_door_state(state) || slab == S_OAK_SLAB) return axe ? 220 : 850;
    if (slab) return pick ? 260 : 2400;
    switch (state) {
    case S_OBSIDIAN: return tool == I_DIAMOND_PICK ? 9400 : 60000;
    case S_NETHER_BRICKS: case S_BLACKSTONE: case S_BLACKSTONE_BRICKS: case S_PURPUR: case S_PURPUR_PILLAR:
    case S_END_BRICKS: case S_END_STONE: case S_NETHERRACK: case S_QUARTZ_ORE: case S_NETHER_GOLD:
    case S_STONE: case S_COBBLE: case S_COAL_ORE: case S_IRON_ORE: case S_FURNACE:
    case S_SANDSTONE: case S_STONE_BRICKS: case S_COAL_BLOCK: case S_IRON_BLOCK:
    case S_GOLD_BLOCK: case S_GOLD_ORE: case S_DIAMOND_ORE:
        return pick ? (tool == I_DIAMOND_PICK ? 150 : tool == I_IRON_PICK ? 180 :
                       tool == I_STONE_PICK ? 250 : 450) : 2400;
    case S_LOG: case S_PLANKS: case S_TABLE: case S_CHEST: return axe ? 220 : 850;
    case S_TORCH: case S_SHORT_GRASS: case S_END_ROD: return 0;
    default: return 120;
    }
}

static unsigned mined_item(unsigned state, unsigned tool, int x, int y, int z)
{
    bool pick = tool == I_WOOD_PICK || tool == I_STONE_PICK || tool == I_IRON_PICK || tool == I_DIAMOND_PICK;
    unsigned slab = slab_bottom(state);
    bool strong_pick = tool == I_DIAMOND_PICK || tool == I_IRON_PICK;
    if (oak_door_state(state)) return I_OAK_DOOR;
    if (slab == S_OAK_SLAB) return I_OAK_SLAB;
    if (slab && pick) return slab == S_STONE_SLAB ? I_STONE_SLAB : I_COBBLE_SLAB;
    for (size_t i = 0; i < ARRAY_COUNT(dimension_blocks); ++i)
        if (dimension_blocks[i].block == state) return pick || state == S_END_ROD ? dimension_blocks[i].item : 0;
    switch (state) {
    case S_STONE: case S_COBBLE: return pick ? I_COBBLE : 0;
    case S_COAL_ORE: return pick ? I_COAL : 0;
    case S_IRON_ORE: return tool == I_STONE_PICK || strong_pick ? I_RAW_IRON : 0;
    case S_GOLD_ORE: case S_NETHER_GOLD: return strong_pick ? I_RAW_GOLD : 0;
    case S_OBSIDIAN: return tool == I_DIAMOND_PICK ? I_OBSIDIAN : 0;
    case S_NETHERRACK: return pick ? I_NETHERRACK : 0;
    case S_END_STONE: return pick ? I_END_STONE : 0;
    case S_SOUL_SAND: return I_SOUL_SAND;
    case S_GLOWSTONE: return I_GLOWSTONE;
    case S_QUARTZ_ORE: return pick ? I_QUARTZ : 0;
    case S_GRAVEL: return world_hash(x, y, z) % 4 ? I_GRAVEL : I_FLINT;
    case S_DIAMOND_ORE: return strong_pick ? I_DIAMOND : 0;
    case S_STONE_BRICKS: return pick ? I_STONE_BRICKS : 0;
    case S_COAL_BLOCK: return pick ? I_COAL_BLOCK : 0;
    case S_IRON_BLOCK: return tool == I_STONE_PICK || strong_pick ? I_IRON_BLOCK : 0;
    case S_GOLD_BLOCK: return strong_pick ? I_GOLD_BLOCK : 0;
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

#include "survival_fluids.h"

static void survival_block_packet(Client *viewer, int x, int y, int z, unsigned state)
{
    Packet p = {.data = {CB_BLOCK_UPDATE}, .len = 1};
    be(&p, block_position(x, y, z), 8);
    var(&p, state);
    if (viewer) send_packet(viewer, &p);
    else {
        enqueue_fluid_neighbors(x, y, z);
        survival_lighting_changed(x, z);
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *c = &clients[i];
            int dx = floor_div(x, 16) - c->survival.chunk_x;
            int dz = floor_div(z, 16) - c->survival.chunk_z;
            if (playing(c) && c->dimension == active_dimension && c->survival.chunks_sent && abs(dx) <= survival_view_distance &&
                abs(dz) <= survival_view_distance &&
                c->survival.chunk_state[chunk_window_index(dx, dz)] != CHUNK_WAITING) send_packet(c, &p);
        }
    }
}

static bool place_in_player(int x, int y, int z)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        const Client *other = &clients[i];
        if (playing(other) && other->dimension == active_dimension && other->x + 0.3 > x && other->x - 0.3 < x + 1 &&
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
        if (!entry.used || entry.dimension || entry.state < S_WHEAT || entry.state > S_WHEAT + 7) continue;
        unsigned next = entry.state;
        if (survival_block(entry.x, entry.y - 1, entry.z) != S_FARMLAND) next = 0;
        else if (entry.state < S_WHEAT + 7 &&
                 world_hash(entry.x, (int)(now / 1000), entry.z) % 6 == 0) ++next;
        if (next != entry.state && store_world_edit(entry.x, entry.y, entry.z, next, true))
            survival_block_packet(NULL, entry.x, entry.y, entry.z, next);
    }
}

static bool door_edit(Client *c, int x, int y, int z, unsigned state, SurvivalStack *held, uint64_t now)
{
    if (now < c->survival.next_edit) return false;
    bool toggle = oak_door_state(state);
    if (toggle) {
        if (oak_door_upper(state)) --y;
        state = survival_block(x, y, z);
        if (!oak_door_state(state) || oak_door_upper(state) ||
            survival_block(x, y + 1, z) != (S_OAK_DOOR_MIN + ((state - S_OAK_DOOR_MIN) ^ 8))) return false;
        state = S_OAK_DOOR_MIN + ((state - S_OAK_DOOR_MIN) ^ 2);
    } else {
        if (state || survival_block(x, y + 1, z) || !survival_solid(survival_block(x, y - 1, z)) ||
            place_in_player(x, y, z) || place_in_player(x, y + 1, z)) return false;
        static const unsigned facing[] = {1, 2, 0, 3}; /* south, west, north, east */
        unsigned quadrant = (unsigned)((int)floor((c->yaw + 45.0) / 90.0) & 3);
        state = S_OAK_DOOR_MIN + facing[quadrant] * 16 + 11;
    }
    const WorldEdit pair[] = {
        {.x=x, .y=y, .z=z, .state=state},
        {.x=x, .y=y+1, .z=z, .state=state-8}
    };
    if (!store_world_edits(pair, 2, true)) return false;
    c->survival.next_edit = now + 125;
    if (toggle) {
        const char *sound = ((state - S_OAK_DOOR_MIN) & 2) ?
            "minecraft:block.wooden_door.close" : "minecraft:block.wooden_door.open";
        play_sound(x + .5, y + .5, z + .5, sound, 4, 1, 1, now);
    } else {
        decrease_stack(held, 1);
        inventory(c);
        equipment(NULL, c);
    }
    survival_block_packet(NULL, x, y, z, pair[0].state);
    survival_block_packet(NULL, x, y + 1, z, pair[1].state);
    return true;
}

static void survival_edit(Client *c, uint32_t packet, uint32_t action, unsigned face,
                          int x, int y, int z, float hit_y, uint64_t now)
{
    if (!survival_can_reach(c, x, y, z)) return;
    unsigned state = survival_block(x, y, z);
    if (packet == SB_USE_ON && action <= 1 && face < 6) {
        SurvivalStack *bucket = &c->survival.slots[action ? 45u : 36u + c->slot];
        if (bucket_item(bucket->item)) {
            if (bucket->item == I_BUCKET) {
                if (state == S_WATER || state == S_LAVA) survival_bucket_at(c, bucket, x, y, z, now);
                else survival_use_bucket(c, bucket, c->yaw, c->pitch, now);
            } else if (state) {
                int dx = x + block_face_normal[face][0], dy = y + block_face_normal[face][1];
                int dz = z + block_face_normal[face][2];
                survival_bucket_at(c, bucket, dx, dy, dz, now);
            }
            return;
        }
    }
    SurvivalStack *held = &c->survival.slots[36 + c->slot];
    if (packet == SB_USE_ON && action == 0 && face < 6 && state) {
        if (held->item == I_FLINT_STEEL && state == S_OBSIDIAN) {
            ignite_survival_portal(c, x, y, z, now);
            return;
        }
        if (held->item == I_EYE && state >= S_END_FRAME && state <= S_END_FRAME + 7) {
            activate_end_frame(c, x, y, z, held, now);
            return;
        }
        if (oak_door_state(state) && !c->sneaking) {
            if (!door_edit(c, x, y, z, state, held, now)) survival_block_packet(c, x, y, z, state);
            return;
        }
        unsigned placement = placeable_state(held->item);
        unsigned slab = slab_bottom(placement);
        bool top = face == 0 || (face > 1 && hit_y > 0.5f);
        if (slab && ((state == slab && (face == 1 || (face > 1 && top))) ||
                     (state == slab - 2 && (face == 0 || (face > 1 && !top))))) {
            if (now >= c->survival.next_edit && !place_in_player(x, y, z) &&
                store_world_edit(x, y, z, slab + 2, true)) {
                decrease_stack(held, 1);
                c->survival.next_edit = now + 75;
                survival_block_packet(NULL, x, y, z, slab + 2);
                inventory(c);
                equipment(NULL, c);
            } else survival_block_packet(c, x, y, z, state);
            return;
        }
        if ((state == S_BED_FOOT || state == S_BED_HEAD) && !c->sneaking) {
            if (c->dimension) { message(c, "Beds can only be used in the Overworld.", false); return; }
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
        x += block_face_normal[face][0]; y += block_face_normal[face][1]; z += block_face_normal[face][2];
        if (!world_coordinates(x, y, z)) return;
        state = survival_block(x, y, z);
        if (held->item == I_OAK_DOOR) {
            if (!state) door_edit(c, x, y, z, state, held, now);
            return;
        }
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
        unsigned block = placement;
        if (slab) {
            block = top ? slab - 2 : slab;
            if (state == (top ? slab : slab - 2)) {
                state = 0;
                block = slab + 2;
            }
        }
        bool torch_supported = block != S_TORCH || (face == 1 && survival_solid(survival_block(x, y - 1, z)));
        if (block && (state == 0 || (water_state(state) && block != S_TORCH)) &&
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
            c->survival.dig_state == state && state && state != S_BEDROCK && state != S_END_PORTAL && !(state >= S_END_FRAME && state < S_END_FRAME + 8) && !water_state(state) && !lava_state(state) &&
            state != S_NETHER_PORTAL && state != S_NETHER_PORTAL + 1 && state != S_END_PORTAL &&
            !(state >= S_LAVA && state < S_LAVA + 16) &&
            !(state >= S_END_FRAME && state <= S_END_FRAME + 7) &&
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
            unsigned bottom = slab_bottom(state);
            bool has_room = !drop || add_survival_item(result, drop, bottom && state == bottom + 2 ? 2 : 1);
            if (has_room && state == S_WHEAT + 7) add_survival_item(result, I_SEEDS, 2);
            bool bed = state == S_BED_HEAD || state == S_BED_FOOT;
            bool door = oak_door_state(state);
            int mate_y = door ? y + (oak_door_upper(state) ? -1 : 1) : y;
            int mate_z = bed ? z + (state == S_BED_HEAD ? 1 : -1) : z;
            unsigned mate = door ? S_OAK_DOOR_MIN + ((state - S_OAK_DOOR_MIN) ^ 8) :
                state == S_BED_HEAD ? S_BED_FOOT : S_BED_HEAD;
            bool pair = (bed || door) && survival_block(x, mate_y, mate_z) == mate;
            const WorldEdit removed[] = {{.x = x, .y = y, .z = z}, {.x = x, .y = mate_y, .z = mate_z}};
            if (has_room && store_world_edits(removed, pair ? 2 : 1, true)) {
                if (container) forget_world_container(container);
                memcpy(c->survival.slots, result, sizeof(result));
                c->survival.next_edit = now + 100;
                survival_block_packet(NULL, x, y, z, 0);
                if (pair) survival_block_packet(NULL, x, mate_y, mate_z, 0);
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
