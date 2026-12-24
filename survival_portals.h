#ifndef PVP_SURVIVAL_PORTALS_H
#define PVP_SURVIVAL_PORTALS_H

static bool nether_portal_frame(int x, int y, int z, bool axis_z, WorldEdit interior[6]);

static bool portal_has_frame(int x, int y, int z, unsigned state)
{
    bool axis_z = state == S_NETHER_PORTAL + 1;
    for (int col = 1; col <= 2; ++col)
        for (int row = 1; row <= 3; ++row) {
            WorldEdit edits[6];
            if (nether_portal_frame(x - (axis_z ? 0 : col), y - row, z - (axis_z ? col : 0),
                                    axis_z, edits)) return true;
        }
    return false;
}

static void survival_change_dimension(Client *c, unsigned target, bool portal, uint64_t now)
{
    if (c->dimension == target || target >= DIM_COUNT) return;
    unsigned previous = c->dimension;
    close_survival_menu(c, true);
    clear_mob_visibility(c);
    clear_drop_visibility(c);
    Packet p = {.data = {CB_REMOVE, 1}, .len = 2};
    var(&p, c->id);
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *viewer = &clients[i];
        if (playing(viewer) && c != viewer && viewer->dimension == previous) send_packet(viewer, &p);
    }

    if (previous == DIM_OVERWORLD && portal) {
        c->survival.return_x = c->x;
        c->survival.return_y = c->y;
        c->survival.return_z = c->z;
        c->survival.has_return = true;
    }
    c->dimension = active_dimension = target;
    c->survival.chunks_sent = false;
    c->survival.chunk_batches = 0;
    c->survival.digging = false;
    c->swimming = false;
    c->eating = false;
    c->survival.sleep_until = 0;
    c->survival.portal_started = 0;
    c->survival.portal_until = now + 5000;
    if (target == DIM_OVERWORLD) {
        survival_spawn(c);
        if (portal && c->survival.has_return &&
            survival_body_clear(c->survival.return_x, c->survival.return_y, c->survival.return_z, false)) {
            c->x = c->survival.return_x;
            c->y = c->survival.return_y;
            c->z = c->survival.return_z;
        } else if (!portal && c->survival.has_home &&
                   survival_body_clear(c->survival.home_x, c->survival.home_y, c->survival.home_z, false)) {
            move_to_survival_home(c);
        }
    } else {
        c->x = .5; c->y = 65; c->z = 1.5;
        /* Pick another part of the landing platform if players built over spawn. */
        for (int z = -3; z <= 3; ++z)
            for (int x = -3; x <= 3 && !survival_body_clear(c->x,c->y,c->z,false); ++x)
                if (survival_body_clear(x+.5,65,z+.5,false) &&
                    survival_solid(survival_block(x,64,z))) { c->x=x+.5; c->z=z+.5; }
    }
    c->survival.fall_top = c->y;
    if (c->survival.air_used) { c->survival.air_used = 0; sync_survival_air(c); }
    c->grounded = true;
    p.len = 0;
    u8(&p, CB_RESPAWN);
    write_spawn_info(&p, c);
    u8(&p, 3); /* Keep attributes and entity metadata. */
    send_packet(c, &p);
    teleport(c, now);
    p.len = 0;
    u8(&p, CB_GAME_EVENT);
    u8(&p, 13); /* Start waiting for level chunks. */
    f32(&p, 0);
    send_packet(c, &p);
    survival_time(c, now);
    inventory(c);
    set_health(c, c->health);
    send_chunks(c);
    cancel_distant_chunk_work();
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *other = &clients[i];
        if (!playing(other) || other == c || other->dimension != target) continue;
        show_player(other, c);
        show_player(c, other);
    }
    save_survival_player(c);
}

static bool tick_survival_portals(Client *c, uint64_t now)
{
    if (c->pending_teleport || now < c->survival.portal_until) return false;
    int x = (int)floor(c->x), y = (int)floor(c->y + .15), z = (int)floor(c->z);
    unsigned state = survival_block(x, y, z);
    if (state != S_NETHER_PORTAL && state != S_NETHER_PORTAL + 1 && state != S_END_PORTAL) {
        c->survival.portal_started = 0;
        if (lava_state(state) && now >= c->hurt_until) {
            c->hurt_until = now + 500;
            if (c->health <= 4) { survival_death(c, now); return true; }
            set_health(c, c->health - 4);
            combat_sound(c, "minecraft:entity.player.hurt_on_fire", now);
        }
        return false;
    }
    if (!c->survival.portal_started) c->survival.portal_started = now;
    if (state == S_END_PORTAL && c->dimension == DIM_END) {
        DimensionStructure city = dimension_structure(END_CITY, 4, 0);
        bool departure = x == 3 && y == 65 && z == -3;
        bool arrival = x == city.x && y == city.y + 1 && z == city.z;
        if (departure || arrival) {
            close_survival_menu(c, true);
            survival_stop_eating(c);
            double tx = departure ? city.x + .5 : 2.5;
            double ty = departure ? city.y + 1 : 65;
            double tz = departure ? city.z + 2.5 : -2.5;
            if (!survival_body_clear(tx, ty, tz, false) ||
                !survival_solid(survival_block((int)floor(tx), (int)ty - 1, (int)floor(tz)))) {
                c->survival.portal_until = now + 1500;
                message(c, "The destination is blocked.", false);
                return false;
            }
            c->x = tx; c->y = ty; c->z = tz;
            c->survival.fall_top = ty;
            c->survival.portal_started = 0;
            c->survival.portal_until = now + 3500;
            c->survival.digging = false;
            c->grounded = true;
            c->moved = true;
            teleport(c, now);
            send_chunks(c);
            save_survival_player(c);
            return true;
        }
        survival_change_dimension(c, DIM_OVERWORLD, true, now);
        return true;
    }
    if (state == S_END_PORTAL && c->dimension == DIM_OVERWORLD) {
        survival_change_dimension(c, DIM_END, true, now);
        return true;
    }
    if (now - c->survival.portal_started < 1200 || c->dimension == DIM_END) return false;
    if (!portal_has_frame(x, y, z, state)) {
        if (store_world_edit(x, y, z, 0, true)) survival_block_packet(NULL, x, y, z, 0);
        return false;
    }
    survival_change_dimension(c, c->dimension == DIM_NETHER ? DIM_OVERWORLD : DIM_NETHER, true, now);
    return true;
}

