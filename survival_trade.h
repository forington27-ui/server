#ifndef PVP_SURVIVAL_TRADE_H
#define PVP_SURVIVAL_TRADE_H

/* Merchant interaction, selecting input, and limited uses adapted from
 * IronGingot, src/procedures.c and src/packets.c. Uses protocol 773's slots. */
static const struct { SurvivalStack input, output; unsigned limit; } merchant_offers[] = {
    {{I_WHEAT, 20}, {I_EMERALD, 1}, 16},
    {{I_EMERALD, 1}, {I_BREAD, 3}, 16},
    {{I_EMERALD, 1}, {I_APPLE, 2}, 8},
    {{I_EMERALD, 2}, {I_PEARL, 1}, 12},
    {{I_QUARTZ, 2}, {I_BLAZE_POWDER, 1}, 12},
    {{I_EMERALD, 3}, {I_OBSIDIAN, 2}, 12}
};

static SurvivalMob *visible_merchant(const Client *c, uint32_t id)
{
    if (!id || c->dimension || c->pending_teleport) return NULL;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (mob->id != id || mob->type != SURVIVAL_VILLAGER) continue;
        double x = mob->x - c->x, y = mob->y - c->y, z = mob->z - c->z;
        return (mob->viewers & (UINT32_C(1) << (c - clients))) &&
            x*x + y*y + z*z < 25 ? mob : NULL;
    }
    return NULL;
}

static SurvivalMob *trade_merchant(const Client *c) { return visible_merchant(c, c->survival.merchant_id); }

static void send_merchant_offers(Client *c, const SurvivalMob *mob)
{
    Packet p;
    p.len = 0;
    u8(&p, CB_TRADES);
    var(&p, 2);
    var(&p, ARRAY_COUNT(merchant_offers));
    for (unsigned i = 0; i < ARRAY_COUNT(merchant_offers); ++i) {
        var(&p, merchant_offers[i].input.item);
        var(&p, merchant_offers[i].input.count);
        var(&p, 0); /* Exact component matcher. */
        write_survival_stack(&p, merchant_offers[i].output);
        u8(&p, 0); /* No second input. */
        u8(&p, mob->trade_uses[i] >= merchant_offers[i].limit);
        be(&p, mob->trade_uses[i], 4);
        be(&p, merchant_offers[i].limit, 4);
        be(&p, 0, 4); /* Villager experience. */
        be(&p, 0, 4); /* Special price. */
        f32(&p, 0);
        be(&p, 0, 4); /* Demand. */
    }
    var(&p, 1);
    var(&p, 0);
    u8(&p, 1);
    u8(&p, 1);
    send_packet(c, &p);
}

static void sync_survival_trade(Client *c, const SurvivalMob *mob, bool offers)
{
    unsigned i = c->survival.selected_offer;
    SurvivalStack input = c->survival.slots[1];
    c->survival.merchant_preview = (SurvivalStack){0};
    if (i < ARRAY_COUNT(merchant_offers) && mob->trade_uses[i] < merchant_offers[i].limit &&
        input.item == merchant_offers[i].input.item && input.count >= merchant_offers[i].input.count)
        c->survival.merchant_preview = merchant_offers[i].output;
    if (offers) send_merchant_offers(c, mob);
    inventory(c);
}

static void open_survival_trade(Client *c, uint32_t id, uint64_t now)
{
    SurvivalMob *mob = visible_merchant(c, id);
    if (!mob || c->survival.merchant_id == id) return;
    if (!survival_attack_clear(c->x, c->y + 1.62, c->z, mob->x - c->x,
                               mob->y + 1 - (c->y + 1.62), mob->z - c->z)) return;
    close_survival_menu(c, true);
    close_personal_crafting(c, now);
    if (c->survival.slots[1].count) return;
    c->survival.merchant_id = id;
    c->survival.selected_offer = ARRAY_COUNT(merchant_offers);
    Packet p = {.data = {CB_OPEN_SCREEN, 2, 19}, .len = 3}; /* Merchant menu. */
    nbt_text(&p, "Village Trader");
    send_packet(c, &p);
    sync_survival_trade(c, mob, true);
}

static void select_survival_trade(Client *c, unsigned offer, uint64_t now)
{
    (void)now;
    SurvivalMob *mob = trade_merchant(c);
    if (!mob || offer >= ARRAY_COUNT(merchant_offers)) return;
    SurvivalStack *input = &c->survival.slots[1];
    unsigned item = merchant_offers[offer].input.item;
    if (input->count && input->item != item) {
        if (!add_survival_item(c->survival.slots, input->item, input->count)) {
            sync_survival_trade(c, mob, false);
            return;
        }
        *input = (SurvivalStack){0};
    }
    c->survival.selected_offer = offer;
    unsigned need = merchant_offers[offer].input.count;
    for (unsigned i = 9; i < 45 && input->count < need; ++i) {
        SurvivalStack *slot = &c->survival.slots[i];
        if (slot->item == item) put_in_slot(input, slot, need - input->count);
    }
    sync_survival_trade(c, mob, false);
    equipment(NULL, c);
}

static void survival_trade_click(Client *c, int index, unsigned button, unsigned action, uint64_t now)
{
    SurvivalMob *mob = trade_merchant(c);
    if (!mob) { close_survival_menu(c, true); return; }
    unsigned offer = c->survival.selected_offer;
    SurvivalStack *input = &c->survival.slots[1], *cursor = &c->survival.cursor;
    bool exchanged = false;
    if (index == 2 && offer < ARRAY_COUNT(merchant_offers) &&
        ((action == 0 && button <= 1) || action == 1)) {
        SurvivalStack cost = merchant_offers[offer].input, reward = merchant_offers[offer].output;
        while (mob->trade_uses[offer] < merchant_offers[offer].limit &&
               input->item == cost.item && input->count >= cost.count) {
            if (action == 1) {
                if (!add_survival_item(c->survival.slots, reward.item, reward.count)) break;
            } else {
                if ((cursor->count && cursor->item != reward.item) ||
                    cursor->count + reward.count > stack_limit(reward.item)) break;
                put_in_slot(cursor, &reward, reward.count);
            }
            decrease_stack(input, cost.count);
            ++mob->trade_uses[offer];
            exchanged = true;
            if (action == 0) break;
        }
    } else if (index >= 0 && index < 39 && index != 1 && index != 2) {
        SurvivalStack *slot = survival_slot(c, (unsigned)index);
        if (action == 0 && button <= 1) {
            if (!cursor->count && button) put_in_slot(cursor, slot, (slot->count + 1) / 2);
            else if (!cursor->count || (slot->count && slot->item != cursor->item)) {
                SurvivalStack previous = *cursor;
                *cursor = *slot;
                *slot = previous;
            } else put_in_slot(slot, cursor, button ? 1 : cursor->count);
        } else if (action == 1 && slot->count && index == 0) {
            if (add_survival_item(c->survival.slots, slot->item, slot->count)) *slot = (SurvivalStack){0};
        } else if (action == 1 && offer < ARRAY_COUNT(merchant_offers) &&
                   slot->item == merchant_offers[offer].input.item) put_in_slot(input, slot, slot->count);
    }
    if (exchanged) {
        if (!mob->restock_at) mob->restock_at = now + 300000;
        mob_sound(mob, "yes", 0.8f, now);
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *other = &clients[i];
            if (other != c && playing(other) && other->survival.merchant_id == mob->id)
                sync_survival_trade(other, mob, true);
        }
    }
    sync_survival_trade(c, mob, exchanged);
    equipment(NULL, c);
}

static bool spawn_village_merchant(Client *c, uint64_t now)
{
    Cabin cabin = nearby_cabin((int)floor(c->x), (int)floor(c->z));
    double x, y, z;
    if (world_generator >= 2 && cabin.exists && fabs(c->y - cabin.elevation) <= 10) {
        x = cabin.x + 7.5; y = cabin.elevation + 1; z = cabin.z + 4.5;
    } else {
        if (c->x * c->x + c->z * c->z > 32 * 32) return false;
        x = 8.5; z = -5.5; y = surface_height(8, -6) + 1;
        for (int offset = 0; offset < 5 && !survival_body_clear(x,y,z,false); ++offset) {
            x = 9.5 + offset;
            y = surface_height((int)x, -6) + 1;
        }
        if (fabs(c->y - y) > 10) return false;
    }
    SurvivalMob *empty = NULL;
    for (size_t i = 0; i < ARRAY_COUNT(survival_mobs); ++i) {
        SurvivalMob *mob = &survival_mobs[i];
        if (!mob->id) empty = mob;
        else if (mob->type == SURVIVAL_VILLAGER && mob->x == x && mob->z == z) return false;
    }
    if (!empty || !survival_body_clear(x, y, z, false)) return false;
    *empty = (SurvivalMob){.id = ++next_entity_id, .type = SURVIVAL_VILLAGER,
                          .x = x, .y = y, .z = z, .health = 20, .next_sound = now + 1500};
    return true;
}

static void restock_village_merchant(SurvivalMob *mob, uint64_t now)
{
    if (!mob->restock_at || now < mob->restock_at) return;
    mob->restock_at = 0;
    memset(mob->trade_uses, 0, sizeof(mob->trade_uses));
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (playing(c) && c->survival.merchant_id == mob->id) sync_survival_trade(c, mob, true);
    }
}
#endif