static bool commit_survival_portal(WorldEdit *edits, unsigned count)
{
    if (!store_world_edits(edits, count, true)) return false;
    for (unsigned i = 0; i < count; ++i)
        survival_block_packet(NULL, edits[i].x, edits[i].y, edits[i].z, edits[i].state);
    return true;
}

static bool nether_portal_frame(int x, int y, int z, bool axis_z, WorldEdit interior[6])
{
    unsigned count = 0;
    for (int row = 0; row < 5; ++row)
        for (int col = 0; col < 4; ++col) {
            int bx = x + (axis_z ? 0 : col), by = y + row, bz = z + (axis_z ? col : 0);
            if (!world_coordinates(bx, by, bz)) return false;
            bool side = col == 0 || col == 3, cap = row == 0 || row == 4;
            if (side && cap) continue; /* Corners are optional. */
            unsigned block = survival_block(bx, by, bz);
            if (side || cap) { if (block != S_OBSIDIAN) return false; }
            else {
                if (block && block != S_NETHER_PORTAL && block != S_NETHER_PORTAL + 1) return false;
                interior[count++] = (WorldEdit){.x=bx,.y=by,.z=bz,.state=S_NETHER_PORTAL + axis_z};
            }
        }
    return true;
}

static void ignite_survival_portal(Client *c, int x, int y, int z, uint64_t now)
{
    if (now < c->survival.next_edit || active_dimension == DIM_END) return;
    for (unsigned axis = 0; axis < 2; ++axis)
        for (int offset = 0; offset < 4; ++offset)
            for (int row = 0; row < 5; ++row) {
                WorldEdit inside[6];
                if (!nether_portal_frame(x - (axis ? 0 : offset), y - row,
                                         z - (axis ? offset : 0), axis, inside)) continue;
                if (commit_survival_portal(inside, ARRAY_COUNT(inside))) {
                    c->survival.next_edit = now + 250;
                    play_sound(x+.5,y+.5,z+.5,"minecraft:item.flintandsteel.use",4,1,1,now);
                }
                return;
            }
    message(c, "Light a 4×5 obsidian frame to open a Nether portal.", false);
}

static void activate_end_frame(Client *c, int x, int y, int z, SurvivalStack *held, uint64_t now)
{
    if (now < c->survival.next_edit || active_dimension != DIM_OVERWORLD || y != end_vault_floor() + 1) return;
    int dx = abs(x - END_VAULT_X), dz = abs(z - END_VAULT_Z);
    if (!((dx == 2 && dz <= 1) || (dz == 2 && dx <= 1))) return;
    unsigned state = survival_block(x, y, z);
    if (state < S_END_FRAME + 4 || state > S_END_FRAME + 7) return;
    WorldEdit edits[10] = {{.x=x,.y=y,.z=z,.state=state-4}};
    bool complete = true;
    for (int rz = -2; rz <= 2; ++rz)
        for (int rx = -2; rx <= 2; ++rx) {
            if (!((abs(rx) == 2 && abs(rz) <= 1) || (abs(rz) == 2 && abs(rx) <= 1))) continue;
            int bx = END_VAULT_X + rx, bz = END_VAULT_Z + rz;
            if (bx == x && bz == z) continue;
            unsigned frame = survival_block(bx, y, bz);
            if (frame < S_END_FRAME || frame >= S_END_FRAME + 4) complete = false;
        }
    unsigned count = 1;
    if (complete)
        for (int rz = -1; rz <= 1; ++rz)
            for (int rx = -1; rx <= 1; ++rx)
                edits[count++] = (WorldEdit){.x=END_VAULT_X+rx,.y=y,.z=END_VAULT_Z+rz,.state=S_END_PORTAL};
    if (!commit_survival_portal(edits, count)) return;
    decrease_stack(held, 1);
    c->survival.next_edit = now + 125;
    inventory(c);
    equipment(NULL, c);
    if (complete) message(c, "The portal to the End is open.", false);
}
#endif
