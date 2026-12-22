#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "survival.h"

#define VERSION "1.21.10"
#define PROTOCOL 773
#define MAX_PLAYERS 8
#define MAX_CLIENTS 32
#define INPUT_LIMIT 16384
#define OUTPUT_LIMIT (4 * 1024 * 1024)
#define VIEW_DISTANCE 2
#define MAX_VIEW_DISTANCE 32
#define CHUNK_WINDOW (2 * MAX_VIEW_DISTANCE + 1)
#define CHUNK_WINDOW_CELLS (CHUNK_WINDOW * CHUNK_WINDOW)
#define SECTION_COUNT 24
#define ARENA_FLOOR 64
#define ARENA_EDGE 10.71
#define KILLS_TO_WIN 5
#define TICK_MS 50
#define STATS_INTERVAL_MS 5000
#define HURT_WINDOW_MS (10 * TICK_MS)
#define SHIELD_RAISE_MS (5 * TICK_MS)
#define SHIELD_DISABLE_TICKS 100
#define COPY_DURATION_MS 15000
#define COPY_FRAMES (COPY_DURATION_MS / TICK_MS)
#define DEGREES_PER_RADIAN (180.0 / 3.141592653589793)
#define REACH_HISTORY 8
#define VIOLATION_LIMIT 12
#define PLAYER_HALF_WIDTH 0.30
#define MELEE_REACH 3.0
#define DEFAULT_BOT_LEVEL 3
#define WORLD "minecraft:overworld"
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Clientbound play packet IDs for protocol 773. */
enum {
    CB_SPAWN = 0x01, CB_SWING = 0x02, CB_BLOCK_ACK = 0x04,
    CB_BLOCK_UPDATE = 0x08, CB_DIFFICULTY = 0x0a,
    CB_BATCH_END = 0x0b, CB_BATCH_START = 0x0c, CB_COMMANDS = 0x10,
    CB_CLOSE_WINDOW = 0x11, CB_INVENTORY = 0x12, CB_CONTAINER_DATA = 0x13,
    CB_SET_SLOT = 0x14, CB_COOLDOWN = 0x16, CB_DAMAGE = 0x19,
    CB_DISCONNECT = 0x20, CB_ENTITY_STATUS = 0x22, CB_ENTITY_POSITION = 0x23, CB_UNLOAD_CHUNK = 0x25,
    CB_GAME_EVENT = 0x26, CB_HURT = 0x29, CB_KEEPALIVE = 0x2b,
    CB_CHUNK = 0x2c, CB_PARTICLE = 0x2e, CB_UPDATE_LIGHT = 0x2f, CB_JOIN = 0x30, CB_TRADES = 0x32, CB_MOVE_LOOK = 0x34,
    CB_OPEN_SCREEN = 0x39, CB_ABILITIES = 0x3e,
    CB_TAB_REMOVE = 0x43, CB_TAB_UPDATE = 0x44, CB_TELEPORT = 0x46,
    CB_REMOVE = 0x4b, CB_CLEAR_EFFECT = 0x4c, CB_RESPAWN = 0x50, CB_HEAD = 0x51, CB_CHUNK_CENTER = 0x5c,
    CB_SPAWN_POINT = 0x5f, CB_DISPLAY_OBJECTIVE = 0x60, CB_METADATA = 0x61, CB_VELOCITY = 0x63,
    CB_EQUIPMENT = 0x64, CB_EXPERIENCE = 0x65, CB_HEALTH = 0x66,
    CB_HELD_SLOT = 0x67, CB_OBJECTIVE = 0x68, CB_SET_SCORE = 0x6c,
    CB_TIME = 0x6f, CB_SOUND = 0x73, CB_MESSAGE = 0x77,
    CB_TAB_HEADER = 0x78, CB_COLLECT = 0x7a, CB_EFFECT = 0x82
};

enum {
    SB_TELEPORT_ACK = 0x00, SB_COMMAND = 0x06, SB_CHAT = 0x08,
    SB_CHUNK_BATCH_RECEIVED = 0x0a, SB_TICK_END = 0x0c,
    SB_CONTAINER_CLICK = 0x11, SB_CLOSE_WINDOW = 0x12,
    SB_INTERACT = 0x19, SB_KEEPALIVE = 0x1b, SB_MOVE = 0x1d,
    SB_MOVE_LOOK = 0x1e, SB_LOOK = 0x1f, SB_GROUND = 0x20, SB_DIG = 0x28,
    SB_PLAYER_ACTION = 0x29, SB_PLAYER_INPUT = 0x2a,
    SB_SELECT_TRADE = 0x32, SB_HELD_SLOT = 0x34, SB_SWING = 0x3c, SB_USE_ON = 0x3f, SB_USE_ITEM = 0x40
};

enum { AIR = 0, STONE = 1, ANDESITE = 7, SMOOTH_STONE = 13278,
       BLUE_CONCRETE = 14839, RED_CONCRETE = 14842, DEEPSLATE = 28135 };
enum { IRON_SWORD = 931, IRON_AXE = 934, IRON_HELMET = 966, IRON_CHESTPLATE = 967,
       IRON_LEGGINGS = 968, IRON_BOOTS = 969, GOLDEN_APPLE = 986, SHIELD = 1290,
       TOTEM = 1291, PLAYER_ENTITY = 151 };
enum Gear { SWORD, AXE, OFFHAND, HELMET, CHESTPLATE, LEGGINGS, BOOTS, GEAR_COUNT };
enum { REGENERATION = 9, FIRE_RESISTANCE = 11, ABSORPTION = 21 };
enum State { HANDSHAKE, STATUS, LOGIN, LOGIN_ACK, KNOWN_PACKS, CONFIG_ACK, PLAY };
enum CopyMode { COPY_OFF, COPY_RECORDING, COPY_APPROACH, COPY_REPLAY };
enum { COPY_SWING_MAIN = 1, COPY_SWING_OFF = 2, COPY_ATTACK = 4 };

typedef struct { uint8_t data[196608]; size_t len; } Packet;
typedef struct { const uint8_t *data; size_t len, pos; bool bad; } Reader;
typedef struct { double x, y, z; } Velocity;
typedef struct { double x, y, z, height; uint64_t time; } CombatPose;
typedef struct {
    uint64_t turn_at, last_hit_at, target_spawn_at, last_notice_at[2];
    double turn_degrees, target_yaw, target_pitch, error_yaw, error_pitch;
    uint32_t target_id;
    unsigned snap_hits, tracked_hits;
} AimEvidence;
typedef struct {
    double tokens;
    uint64_t updated_at;
    bool initialized;
} RateLimit;
typedef struct {
    float forward, side, height, yaw_offset, pitch;
    uint8_t slot, actions;
    bool grounded, sprinting, sneaking, using_shield, eating;
} CopyFrame;

typedef struct {
    int fd;
    enum State state;
    unsigned dimension;
    bool closed, drain, grounded, falling, sprinting, moved, status_sent;
    bool using_shield, sneaking, armored, eating, totem;
    bool ping_sampled, web_operator;
    uint8_t input[INPUT_LIMIT], *output, uuid[16];
    size_t input_len, output_start, output_end, output_capacity;
    char name[17];
    uint32_t id, pending_teleport, teleport_id, inventory_revision;
    uint64_t deadline, next_ping, pending_ping, last_hit, hurt_until, protected_until, move_at, next_chat;
    uint64_t joined_at;
    uint64_t charge_at, velocity_at, knockback_until, shield_raised_at, shield_disabled_until;
    uint64_t eat_until, regen_until, next_regen, absorption_until, fire_resist_until;
    Velocity velocity;
    double x, y, z, move_budget;
    float yaw, pitch, health, last_damage, absorption;
    unsigned kills, slot, spawn, apples, absorption_level, bot_level;
    uint16_t wear[GEAR_COUNT];
    struct {
        SurvivalStack slots[SURVIVAL_SLOTS], cursor, table[10];
        WorldContainer *container;
        SurvivalStack merchant_preview, merchant_empty;
        uint32_t merchant_id;
        unsigned selected_offer;
        int chunk_x, chunk_z, dig_x, dig_y, dig_z;
        int table_x, table_y, table_z;
        double home_x, home_y, home_z;
        uint64_t next_edit, dig_at, next_save, next_meal, last_time_sync, next_food_tick, sleep_until;
        uint64_t portal_started, portal_until;
        double return_x, return_y, return_z;
        bool has_return;
        unsigned dig_state, food, exertion;
        unsigned chunk_pending, chunk_batches;
        uint8_t chunk_state[CHUNK_WINDOW_CELLS];
        uint64_t drag_slots;
        unsigned drag_kind;
        double fall_top;
        bool chunks_sent, digging, crafting_table, has_home;
    } survival;
    struct {
        CombatPose poses[REACH_HISTORY];
        size_t pose_count, pose_index;
        uint64_t teleported_at, airborne_since, air_sample_at, ping_ms;
        uint64_t violation_at, aim_until, aim_target_teleport;
        unsigned air_samples, violations;
        uint32_t aim_target;
        double ground_x, ground_z, jump_peak;
        RateLimit packets, attacks;
        AimEvidence aim;
    } anticheat;
} Client;

static Client clients[MAX_CLIENTS];
static struct {
    Client player;
    Client *opponent;
    double push_x, push_z, vertical_speed;
    uint64_t next_swing, next_jump, next_dodge, dodge_until, axe_until, engaged_at;
    struct {
        enum CopyMode mode;
        CopyFrame frames[COPY_FRAMES];
        size_t count, index;
        unsigned actions;
        double x, z, heading, start_distance;
        uint64_t record_until, approach_until;
    } copy;
} training;
typedef struct {
    const char *name;
    unsigned swing_ms, jump_ms, dodge_ms, reaction_ms;
    double speed, reach, strafe, turn_degrees;
} BotDifficulty;

static const BotDifficulty bot_difficulties[] = {
    {"lt5", 1750,    0,    0, 550, 0.15, 2.20, 0.025,  22},
    {"ht5", 1450, 3600,    0, 400, 0.18, 2.35, 0.045,  30},
    {"lt3", 1200, 2400, 1900, 275, 0.21, 2.55, 0.065,  45},
    {"ht3", 1000, 1700, 1400, 175, 0.24, 2.70, 0.085,  65},
    {"lt1",  825, 1250, 1000, 100, 0.27, 2.85, 0.105,  90},
    {"ht1",  675,  950,  800,   0, 0.30, 3.00, 0.125, 180}
};

static unsigned bot_level(const Client *c)
{
    return c->bot_level ? c->bot_level : DEFAULT_BOT_LEVEL;
}
static Packet chunks[(VIEW_DISTANCE * 2 + 1) * (VIEW_DISTANCE * 2 + 1)];
static uint32_t damage_player_attack;
static unsigned live_players;
static bool anticheat_enabled;
static int dashboard_read_fd = -1, dashboard_write_fd = -1;
static bool dashboard_managed;
static int survival_view_distance = VIEW_DISTANCE;
static uint32_t next_entity_id;
static volatile sig_atomic_t shutdown_requested;
static struct {
    uint64_t started_at, sample_at, cpu_us;
    uint64_t tick_ns, max_tick_ns, received_bytes, sent_bytes;
    unsigned long peak_rss_kib;
    unsigned ticks;
    double tps, cpu_percent, average_ms, maximum_ms, inbound_kib, outbound_kib;
    unsigned long rss_kib;
    bool cpu_valid, sampled;
} performance;

static void request_shutdown(int signal_number)
{
    (void)signal_number;
    shutdown_requested = 1;
}
static const struct { unsigned item, max_damage, slot, armor; } gear[GEAR_COUNT] = {
    [SWORD] = {IRON_SWORD, 250, 36, 0}, [AXE] = {IRON_AXE, 250, 37, 0},
    [OFFHAND] = {SHIELD, 336, 45, 0}, [HELMET] = {IRON_HELMET, 165, 5, 2},
    [CHESTPLATE] = {IRON_CHESTPLATE, 240, 6, 6}, [LEGGINGS] = {IRON_LEGGINGS, 225, 7, 5},
    [BOOTS] = {IRON_BOOTS, 195, 8, 2}
};
static const double spawn_positions[MAX_PLAYERS][2] = {
    {-8.5, 0.5}, {8.5, 0.5}, {0.5, -8.5}, {0.5, 8.5},
    {-7.5, -7.5}, {7.5, 7.5}, {-7.5, 7.5}, {7.5, -7.5}
};

static uint64_t monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static uint64_t milliseconds(void)
{
    return monotonic_ns() / 1000000;
}

static void bytes(Packet *p, const void *data, size_t len)
{
    if (len > sizeof(p->data) - p->len) abort();
    memcpy(p->data + p->len, data, len);
    p->len += len;
}

static void u8(Packet *p, uint8_t value) { bytes(p, &value, 1); }

static void be(Packet *p, uint64_t value, unsigned count)
{
    while (count > 0) u8(p, (uint8_t)(value >> (8 * --count)));
}

static void var(Packet *p, uint32_t value)
{
    while (value >= 128) {
        u8(p, (uint8_t)(value | 128));
        value >>= 7;
    }
    u8(p, (uint8_t)value);
}

static void string(Packet *p, const char *value)
{
    size_t len = strlen(value);
    var(p, (uint32_t)len);
    bytes(p, value, len);
}

static void f32(Packet *p, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    be(p, bits, 4);
}

static void f64(Packet *p, double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    be(p, bits, 8);
}

static bool done(const Reader *r) { return !r->bad && r->pos == r->len; }

static uint64_t read_be(Reader *r, unsigned count)
{
    if (count > r->len - r->pos) {
        r->bad = true;
        return 0;
    }
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) value = (value << 8) | r->data[r->pos++];
    return value;
}

static uint32_t read_var(Reader *r)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 5; ++i) {
        uint8_t byte = (uint8_t)read_be(r, 1);
        if (r->bad || (i == 4 && byte > 15)) break;
        value |= (uint32_t)(byte & 127) << (7 * i);
        if (!(byte & 128)) return value;
    }
    r->bad = true;
    return 0;
}

static bool read_string(Reader *r, char *out, size_t capacity)
{
    size_t len = read_var(r);
    if (r->bad || len >= capacity || len > r->len - r->pos ||
        memchr(r->data + r->pos, 0, len)) {
        r->bad = true;
        return false;
    }
    memcpy(out, r->data + r->pos, len);
    out[len] = '\0';
    r->pos += len;
    return true;
}

static float read_float(Reader *r)
{
    uint32_t bits = (uint32_t)read_be(r, 4);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static double read_double(Reader *r)
{
    uint64_t bits = read_be(r, 8);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/* Each client has an independent, bounded queue for partial TCP writes. */
static void send_packet(Client *c, const Packet *p)
{
    if (c->fd < 0 || c->closed || c->drain) return;
    uint8_t prefix[5];
    size_t prefix_len = 0;
    uint32_t len = (uint32_t)p->len;
    do {
        prefix[prefix_len++] = (uint8_t)((len & 127) | (len >= 128 ? 128 : 0));
        len >>= 7;
    } while (len);

    size_t used = c->output_end - c->output_start;
    size_t append = prefix_len + p->len;
    if (append > OUTPUT_LIMIT - used) {
        c->closed = true;
        return;
    }
    if (append > c->output_capacity - c->output_end && c->output_start) {
        memmove(c->output, c->output + c->output_start, used);
        c->output_start = 0;
        c->output_end = used;
    }
    if (append > c->output_capacity - c->output_end) {
        size_t cap = c->output_capacity ? c->output_capacity : 4096;
        while (cap < used + append) cap *= 2;
        uint8_t *updated = realloc(c->output, cap);
        if (!updated) {
            c->closed = true;
            return;
        }
        c->output = updated;
        c->output_capacity = cap;
    }
    memcpy(c->output + c->output_end, prefix, prefix_len);
    c->output_end += prefix_len;
    memcpy(c->output + c->output_end, p->data, p->len);
    c->output_end += p->len;
}

static void empty_packet(Client *c, uint8_t id)
{
    Packet p = {.data = {id}, .len = 1};
    send_packet(c, &p);
}

static bool playing(const Client *c)
{
    return c->fd >= 0 && c->state == PLAY && !c->closed && !c->drain;
}

static void broadcast(const Packet *p, const Client *except)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c) || c == except) continue;
        bool local = p->data[0] == CB_ENTITY_POSITION || p->data[0] == CB_HEAD ||
                     p->data[0] == CB_EQUIPMENT || p->data[0] == CB_SWING ||
                     p->data[0] == CB_METADATA || p->data[0] == CB_ENTITY_STATUS ||
                     p->data[0] == CB_VELOCITY || p->data[0] == CB_DAMAGE;
        if (!survival_mode || !local || c->dimension == active_dimension) send_packet(c, p);
    }
}

static void assign_uuid(Client *c)
{
    c->uuid[6] = 0x80;
    c->uuid[8] = 0x80;
    for (unsigned i = 0; i < 4; ++i) c->uuid[15 - i] = (uint8_t)(c->id >> (8 * i));
}

static void nbt_text(Packet *p, const char *text)
{
    size_t len = strlen(text);
    u8(p, 8); /* Network NBT string */
    be(p, len, 2);
    bytes(p, text, len);
}

static void message(Client *c, const char *text, bool action_bar)
{
    Packet p = {.data = {CB_MESSAGE}, .len = 1};
    nbt_text(&p, text);
    u8(&p, action_bar);
    if (c) send_packet(c, &p);
    else broadcast(&p, NULL);
}

static const char sidebar_objective[] = "server";
enum SidebarRow { SIDEBAR_KILLS = 1, SIDEBAR_ONLINE, SIDEBAR_TPS, SIDEBAR_PING, SIDEBAR_NAME };

static void sidebar_row(Client *viewer, enum SidebarRow row, const char *text)
{
    static const char *const names[] = {
        [SIDEBAR_KILLS] = "kills", [SIDEBAR_ONLINE] = "online", [SIDEBAR_TPS] = "tps",
        [SIDEBAR_PING] = "ping", [SIDEBAR_NAME] = "player"
    };
    Packet p;
    p.len = 0;
    u8(&p, CB_SET_SCORE);
    string(&p, names[row]);
    string(&p, sidebar_objective);
    var(&p, row);
    u8(&p, 1);
    nbt_text(&p, text);
    u8(&p, 0); /* Inherit the objective's blank number format. */
    if (viewer) send_packet(viewer, &p);
    else broadcast(&p, NULL);
}

static void sidebar_online(void)
{
    char text[32];
    snprintf(text, sizeof(text), "Online: %u/%u", live_players, MAX_PLAYERS);
    sidebar_row(NULL, SIDEBAR_ONLINE, text);
}

static void format_ping(const Client *player, char *text, size_t size)
{
    if (player->ping_sampled) snprintf(text, size, "%" PRIu64 " ms", player->anticheat.ping_ms);
    else snprintf(text, size, "-- ms");
}

static void sidebar_ping(Client *c)
{
    char text[40] = "Ping: ";
    format_ping(c, text + 6, sizeof(text) - 6);
    sidebar_row(c, SIDEBAR_PING, text);
}

static void send_hud_tps(Client *viewer)
{
    Packet p = {.data = {CB_TAB_HEADER}, .len = 1};
    char footer[48] = "TPS: sampling...";
    if (performance.sampled)
        snprintf(footer, sizeof(footer), "TPS: %.2f / %u", performance.tps, 1000u / TICK_MS);
    nbt_text(&p, "");
    nbt_text(&p, footer);
    if (viewer) send_packet(viewer, &p);
    else broadcast(&p, NULL);
    sidebar_row(viewer, SIDEBAR_TPS, footer);
}

static void start_sidebar(Client *c)
{
    Packet p;
    p.len = 0;
    u8(&p, CB_OBJECTIVE);
    string(&p, sidebar_objective);
    u8(&p, 0); /* Create objective. */
    nbt_text(&p, survival_mode ? "Survival" : "PvP Arena");
    var(&p, 0); /* Integer display. */
    u8(&p, 1);
    var(&p, 0); /* Blank number format. */
    send_packet(c, &p);
    p.len = 0;
    u8(&p, CB_DISPLAY_OBJECTIVE);
    var(&p, 1); /* Right sidebar. */
    string(&p, sidebar_objective);
    send_packet(c, &p);

    char text[32];
    snprintf(text, sizeof(text), "Player: %s", c->name);
    sidebar_row(c, SIDEBAR_NAME, text);
    sidebar_ping(c);
    send_hud_tps(c);
}

static uint64_t process_cpu_us(const struct rusage *usage)
{
    return ((uint64_t)usage->ru_utime.tv_sec + (uint64_t)usage->ru_stime.tv_sec) * 1000000 +
           (uint64_t)usage->ru_utime.tv_usec + (uint64_t)usage->ru_stime.tv_usec;
}

static void start_performance(uint64_t now)
{
    struct rusage usage;
    performance.started_at = performance.sample_at = now;
    performance.cpu_valid = getrusage(RUSAGE_SELF, &usage) == 0;
    if (performance.cpu_valid) performance.cpu_us = process_cpu_us(&usage);
}

static bool read_rss_kib(unsigned long *rss)
{
    FILE *file = fopen("/proc/self/status", "r");
    if (!file) return false;
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "VmRSS: %lu kB", rss) == 1) {
            found = true;
            break;
        }
    }
    fclose(file);
    return found;
}

static void record_tick(uint64_t duration_ns)
{
    ++performance.ticks;
    performance.tick_ns += duration_ns;
    if (duration_ns > performance.max_tick_ns) performance.max_tick_ns = duration_ns;
}

static void report_performance(uint64_t now)
{
    uint64_t elapsed = now - performance.sample_at;
    if (elapsed < STATS_INTERVAL_MS) return;

    performance.tps = fmin(1000.0 / TICK_MS, performance.ticks * 1000.0 / elapsed);
    performance.sampled = true;
    char cpu[32] = "n/a", memory[32] = "n/a", peak[32] = "n/a";
    struct rusage usage;
    bool have_usage = getrusage(RUSAGE_SELF, &usage) == 0;
    if (have_usage) {
        uint64_t cpu_us = process_cpu_us(&usage);
        if (performance.cpu_valid) {
            performance.cpu_percent = (cpu_us - performance.cpu_us) / (10.0 * elapsed);
            snprintf(cpu, sizeof(cpu), "%.1f%%", performance.cpu_percent);
        }
        performance.cpu_us = cpu_us;
        if (usage.ru_maxrss > 0 && (unsigned long)usage.ru_maxrss > performance.peak_rss_kib)
            performance.peak_rss_kib = (unsigned long)usage.ru_maxrss;
    }
    performance.cpu_valid = have_usage;
    unsigned long rss;
    if (read_rss_kib(&rss)) {
        performance.rss_kib = rss;
        snprintf(memory, sizeof(memory), "%.1f MiB", rss / 1024.0);
        if (rss > performance.peak_rss_kib) performance.peak_rss_kib = rss;
    }
    if (performance.peak_rss_kib)
        snprintf(peak, sizeof(peak), "%.1f MiB", performance.peak_rss_kib / 1024.0);

    double average_ms = performance.ticks ? performance.tick_ns / (1e6 * performance.ticks) : 0;
    double kib_rate = 1000.0 / (1024 * (double)elapsed);
    performance.average_ms = average_ms;
    performance.maximum_ms = performance.max_tick_ns / 1e6;
    performance.inbound_kib = performance.received_bytes * kib_rate;
    performance.outbound_kib = performance.sent_bytes * kib_rate;
    uint64_t uptime = (now - performance.started_at) / 1000;
    printf("[stats] TPS %.2f/%u | tick %.2f ms avg, %.2f ms max | CPU %s | RAM %s (peak %s)"
           " | players %u/%u | net in %.1f / out %.1f KiB/s | uptime %" PRIu64 ":%02u:%02u\n",
           performance.tps, 1000u / TICK_MS, average_ms, performance.max_tick_ns / 1e6,
           cpu, memory, peak, live_players, MAX_PLAYERS,
           performance.received_bytes * kib_rate, performance.sent_bytes * kib_rate,
           uptime / 3600, (unsigned)(uptime / 60 % 60), (unsigned)(uptime % 60));
    if (live_players) send_hud_tps(NULL);
    performance.sample_at = now;
    performance.ticks = 0;
    performance.tick_ns = performance.max_tick_ns = 0;
    performance.received_bytes = performance.sent_bytes = 0;
}

static void disconnect_client(Client *c, const char *text)
{
    Packet p = {.len = 1};
    if (c->state <= LOGIN_ACK) {
        char json[256];
        snprintf(json, sizeof(json), "{\"text\":\"%s\"}", text);
        string(&p, json);
    } else {
        p.data[0] = c->state >= CONFIG_ACK ? CB_DISCONNECT : 0x02;
        u8(&p, 8);
        be(&p, strlen(text), 2);
        bytes(&p, text, strlen(text));
    }
    send_packet(c, &p);
    c->drain = true;
}

static bool take_token(RateLimit *limit, uint64_t now, double rate, double burst)
{
    if (!limit->initialized) {
        *limit = (RateLimit){.tokens = burst, .updated_at = now, .initialized = true};
    }
    limit->tokens = fmin(burst, limit->tokens + (double)(now - limit->updated_at) * rate);
    limit->updated_at = now;
    if (limit->tokens < 1) return false;
    limit->tokens -= 1;
    return true;
}

static void anticheat_disconnect(Client *c, const char *message, uint64_t now)
{
    disconnect_client(c, message);
    c->deadline = now + 3000;
}

static void flag_violation(Client *c, const char *reason, unsigned weight, uint64_t now)
{
    if (!anticheat_enabled || c->closed || c->drain) return;
    /* Count distinct incidents, not every packet in the same burst. */
    if (c->anticheat.violations && now - c->anticheat.violation_at < 180) return;
    if (c->anticheat.violations) {
        uint64_t decay = (now - c->anticheat.violation_at) / 5000;
        if (decay >= c->anticheat.violations) c->anticheat.violations = 0;
        else c->anticheat.violations -= (unsigned)decay;
    }
    c->anticheat.violations += weight;
    c->anticheat.violation_at = now;
    fprintf(stderr, "[anticheat] %s: %s (%u/%d)\n", c->name, reason,
            c->anticheat.violations, VIOLATION_LIMIT);
    if (c->anticheat.violations >= VIOLATION_LIMIT)
        anticheat_disconnect(c, "Disconnected by arena anti-cheat for repeated invalid actions.", now);
}

/* Configuration references the built-in core pack by name. The client
 * already has the registry values. Registry order determines network IDs. */
static void registry(Client *c, const char *key, const char *const *entries, size_t count)
{
    Packet p = {.data = {0x07}, .len = 1};
    string(&p, key);
    var(&p, (uint32_t)count);
    for (size_t i = 0; i < count; ++i) {
        char id[96];
        snprintf(id, sizeof(id), "minecraft:%s", entries[i]);
        string(&p, id);
        u8(&p, 0);
    }
    send_packet(c, &p);
}

static const char *const damage_types[] = {
    "arrow", "bad_respawn_point", "cactus", "campfire", "cramming",
    "dragon_breath", "drown", "dry_out", "ender_pearl", "explosion", "fall",
    "falling_anvil", "falling_block", "falling_stalactite", "fireball",
    "fireworks", "fly_into_wall", "freeze", "generic", "generic_kill",
    "hot_floor", "in_fire", "in_wall", "indirect_magic", "lava", "lightning_bolt",
    "mace_smash", "magic", "mob_attack", "mob_attack_no_aggro", "mob_projectile",
    "on_fire", "out_of_world", "outside_border", "player_attack",
    "player_explosion", "sonic_boom", "spit", "stalagmite", "starve", "sting",
    "sweet_berry_bush", "thorns", "thrown", "trident", "unattributed_fireball",
    "wind_charge", "wither", "wither_skull"
};

static void configure(Client *c)
{
    static const struct { const char *key, *entry; } defaults[] = {
        {"minecraft:worldgen/biome", "plains"}, {"minecraft:chat_type", "chat"},
        {"minecraft:dimension_type", "overworld"}, {"minecraft:wolf_variant", "pale"},
        {"minecraft:wolf_sound_variant", "classic"}, {"minecraft:pig_variant", "temperate"},
        {"minecraft:frog_variant", "temperate"}, {"minecraft:cat_variant", "tabby"},
        {"minecraft:cow_variant", "temperate"}, {"minecraft:chicken_variant", "temperate"},
        {"minecraft:painting_variant", "kebab"}
    };
    Packet p = {.data = {0x0c}, .len = 1};
    var(&p, 1);
    string(&p, "minecraft:vanilla");
    send_packet(c, &p);
    for (size_t i = 0; i < ARRAY_COUNT(defaults); ++i) {
        if (survival_mode && !strcmp(defaults[i].key, "minecraft:worldgen/biome")) {
            static const char *const biomes[] = {
                "plains", "forest", "desert", "taiga", "meadow", "snowy_slopes", "jagged_peaks", "ocean",
                "nether_wastes", "the_end"
            };
            registry(c, defaults[i].key, biomes, ARRAY_COUNT(biomes));
        } else if (survival_mode && !strcmp(defaults[i].key, "minecraft:dimension_type")) {
            static const char *const dimensions[] = {"overworld", "the_nether", "the_end"};
            registry(c, defaults[i].key, dimensions, ARRAY_COUNT(dimensions));
        } else registry(c, defaults[i].key, &defaults[i].entry, 1);
    }
    registry(c, "minecraft:damage_type", damage_types, ARRAY_COUNT(damage_types));
    empty_packet(c, 0x03);
    c->state = CONFIG_ACK;
}

static void known_packs(Client *c, Reader *r)
{
    char ns[32], pack[32], version[32];
    if (read_var(r) != 1 || !read_string(r, ns, sizeof(ns)) ||
        !read_string(r, pack, sizeof(pack)) || !read_string(r, version, sizeof(version)) ||
        !done(r) || strcmp(ns, "minecraft") || strcmp(pack, "core") || strcmp(version, VERSION)) {
        disconnect_client(c, "Minecraft Java " VERSION " with the vanilla core pack is required.");
        return;
    }
    configure(c);
}

static unsigned arena_block(int x, int y, int z)
{
    if (x < -12 || x > 11 || z < -12 || z > 11) return AIR;
    if (x == -12 || x == 11 || z == -12 || z == 11)
        return y >= 63 && y <= 66 ? DEEPSLATE : AIR;
    if (y != 63) return AIR;
    if (x < -6 && z >= -2 && z <= 1) return BLUE_CONCRETE;
    if (x > 5 && z >= -2 && z <= 1) return RED_CONCRETE;
    if (x == -1 || x == 0 || z == -1 || z == 0) return SMOOTH_STONE;
    return ((x ^ z) & 1) ? STONE : ANDESITE;
}

#include "survival_lighting.h"

static void chunk_biomes(Packet *p, const uint8_t biomes[16])
{
    uint8_t palette[8], indices[16];
    unsigned count = 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned index = 0;
        while (index < count && palette[index] != biomes[i]) ++index;
        if (index == count) palette[count++] = biomes[i];
        indices[i] = (uint8_t)index;
    }
    if (count == 1) {
        u8(p, 0);
        var(p, palette[0]);
        return;
    }
    unsigned bits = count <= 2 ? 1 : count <= 4 ? 2 : 3;
    unsigned per_long = 64 / bits;
    u8(p, (uint8_t)bits);
    var(p, count);
    for (unsigned i = 0; i < count; ++i) var(p, palette[i]);
    for (unsigned start = 0; start < 64; start += per_long) {
        uint64_t packed = 0;
        for (unsigned i = start; i < start + per_long && i < 64; ++i)
            packed |= (uint64_t)indices[i % 16] << (bits * (i - start));
        be(p, packed, 8);
    }
}

static void chunk_section(Packet *p, int cx, int cy, int cz, const TerrainChunk *terrain,
                          unsigned *tops, const uint8_t biomes[16])
{
    unsigned palette[256] = {AIR};
    unsigned palette_count = 1;
    uint16_t states[4096] = {0};
    uint8_t indices[4096] = {0};
    bool direct = false;
    unsigned count = 0;
    if (survival_mode || ((cy == 3 || cy == 4) && cx >= -1 && cx <= 0 && cz >= -1 && cz <= 0)) {
        for (unsigned i = 0; i < 4096; ++i) {
            int x = cx * 16 + (int)(i & 15);
            int y = cy * 16 + (int)(i >> 8);
            int z = cz * 16 + (int)((i >> 4) & 15);
            unsigned block = terrain ? terrain->block[y - WORLD_MIN_Y][i & 255] : arena_block(x, y, z);
            if (block == AIR) continue;
            states[i] = (uint16_t)block;
            if (!survival_mode || block != S_TORCH)
                tops[i & 255] = (unsigned)(y - world_min_y() + 1);
            ++count;
            if (direct) continue;
            unsigned index = 1;
            while (index < palette_count && palette[index] != block) ++index;
            if (index == palette_count) {
                if (palette_count == ARRAY_COUNT(palette)) {
                    direct = true;
                    continue;
                }
                palette[palette_count++] = block;
            }
            indices[i] = (uint8_t)index;
        }
    }

    be(p, count, 2);
    if (!direct && count == 4096 && palette_count == 2) {
        u8(p, 0);
        var(p, palette[1]);
    } else if (count) {
        unsigned bits = direct ? 15 : 4; /* 1.21.10 global block-state registry. */
        while (!direct && (1u << bits) < palette_count) ++bits;
        unsigned per_long = 64 / bits;
        u8(p, (uint8_t)bits);
        if (!direct) {
            var(p, palette_count);
            for (size_t i = 0; i < palette_count; ++i) var(p, palette[i]);
        }
        for (unsigned start = 0; start < 4096; start += per_long) {
            uint64_t packed = 0;
            for (unsigned i = start; i < start + per_long && i < 4096; ++i)
                packed |= (uint64_t)(direct ? states[i] : indices[i]) << (bits * (i - start));
            be(p, packed, 8);
        }
    } else {
        u8(p, 0);
        var(p, AIR);
    }
    chunk_biomes(p, biomes);
}

static int chunk_block_entity_type(unsigned state)
{
    switch (state) {
    case S_FURNACE: return 0;
    case S_CHEST: return 1;
    case S_END_PORTAL: return 14;
    default: return -1;
    }
}

static void chunk_block_entities(Packet *p, const TerrainChunk *terrain)
{
    unsigned count = 0;
    if (terrain)
        for (unsigned y = 0; y <= terrain->highest; ++y)
            for (unsigned i = 0; i < 256; ++i) {
                unsigned state = terrain->block[y][i];
                if (chunk_block_entity_type(state) >= 0) ++count;
            }
    var(p, count);
    if (!count) return;
    for (unsigned y = 0; y <= terrain->highest; ++y)
        for (unsigned i = 0; i < 256; ++i) {
            unsigned state = terrain->block[y][i];
            int type = chunk_block_entity_type(state);
            if (type < 0) continue;
            u8(p, (uint8_t)((i & 15) * 16 + (i >> 4)));
            be(p, (uint16_t)((int)y + WORLD_MIN_Y), 2);
            var(p, (unsigned)type);
            be(p, 0x0a00, 2); /* Empty anonymous compound. */
        }
}

static size_t chunk_packet(Packet *p, int cx, int cz)
{
    Packet sections = {0};
    unsigned tops[256] = {0};
    const TerrainChunk *terrain = survival_mode ? terrain_chunk(cx, cz) : NULL;
    uint8_t biomes[16] = {0};
    if (survival_mode) {
        for (unsigned i = 0; i < ARRAY_COUNT(biomes); ++i)
            biomes[i] = (uint8_t)survival_biome(cx * 16 + 2 + 4 * (int)(i % 4),
                                               cz * 16 + 2 + 4 * (int)(i / 4));
    }
    for (int y = world_min_y() / 16; y <= world_max_y() / 16; ++y)
        chunk_section(&sections, cx, y, cz, terrain, tops, biomes);

    uint64_t heights[37] = {0}; /* 7 nine-bit heights per long, relative to min Y. */
    for (unsigned i = 0; i < 256; ++i) {
        heights[i / 7] |= (uint64_t)tops[i] << (9 * (i % 7));
    }

    u8(p, CB_CHUNK);
    be(p, (uint32_t)cx, 4);
    be(p, (uint32_t)cz, 4);
    var(p, 2);
    for (unsigned type = 1; type <= 4; type += 3) {
        var(p, type);
        var(p, ARRAY_COUNT(heights));
        for (size_t i = 0; i < ARRAY_COUNT(heights); ++i) be(p, heights[i], 8);
    }
    var(p, (uint32_t)sections.len);
    bytes(p, sections.data, sections.len);
    chunk_block_entities(p, terrain);
    size_t lighting_offset = p->len;
    if (survival_mode) {
        write_survival_lighting(p, cx, cz);
        return lighting_offset;
    }

    const uint64_t all_light_sections = (UINT64_C(1) << LIGHT_SECTIONS) - 1;
    const unsigned first_light = 9;
    const uint64_t dark_sections = (UINT64_C(1) << first_light) - 1;
    light_bitset(p, all_light_sections ^ dark_sections);
    light_bitset(p, 0);
    light_bitset(p, dark_sections);
    light_bitset(p, all_light_sections);
    uint8_t full_light[LIGHT_BYTES];
    memset(full_light, 255, sizeof(full_light));
    var(p, LIGHT_SECTIONS - first_light);
    for (unsigned i = first_light; i < LIGHT_SECTIONS; ++i) {
        var(p, sizeof(full_light));
        bytes(p, full_light, sizeof(full_light));
    }
    var(p, 0);
    return lighting_offset;
}

#include "survival_stream.h"

enum { CHUNK_WAITING, CHUNK_SENT, CHUNK_DIRTY };
static struct { int x, z; } chunk_order[CHUNK_WINDOW_CELLS];
static unsigned chunk_order_count;

static size_t chunk_window_index(int x, int z)
{
    return (size_t)(z + survival_view_distance) * CHUNK_WINDOW + (size_t)(x + survival_view_distance);
}

static void prepare_chunk_order(void)
{
    chunk_order_count = 0;
    for (int ring = 0; ring <= survival_view_distance; ++ring) {
        for (int z = -ring; z <= ring; ++z)
            for (int x = -ring; x <= ring; ++x) {
                if (abs(x) != ring && abs(z) != ring) continue;
                chunk_order[chunk_order_count].x = x;
                chunk_order[chunk_order_count++].z = z;
            }
    }
}

static void send_chunks(Client *c)
{
    int cx = survival_mode ? floor_div((int)floor(c->x), 16) : 0;
    int cz = survival_mode ? floor_div((int)floor(c->z), 16) : 0;
    bool existing = c->survival.chunks_sent;
    int previous_x = c->survival.chunk_x, previous_z = c->survival.chunk_z;
    if (survival_mode && existing && cx == previous_x && cz == previous_z) return;

    Packet p = {.data = {CB_CHUNK_CENTER}, .len = 1};
    var(&p, (uint32_t)cx);
    var(&p, (uint32_t)cz);
    send_packet(c, &p);
    if (!survival_mode) {
        empty_packet(c, CB_BATCH_START);
        for (size_t i = 0; i < ARRAY_COUNT(chunks); ++i) send_packet(c, &chunks[i]);
        p.len = 1;
        p.data[0] = CB_BATCH_END;
        var(&p, ARRAY_COUNT(chunks));
        send_packet(c, &p);
        return;
    }

    uint8_t retained[CHUNK_WINDOW_CELLS] = {0};
    unsigned pending = chunk_order_count;
    if (existing) {
        const int radius = survival_view_distance;
        for (unsigned i = 0; i < chunk_order_count; ++i) {
            int dx = chunk_order[i].x, dz = chunk_order[i].z;
            unsigned state = c->survival.chunk_state[chunk_window_index(dx, dz)];
            if (state == CHUNK_WAITING) continue;
            int x = previous_x + dx, z = previous_z + dz;
            if (abs(x - cx) <= radius && abs(z - cz) <= radius) {
                retained[chunk_window_index(x - cx, z - cz)] = (uint8_t)state;
                if (state == CHUNK_SENT) --pending;
            } else {
                p.len = 1;
                p.data[0] = CB_UNLOAD_CHUNK;
                be(&p, (uint32_t)z, 4);
                be(&p, (uint32_t)x, 4);
                send_packet(c, &p);
            }
        }
    }
    memcpy(c->survival.chunk_state, retained, sizeof(retained));
    c->survival.chunks_sent = true;
    c->survival.chunk_x = cx;
    c->survival.chunk_z = cz;
    c->survival.chunk_pending = pending;
    if (existing) cancel_distant_chunk_work();
}

static bool stream_survival_chunks(Client *c, uint64_t deadline, unsigned *budget)
{
    if (!c->survival.chunk_pending || c->output_end - c->output_start > OUTPUT_LIMIT / 4) return false;
    bool can_send_chunks = c->survival.chunk_batches < 2;
    unsigned batch = 0;
    unsigned waiting = 0;
    bool worked = false;
    for (unsigned i = 0; i < chunk_order_count && *budget && batch < 4; ++i) {
        int dx = chunk_order[i].x, dz = chunk_order[i].z;
        uint8_t *state = &c->survival.chunk_state[chunk_window_index(dx, dz)];
        if (*state == CHUNK_SENT || (*state == CHUNK_WAITING && !can_send_chunks)) continue;
        if (monotonic_ns() >= deadline) break;
        int x = c->survival.chunk_x + dx, z = c->survival.chunk_z + dz;
        const ChunkWork *work = request_chunk(c, x, z);
        if (!work) {
            if (++waiting >= CHUNK_PREFETCH_PER_PLAYER) break;
            continue;
        }
        if (*state == CHUNK_DIRTY) {
            Packet p;
            p.len = 0;
            u8(&p, CB_UPDATE_LIGHT);
            var(&p, (uint32_t)x);
            var(&p, (uint32_t)z);
            bytes(&p, work->packet.data + work->lighting_offset,
                  work->packet.len - work->lighting_offset);
            send_packet(c, &p);
        } else {
            if (!batch) empty_packet(c, CB_BATCH_START);
            send_packet(c, &work->packet);
            ++batch;
        }
        *state = CHUNK_SENT;
        --c->survival.chunk_pending;
        --*budget;
        worked = true;
        if (c->closed) break;
    }
    if (batch) {
        Packet p;
        p.len = 1;
        p.data[0] = CB_BATCH_END;
        var(&p, batch);
        send_packet(c, &p);
        ++c->survival.chunk_batches;
    }
    return worked;
}

static void survival_lighting_changed(int x, int z)
{
    int min_x = floor_div(x - LIGHT_HALO, 16), max_x = floor_div(x + LIGHT_HALO, 16);
    int min_z = floor_div(z - LIGHT_HALO, 16), max_z = floor_div(z + LIGHT_HALO, 16);
    invalidate_chunk_work(min_x, max_x, min_z, max_z);
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c) || c->dimension != active_dimension || !c->survival.chunks_sent) continue;
        for (int zc = min_z; zc <= max_z; ++zc)
            for (int xc = min_x; xc <= max_x; ++xc) {
                int dx = xc - c->survival.chunk_x, dz = zc - c->survival.chunk_z;
                if (abs(dx) > survival_view_distance || abs(dz) > survival_view_distance) continue;
                uint8_t *state = &c->survival.chunk_state[chunk_window_index(dx, dz)];
                if (*state == CHUNK_SENT) {
                    *state = CHUNK_DIRTY;
                    ++c->survival.chunk_pending;
                }
            }
    }
}

static void xyz(Packet *p, const Client *c)
{
    f64(p, c->x);
    f64(p, c->y);
    f64(p, c->z);
}

static uint8_t packed_angle(float angle)
{
    return (uint8_t)(int)floorf(fmodf(angle, 360.0f) * (256.0f / 360.0f));
}

static double bearing_to(const Client *from, const Client *to)
{
    return atan2(from->x - to->x, to->z - from->z);
}

static void teleport(Client *c, uint64_t now)
{
    Packet p = {.data = {CB_TELEPORT}, .len = 1};
    c->pending_teleport = ++c->teleport_id;
    c->anticheat.teleported_at = now;
    c->anticheat.air_samples = 0;
    c->anticheat.aim_target = 0;
    c->anticheat.aim = (AimEvidence){0};
    c->velocity = (Velocity){0};
    c->velocity_at = now;
    var(&p, c->pending_teleport);
    xyz(&p, c);
    f64(&p, 0);
    f64(&p, 0);
    f64(&p, 0);
    f32(&p, c->yaw);
    f32(&p, c->pitch);
    be(&p, 0, 4);
    send_packet(c, &p);
}

static void publish_move(Client *c)
{
    Packet p = {.data = {CB_ENTITY_POSITION}, .len = 1};
    var(&p, c->id);
    xyz(&p, c);
    f64(&p, 0);
    f64(&p, 0);
    f64(&p, 0);
    f32(&p, c->yaw);
    f32(&p, c->pitch);
    u8(&p, c->grounded);
    broadcast(&p, c);
    p.len = 1;
    p.data[0] = CB_HEAD;
    var(&p, c->id);
    u8(&p, packed_angle(c->yaw));
    broadcast(&p, c);
    c->moved = false;
}

static enum Gear weapon_slot(unsigned slot)
{
    return slot < 2 ? (enum Gear)slot : GEAR_COUNT;
}

static bool has_gear(const Client *c, enum Gear piece)
{
    return piece < GEAR_COUNT && (piece < HELMET || c->armored) &&
           c->wear[piece] < gear[piece].max_damage;
}

static unsigned weapon(const Client *c, unsigned slot)
{
    enum Gear piece = weapon_slot(slot);
    return has_gear(c, piece) ? gear[piece].item : 0;
}

static unsigned held_item_id(const Client *c, unsigned slot)
{
    if (slot == 2 && c->apples) return GOLDEN_APPLE;
    if (slot == 3 && c->totem) return TOTEM;
    return weapon(c, slot);
}

static void item(Packet *p, const Client *c, enum Gear piece)
{
    if (!has_gear(c, piece)) {
        var(p, 0);
        return;
    }
    unsigned wear = c->wear[piece];
    var(p, 1);
    var(p, gear[piece].item);
    var(p, wear ? 1 : 0);
    var(p, 0);
    if (wear) {
        var(p, 3); /* minecraft:damage item component */
        var(p, wear);
    }
}

static void hotbar_item(Packet *p, const Client *c, unsigned slot)
{
    if (survival_mode) {
        SurvivalStack stack = c->survival.slots[36 + slot];
        var(p, stack.count);
        if (stack.count) {
            var(p, stack.item);
            var(p, 0);
            var(p, 0);
        }
        return;
    }
    unsigned count = slot == 2 ? c->apples : slot == 3 && c->totem ? 1 : 0;
    if (!count) {
        item(p, c, weapon_slot(slot));
        return;
    }
    var(p, count);
    var(p, held_item_id(c, slot));
    var(p, 0);
    var(p, 0);
}

static void write_survival_stack(Packet *p, SurvivalStack stack);

static void equipment(Client *viewer, const Client *player)
{
    Packet p = {.data = {CB_EQUIPMENT}, .len = 1};
    var(&p, player->id);
    const enum Gear pieces[] = {weapon_slot(player->slot), OFFHAND, BOOTS,
                                LEGGINGS, CHESTPLATE, HELMET};
    for (size_t i = 0; i < ARRAY_COUNT(pieces); ++i) {
        u8(&p, (uint8_t)(i | (i + 1 < ARRAY_COUNT(pieces) ? 0x80 : 0)));
        if (i == 0) hotbar_item(&p, player, player->slot);
        else if (survival_mode && i == 1) write_survival_stack(&p, player->survival.slots[45]);
        else if (survival_mode) write_survival_stack(&p, player->survival.slots[10 - i]);
        else item(&p, player, pieces[i]);
    }
    if (viewer) send_packet(viewer, &p);
    else broadcast(&p, player);
}

static uint32_t inventory_revision(Client *c)
{
    c->inventory_revision = (c->inventory_revision + 1) & 32767;
    return c->inventory_revision;
}

static void write_survival_stack(Packet *p, SurvivalStack stack)
{
    var(p, stack.count);
    if (stack.count) {
        var(p, stack.item);
        var(p, 0);
        var(p, 0);
    }
}

static unsigned survival_menu_size(const Client *c)
{
    if (c->survival.merchant_id) return 3;
    return c->survival.container ? (c->survival.container->block == S_FURNACE ? 3 : 27) :
           c->survival.crafting_table ? 10 : 0;
}

static SurvivalStack *survival_slot(Client *c, unsigned index)
{
    unsigned size = survival_menu_size(c);
    if (!size) return &c->survival.slots[index];
    if (index >= size) return &c->survival.slots[9 + index - size];
    if (c->survival.merchant_id) {
        if (!index) return &c->survival.slots[1];
        return index == 2 ? &c->survival.merchant_preview : &c->survival.merchant_empty;
    }
    return c->survival.container ? &c->survival.container->slots[index] : &c->survival.table[index];
}

static void inventory(Client *c)
{
    Packet p = {.data = {CB_INVENTORY}, .len = 1};
    unsigned menu = survival_mode ? survival_menu_size(c) : 0;
    var(&p, survival_mode && c->survival.merchant_id ? 2 : menu ? 1 : 0);
    var(&p, inventory_revision(c));
    unsigned count = menu ? menu + 36 : SURVIVAL_SLOTS;
    var(&p, count);
    if (survival_mode) {
        for (unsigned i = 0; i < count; ++i) write_survival_stack(&p, *survival_slot(c, i));
        write_survival_stack(&p, c->survival.cursor);
        send_packet(c, &p);
        return;
    }
    for (unsigned i = 0; i < 46; ++i) {
        if (i >= 36 && i <= 44) {
            hotbar_item(&p, c, i - 36);
            continue;
        }
        enum Gear piece = SWORD;
        while (piece < GEAR_COUNT && gear[piece].slot != i) ++piece;
        item(&p, c, piece);
    }
    item(&p, c, GEAR_COUNT);
    send_packet(c, &p);
}

static void update_gear_slot(Client *c, enum Gear piece)
{
    Packet p = {.data = {CB_SET_SLOT}, .len = 1};
    var(&p, 0);
    var(&p, inventory_revision(c));
    be(&p, gear[piece].slot, 2);
    item(&p, c, piece);
    send_packet(c, &p);
}

static void select_sword(Client *c)
{
    Packet p = {.data = {CB_HELD_SLOT, 0}, .len = 2};
    c->slot = 0;
    send_packet(c, &p);
}

static void active_item(const Client *c)
{
    Packet p = {.data = {CB_METADATA}, .len = 1};
    var(&p, c->id);
    u8(&p, 8); /* Living entity flags. */
    var(&p, 0); /* Byte serializer. */
    u8(&p, c->using_shield ? 3 : c->eating ? 1 : 0);
    u8(&p, 255);
    broadcast(&p, NULL);
}

static void shield_use(Client *c, bool using, uint64_t now)
{
    if (c->using_shield == using ||
        (using && (c->eating || now < c->shield_disabled_until || !has_gear(c, OFFHAND)))) return;
    c->using_shield = using;
    if (using) c->shield_raised_at = now;
    active_item(c);
}

static void eat_apple(Client *c, bool eating, uint64_t now)
{
    if (c->eating == eating || (eating && (c->slot != 2 || !c->apples || c->using_shield))) return;
    c->eating = eating;
    if (eating) c->eat_until = now + 32 * TICK_MS;
    active_item(c);
}

static void entity_status(const Client *c, uint8_t status)
{
    Packet p = {.data = {CB_ENTITY_STATUS}, .len = 1};
    be(&p, c->id, 4);
    u8(&p, status);
    broadcast(&p, NULL);
}

static void effect(Client *c, unsigned id, unsigned amplifier, unsigned ticks)
{
    Packet p = {0};
    var(&p, ticks ? CB_EFFECT : CB_CLEAR_EFFECT);
    var(&p, c->id);
    var(&p, id);
    if (ticks) {
        var(&p, amplifier);
        var(&p, ticks);
        u8(&p, 6); /* Particles and effect icon. */
    }
    send_packet(c, &p);
}

static void absorption(Client *c, float amount)
{
    c->absorption = amount;
    Packet p = {.data = {CB_METADATA}, .len = 1};
    var(&p, c->id);
    u8(&p, 17); /* Player absorption in Java 1.21.10. Slots 15 and 16 are bytes. */
    var(&p, 3); /* Float serializer. */
    f32(&p, amount);
    u8(&p, 255);
    send_packet(c, &p);
}

static void healing_effects(Client *c, unsigned regen_ticks, unsigned absorb_ticks,
                            unsigned absorb_level, uint64_t now)
{
    uint64_t regen_end = now + regen_ticks * TICK_MS;
    if (regen_end >= c->regen_until) {
        c->regen_until = regen_end;
        c->next_regen = now + TICK_MS;
        effect(c, REGENERATION, 1, regen_ticks);
    }
    if (now >= c->absorption_until || absorb_level >= c->absorption_level) {
        c->absorption_level = absorb_level;
        c->absorption_until = now + absorb_ticks * TICK_MS;
        effect(c, ABSORPTION, absorb_level, absorb_ticks);
        absorption(c, (absorb_level + 1) * 4.0f);
    }
}

static void clear_effects(Client *c)
{
    if (c->regen_until) effect(c, REGENERATION, 0, 0);
    if (c->absorption_until) {
        effect(c, ABSORPTION, 0, 0);
        absorption(c, 0);
    }
    if (c->fire_resist_until) effect(c, FIRE_RESISTANCE, 0, 0);
    c->regen_until = c->absorption_until = c->fire_resist_until = 0;
}

static void shield_cooldown(Client *c, unsigned ticks, uint64_t now)
{
    c->shield_disabled_until = now + ticks * TICK_MS;
    Packet p = {.data = {CB_COOLDOWN}, .len = 1};
    string(&p, "minecraft:shield");
    var(&p, ticks);
    send_packet(c, &p);
}

static void pose_packet(const Client *c, Client *viewer)
{
    Packet p = {.data = {CB_METADATA}, .len = 1};
    var(&p, c->id);
    u8(&p, 0); /* Entity flags. */
    var(&p, 0);
    u8(&p, (uint8_t)((c->sneaking ? 2 : 0) | (c->sprinting ? 8 : 0)));
    u8(&p, 6);
    var(&p, 20); /* Pose serializer. */
    var(&p, c->sneaking ? 5 : 0);
    u8(&p, 255);
    if (viewer) send_packet(viewer, &p);
    else broadcast(&p, c);
}

static void update_stance(Client *c, bool sneaking, bool sprinting)
{
    if (c->sneaking == sneaking && c->sprinting == sprinting) return;
    c->sneaking = sneaking;
    c->sprinting = sprinting;
    pose_packet(c, NULL);
}

static void tab_write_latency(Packet *p, const Client *player)
{
    var(p, player->ping_sampled ? (uint32_t)player->anticheat.ping_ms : UINT32_MAX);
    if (player == &training.player) {
        u8(p, 0);
        return;
    }
    char ping[32], display[56];
    format_ping(player, ping, sizeof(ping));
    snprintf(display, sizeof(display), "%s | %s", player->name, ping);
    u8(p, 1);
    nbt_text(p, display);
}

static void tab_add(Client *viewer, const Client *player)
{
    Packet p = {.data = {CB_TAB_UPDATE, 0x3d, 1}, .len = 3};
    bytes(&p, player->uuid, sizeof(player->uuid));
    string(&p, player->name);
    var(&p, 0); /* Profile properties */
    var(&p, survival_mode ? 0 : 2);
    u8(&p, 1); /* Listed */
    tab_write_latency(&p, player);
    send_packet(viewer, &p);
}

static void tab_update_latency(Client *player)
{
    Packet p = {.data = {CB_TAB_UPDATE, 0x30, 1}, .len = 3};
    bytes(&p, player->uuid, sizeof(player->uuid));
    tab_write_latency(&p, player);
    broadcast(&p, NULL);
    sidebar_ping(player);
}

static void show_player(Client *viewer, const Client *player)
{
    tab_add(viewer, player);
    Packet p = {.data = {CB_SPAWN}, .len = 1};
    var(&p, player->id);
    bytes(&p, player->uuid, sizeof(player->uuid));
    var(&p, PLAYER_ENTITY);
    xyz(&p, player);
    u8(&p, 0); /* Zero low-precision velocity vector */
    u8(&p, packed_angle(player->pitch));
    u8(&p, packed_angle(player->yaw));
    u8(&p, packed_angle(player->yaw));
    var(&p, 0);
    send_packet(viewer, &p);
    equipment(viewer, player);
    if (player->sneaking || player->sprinting) pose_packet(player, viewer);
}

static void remove_player(const Client *player)
{
    Packet p = {.data = {CB_REMOVE, 1}, .len = 2};
    var(&p, player->id);
    broadcast(&p, player);
    p.len = 2;
    p.data[0] = CB_TAB_REMOVE;
    bytes(&p, player->uuid, sizeof(player->uuid));
    broadcast(&p, player);
}

static void set_health(Client *c, float health)
{
    c->health = health;
    if (c == &training.player) {
        char text[48];
        snprintf(text, sizeof(text), "%s: %.0f / 20 HP", c->name, health);
        message(training.opponent, text, true);
        return;
    }

    Packet p = {.data = {CB_HEALTH}, .len = 1};
    f32(&p, health);
    var(&p, survival_mode ? c->survival.food : 20);
    f32(&p, survival_mode ? 0 : 5);
    send_packet(c, &p);
}

static void send_score(Client *c)
{
    Packet p = {.data = {CB_EXPERIENCE}, .len = 1};
    f32(&p, (float)c->kills / KILLS_TO_WIN);
    var(&p, c->kills);
    var(&p, c->kills);
    send_packet(c, &p);
    if (!survival_mode && playing(c)) {
        char text[32];
        snprintf(text, sizeof(text), "Kills: %u/%u", c->kills, KILLS_TO_WIN);
        sidebar_row(c, SIDEBAR_KILLS, text);
    }
}

static void place_at_spawn(Client *c, uint64_t now)
{
    c->x = spawn_positions[c->spawn][0];
    c->y = ARENA_FLOOR;
    c->z = spawn_positions[c->spawn][1];
    c->anticheat.pose_count = c->anticheat.pose_index = 0;
    c->anticheat.ground_x = c->x;
    c->anticheat.ground_z = c->z;
    c->anticheat.jump_peak = 0;
    c->anticheat.air_samples = 0;
    c->anticheat.aim_target = 0;
    c->anticheat.teleported_at = now;
    c->yaw = (float)(atan2(c->x, -c->z) * DEGREES_PER_RADIAN);
    c->pitch = 0;
    c->grounded = true;
    c->falling = false;
    c->hurt_until = 0;
    c->last_damage = 0;
    c->charge_at = 0;
    c->knockback_until = 0;
    c->shield_disabled_until = 0;
    c->velocity = (Velocity){0};
    c->velocity_at = now;
    c->protected_until = now + 1500;
    c->move_at = now;
    c->move_budget = 1.4;
}

static void prepare_replay(uint64_t now)
{
    training.copy.mode = COPY_APPROACH;
    training.copy.index = 0;
    training.copy.approach_until = now + 2000;
}

static void finish_recording(uint64_t now)
{
    if (training.copy.count == 0) {
        training.copy.mode = COPY_OFF;
        message(training.opponent, "No movement samples recorded. Use /copy to try again.", false);
        return;
    }
    prepare_replay(now);
    char text[128];
    snprintf(text, sizeof(text), "Copying %.1f seconds of your PvP. Use /copy for normal practice.",
             training.copy.count * (TICK_MS / 1000.0));
    message(training.opponent, text, false);
}

static void reset_bot_motion(void)
{
    training.push_x = training.push_z = training.vertical_speed = 0;
    training.next_swing = training.player.protected_until;
    training.next_jump = training.player.protected_until;
    training.next_dodge = training.dodge_until = 0;
    training.axe_until = 0;
    training.engaged_at = 0;
}

static void respawn(Client *c, uint64_t now)
{
    if (c == training.opponent && training.copy.mode == COPY_RECORDING) finish_recording(now);
    if ((c == &training.player || c == training.opponent) && training.copy.mode == COPY_REPLAY)
        prepare_replay(now);
    shield_use(c, false, now);
    eat_apple(c, false, now);
    clear_effects(c);
    update_stance(c, false, false);
    if (now < c->shield_disabled_until) shield_cooldown(c, 0, now);
    memset(c->wear, 0, sizeof(c->wear));
    c->apples = 2;
    c->totem = true;
    place_at_spawn(c, now);
    set_health(c, 20);
    if (c == &training.player) {
        reset_bot_motion();
        publish_move(c);
        return;
    }
    select_sword(c);
    inventory(c);
    teleport(c, now);
    publish_move(c);
    equipment(NULL, c);
}

static void reset_player(Client *c, uint64_t now)
{
    c->kills = 0;
    send_score(c);
    respawn(c, now);
}

static void start_training(Client *opponent, uint64_t now)
{
    Client *bot = &training.player;
    *bot = (Client){.fd = -1, .id = ++next_entity_id, .health = 20, .armored = opponent->armored,
                    .spawn = opponent->spawn ^ 1u, .apples = 2, .totem = true};
    snprintf(bot->name, sizeof(bot->name), "%s",
             strcasecmp(opponent->name, "SparringBot") ? "SparringBot" : "TrainingBot");
    assign_uuid(bot);
    place_at_spawn(bot, now);
    training.opponent = opponent;
    training.copy.mode = COPY_OFF;
    reset_bot_motion();
    show_player(opponent, bot);
    message(opponent, "Practice started. Use /lvl for difficulty, /score for score or /copy to record.", false);
}

static void level_command(Client *c, const char *choice)
{
    if (c != training.opponent) {
        message(c, "Use /lvl when you are alone with the training bot.", false);
        return;
    }
    while (*choice == ' ') ++choice;
    for (size_t i = 0; i < ARRAY_COUNT(bot_difficulties); ++i) {
        char number[] = {(char)('1' + i), '\0'};
        if (strcasecmp(choice, bot_difficulties[i].name) && strcmp(choice, number)) continue;
        c->bot_level = (unsigned)i + 1;
        char text[96];
        snprintf(text, sizeof(text), "Bot difficulty set to %s (%u/6).",
                 bot_difficulties[i].name, c->bot_level);
        message(c, text, false);
        return;
    }
    unsigned level = bot_level(c);
    char text[144];
    snprintf(text, sizeof(text), "Bot difficulty: %s (%u/6). Use /lvl lt5, ht5, lt3, ht3, lt1, ht1 or 1-6.",
             bot_difficulties[level - 1].name, level);
    message(c, text, false);
}

static void command_node(Packet *p, const char *literal, unsigned first_child, unsigned children)
{
    u8(p, literal ? 5 : 0);
    var(p, children);
    for (unsigned i = 0; i < children; ++i) var(p, first_child + i);
    if (literal) string(p, literal);
}

enum { SOUND_HOSTILE = 5, SOUND_NEUTRAL = 6, SOUND_PLAYER = 7 };

static void play_sound(double x, double y, double z, const char *name,
                       unsigned category, float volume, float pitch, uint64_t now)
{
    Packet p;
    p.len = 0;
    u8(&p, CB_SOUND);
    var(&p, 0); /* Inline sound holder. */
    string(&p, name);
    u8(&p, 0); /* Default audible range. */
    var(&p, category);
    be(&p, (uint32_t)(int)(x * 8), 4);
    be(&p, (uint32_t)(int)(y * 8), 4);
    be(&p, (uint32_t)(int)(z * 8), 4);
    f32(&p, volume);
    f32(&p, pitch);
    be(&p, now, 8);
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (playing(c) && c->dimension == active_dimension && fabs(c->x - x) <= 24 && fabs(c->y - y) <= 24 && fabs(c->z - z) <= 24)
            send_packet(c, &p);
    }
}

static void combat_sound(const Client *c, const char *name, uint64_t now)
{
    play_sound(c->x, c->y, c->z, name, SOUND_PLAYER, 1, 1, now);
}

static void send_velocity(Client *c, Velocity velocity, uint64_t now);
static void locate_survival_structure(Client *c, unsigned kind)
{
    static const char *const name[] = {"Nether fortress", "Bastion", "End city"};
    unsigned dimension = kind == END_CITY ? DIM_END : DIM_NETHER;
    if (active_dimension != dimension) {
        message(c, kind == END_CITY ? "This command works in the End." : "This command works in the Nether.", false);
        return;
    }
    int spacing = structure_spacing(kind);
    int gx = floor_div((int)floor(c->x), spacing), gz = floor_div((int)floor(c->z), spacing);
    DimensionStructure nearest = {0};
    double best = INFINITY;
    for (int dz = -7; dz <= 7; ++dz)
        for (int dx = -7; dx <= 7; ++dx) {
            DimensionStructure s = dimension_structure(kind, gx + dx, gz + dz);
            if (!s.radius || !world_coordinates(s.x, s.y, s.z)) continue;
            double distance = hypot(s.x - c->x, s.z - c->z);
            if (distance < best) { nearest = s; best = distance; }
        }
    char result[120];
    if (nearest.radius)
        snprintf(result, sizeof(result), "%s: %d, %d, %d (%.0f blocks).",
                 name[kind], nearest.x, nearest.y + 1, nearest.z, best);
    else snprintf(result, sizeof(result), "No %s in the search area.", name[kind]);
    message(c, result, false);
}

static void write_spawn_info(Packet *p, const Client *c);

#include "survival_game.h"

static void send_commands(Client *c)
{
    static const char *const pvp_commands[] = {"score", "copy", "armor", "lvl", "anticheat"};
    static const char *const survival_commands[] = {"spawn", "home", "sethome", "locateend", "locatefortress", "locatebastion", "locateendcity", "anticheat"};
    const char *const *commands = survival_mode ? survival_commands : pvp_commands;
    unsigned base_children = survival_mode ? ARRAY_COUNT(survival_commands) : ARRAY_COUNT(pvp_commands);
    unsigned root_children = base_children + (c->web_operator ? 1 : 0);
    unsigned level_children = survival_mode ? 0 : ARRAY_COUNT(bot_difficulties) * 2;
    unsigned first_level = 1 + root_children;
    unsigned first_toggle = first_level + level_children;
    Packet p = {.data = {CB_COMMANDS}, .len = 1};
    var(&p, first_toggle + 2 + (c->web_operator ? 1 : 0));
    command_node(&p, NULL, 1, root_children);
    for (unsigned i = 0; i < base_children; ++i) {
        const char *name = commands[i];
        if (!strcmp(name, "anticheat")) command_node(&p, name, first_toggle, 2);
        else command_node(&p, name, first_level, !strcmp(name, "lvl") ? level_children : 0);
    }
    if (c->web_operator) command_node(&p, "admin", first_toggle + 2, 1);
    for (unsigned i = 0; i < level_children / 2; ++i) {
        char number[] = {(char)('1' + i), '\0'};
        command_node(&p, bot_difficulties[i].name, 0, 0);
        command_node(&p, number, 0, 0);
    }
    command_node(&p, "on", 0, 0);
    command_node(&p, "off", 0, 0);
    if (c->web_operator) {
        u8(&p, 6); /* Executable argument. */
        var(&p, 0);
        string(&p, "command");
        var(&p, 5); /* brigadier:string */
        var(&p, 2); /* Greedy string. */
    }
    var(&p, 0);
    send_packet(c, &p);
}

static void set_anticheat(bool enabled)
{
    if (anticheat_enabled == enabled) return;
    anticheat_enabled = enabled;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *player = &clients[i];
        if (!playing(player)) continue;
        player->anticheat.violations = 0;
        player->anticheat.aim_target = 0;
        player->anticheat.air_samples = 0;
        player->anticheat.aim = (AimEvidence){0};
        player->anticheat.attacks = (RateLimit){0};
    }
}

static void anticheat_command(Client *c, const char *choice)
{
    if (!*choice) {
        message(c, anticheat_enabled ? "Anti-cheat is on. Use /anticheat off." :
                                      "Anti-cheat is off. Use /anticheat on.", false);
        return;
    }
    const char *admin = getenv("MC_ADMIN");
    if (dashboard_managed ? !c->web_operator : admin && *admin && strcasecmp(admin, c->name)) {
        message(c, "Only an admin can change anti-cheat.", false);
        return;
    }
    if (strcmp(choice, "on") && strcmp(choice, "off")) {
        message(c, "Use /anticheat on or /anticheat off.", false);
        return;
    }
    bool enabled = !strcmp(choice, "on");
    set_anticheat(enabled);
    message(c, enabled ? "Anti-cheat enabled." : "Anti-cheat disabled.", false);
    printf("[anticheat] %s set anti-cheat %s\n", c->name, enabled ? "on" : "off");
}

static void stop_training(void)
{
    remove_player(&training.player);
    training.opponent = NULL;
    training.copy.mode = COPY_OFF;
}

static void write_spawn_info(Packet *p, const Client *c)
{
    var(p, c->dimension);
    string(p, dimension_names[c->dimension]);
    be(p, 0, 8);
    u8(p, survival_mode ? 0 : 2);
    u8(p, 255);
    u8(p, 0);
    u8(p, !survival_mode);
    u8(p, 0);
    var(p, 0);
    var(p, c->dimension == DIM_NETHER ? 32 : c->dimension == DIM_END ? 0 : 63);
}

static void join_world(Client *c, uint64_t now)
{
    bool used[MAX_PLAYERS] = {false};
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        if (playing(&clients[i])) used[clients[i].spawn] = true;
    }
    for (c->spawn = 0; c->spawn < MAX_PLAYERS && used[c->spawn]; ++c->spawn) {}
    if (c->spawn == MAX_PLAYERS || live_players >= MAX_PLAYERS) {
        disconnect_client(c, "The arena is full.");
        return;
    }
    if (training.opponent) {
        Client *opponent = training.opponent;
        stop_training();
        if (playing(opponent)) {
            opponent->armored = false;
            reset_player(opponent, now);
            message(opponent, "Practice ended. Multiplayer round started.", false);
        }
    }
    c->state = PLAY;
    ++live_players;
    c->joined_at = now;
    c->next_ping = now + 1000;
    place_at_spawn(c, now);
    if (survival_mode) {
        active_dimension = DIM_OVERWORLD;
        load_survival_player(c);
        active_dimension = c->dimension;
        c->survival.next_save = now + 15000;
        c->survival.next_food_tick = now + 4000;
    } else {
        c->apples = 2;
        c->totem = true;
    }

    Packet p = {.data = {CB_JOIN}, .len = 1};
    be(&p, c->id, 4);
    u8(&p, 0);
    var(&p, survival_mode ? DIM_COUNT : 1);
    for (unsigned i = 0; i < (survival_mode ? DIM_COUNT : 1u); ++i) string(&p, dimension_names[i]);
    var(&p, MAX_PLAYERS);
    var(&p, survival_mode ? (unsigned)survival_view_distance : VIEW_DISTANCE);
    var(&p, VIEW_DISTANCE);
    u8(&p, 0); /* Debug, respawn screen, limited crafting */
    u8(&p, 0);
    u8(&p, 0);
    write_spawn_info(&p, c);
    u8(&p, 0);
    send_packet(c, &p);

    p = (Packet){.data = {CB_DIFFICULTY, 2, 1}, .len = 3};
    send_packet(c, &p);
    p = (Packet){.data = {CB_ABILITIES, 0}, .len = 2};
    f32(&p, 0.05f);
    f32(&p, 0.1f);
    send_packet(c, &p);

    p = (Packet){.data = {CB_GAME_EVENT, 13}, .len = 2};
    f32(&p, 0);
    send_packet(c, &p);
    if (survival_mode) survival_time(c, now);
    else {
        p = (Packet){.data = {CB_TIME}, .len = 1};
        be(&p, 0, 8);
        be(&p, 6000, 8);
        u8(&p, 0);
        send_packet(c, &p);
    }
    p = (Packet){.data = {CB_SPAWN_POINT}, .len = 1};
    string(&p, dimension_names[c->dimension]);
    be(&p, survival_mode ? (unsigned)(surface_height(0, 0) + 1) : ARENA_FLOOR, 8);
    f32(&p, 0);
    f32(&p, 0);
    send_packet(c, &p);

    send_commands(c);

    tab_add(c, c);
    start_sidebar(c);
    sidebar_online();
    select_sword(c);
    inventory(c);
    set_health(c, survival_mode ? c->health : 20);
    send_score(c);
    teleport(c, now);
    send_chunks(c);
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *other = &clients[i];
        if (!playing(other) || other == c) continue;
        if (c->dimension == other->dimension) {
            show_player(c, other);
            show_player(other, c);
        } else {
            tab_add(c, other);
            tab_add(other, c);
        }
    }

    char announcement[96];
    snprintf(announcement, sizeof(announcement), "%s joined %s (%u/%d).",
             c->name, survival_mode ? "survival" : "the arena", live_players, MAX_PLAYERS);
    message(NULL, announcement, false);
    if (survival_mode) message(c, "Mine wood, craft planks in your inventory, then build a crafting table. /spawn returns you to the start.", false);
    else if (live_players == 1) start_training(c, now);
    else message(c, "Iron sword PvP. First to 5 eliminations wins. Use /score.", false);
    printf("%s joined (%u/%d)\n", c->name, live_players, MAX_PLAYERS);
}

static bool validate_airtime(Client *c, double x, double y, double z, bool knocked, uint64_t now)
{
    if (y <= ARENA_FLOOR + 0.04) {
        c->anticheat.ground_x = x;
        c->anticheat.ground_z = z;
        c->anticheat.jump_peak = 0;
        c->anticheat.air_samples = 0;
        return true;
    }
    c->anticheat.jump_peak = fmax(c->anticheat.jump_peak, y - ARENA_FLOOR);
    if (knocked || now - c->anticheat.air_sample_at > 325)
        c->anticheat.air_samples = 0;
    if (knocked || !anticheat_enabled) return true;
    if (!c->anticheat.air_samples) c->anticheat.airborne_since = now;
    if (!c->anticheat.air_samples || now - c->anticheat.air_sample_at >= 30) {
        ++c->anticheat.air_samples;
        c->anticheat.air_sample_at = now;
    }
    if (c->anticheat.air_samples < 9 || now - c->anticheat.airborne_since <= 1050)
        return true;

    flag_violation(c, "sustained airborne movement", 3, now);
    c->x = c->anticheat.ground_x;
    c->y = ARENA_FLOOR;
    c->z = c->anticheat.ground_z;
    c->grounded = true;
    c->falling = false;
    c->anticheat.jump_peak = 0;
    c->anticheat.pose_count = 0;
    c->velocity = (Velocity){0};
    c->moved = true;
    teleport(c, now);
    return false;
}

static void move_player(Client *c, uint32_t id, Reader *r, uint64_t now)
{
    bool position = id == SB_MOVE || id == SB_MOVE_LOOK;
    bool look = id == SB_LOOK || id == SB_MOVE_LOOK;
    double x = c->x, y = c->y, z = c->z;
    float yaw = c->yaw, pitch = c->pitch;
    if (position) {
        x = read_double(r);
        y = read_double(r);
        z = read_double(r);
    }
    if (look) {
        yaw = read_float(r);
        pitch = read_float(r);
    }
    bool grounded = (read_be(r, 1) & 1) != 0;
    if (!done(r) || !isfinite(x) || !isfinite(y) || !isfinite(z) ||
        !isfinite(yaw) || !isfinite(pitch) || fabsf(pitch) > 90.01f) {
        anticheat_disconnect(c, "Invalid movement packet.", now);
        return;
    }
    if (c->pending_teleport) return;

    double distance = hypot(x - c->x, z - c->z);
    bool knocked = now < c->knockback_until;
    c->move_budget = fmin(knocked ? 2.2 : 1.4,
        c->move_budget + (double)(now - c->move_at) * (knocked ? 0.014 : 0.0085));
    c->move_at = now;
    if (survival_mode) {
        if (position && !survival_move(c, x, y, z, distance, grounded, now)) return;
    } else {
        double ceiling = ARENA_FLOOR + (knocked ? 3.0 : 1.6);
        if (fabs(x) > ARENA_EDGE || fabs(z) > ARENA_EDGE ||
            y < ARENA_FLOOR - 0.01 || y > ceiling ||
            (anticheat_enabled && (fabs(y - c->y) > 1.6 || distance > c->move_budget))) {
            if (!knocked && (distance > c->move_budget + 0.35 ||
                fabs(y - c->y) > 1.85 || y > ceiling + 0.2 || y < ARENA_FLOOR - 0.3 ||
                fabs(x) > ARENA_EDGE + 0.45 || fabs(z) > ARENA_EDGE + 0.45))
                flag_violation(c, "movement outside arena physics", 2, now);
            teleport(c, now);
            return;
        }
        if (position && !validate_airtime(c, x, y, z, knocked, now)) return;
        if (!knocked && grounded && y > ARENA_FLOOR + 0.15)
            flag_violation(c, "ground flag while airborne", 1, now);
    }
    if (c->drain) return;

    c->move_budget = fmax(0, c->move_budget - distance);
    if (position) {
        double elapsed = fmax(1, (double)(now - c->velocity_at) / TICK_MS);
        c->velocity = (Velocity){(x - c->x) / elapsed, (y - c->y) / elapsed,
                                 (z - c->z) / elapsed};
        c->velocity_at = now;
    }
    c->grounded = grounded && (survival_mode || y <= ARENA_FLOOR + 0.015);
    if (c->grounded) c->falling = false;
    else if (position && fabs(y - c->y) > 0.001)
        c->falling = y < c->y && c->anticheat.jump_peak >= 0.25;
    c->x = x;
    c->y = y;
    c->z = z;
    if (look) {
        if (anticheat_enabled) {
            double turn_yaw = remainder((double)yaw - c->yaw, 360);
            double turn_pitch = pitch - c->pitch;
            double mean_pitch = (pitch + c->pitch) * 0.5 / DEGREES_PER_RADIAN;
            double turn = hypot(turn_yaw * cos(mean_pitch), turn_pitch);
            if (turn >= 1) {
                c->anticheat.aim.turn_at = now;
                c->anticheat.aim.turn_degrees = turn;
            }
        }
        c->yaw = fmodf(yaw, 360.0f);
        c->pitch = pitch;
    }
    c->moved = true;
}

static Velocity take_knockback(Velocity velocity, bool grounded,
                               double strength, double dx, double dz)
{
    double distance = hypot(dx, dz);
    return (Velocity){
        velocity.x * 0.5 + strength * dx / distance,
        grounded ? fmin(0.4, velocity.y * 0.5 + strength) : velocity.y,
        velocity.z * 0.5 + strength * dz / distance
    };
}

static Velocity current_velocity(const Client *c, uint64_t now)
{
    if (c == &training.player)
        return (Velocity){training.push_x, training.vertical_speed, training.push_z};
    return now - c->velocity_at <= 3 * TICK_MS ? c->velocity : (Velocity){0};
}

static void write_velocity(Packet *p, Velocity velocity)
{
    double magnitude = fmax(fabs(velocity.x), fmax(fabs(velocity.y), fabs(velocity.z)));
    if (magnitude < 1.0 / 32766.0) {
        u8(p, 0);
        return;
    }
    uint64_t scale = (uint64_t)ceil(magnitude);
    uint64_t packed = (scale & 3) | (scale >= 4 ? 4 : 0);
    packed |= (uint64_t)lround((velocity.x / scale + 1) * 16383) << 3;
    packed |= (uint64_t)lround((velocity.y / scale + 1) * 16383) << 18;
    packed |= (uint64_t)lround((velocity.z / scale + 1) * 16383) << 33;
    /* Java 1.21.10 writes the two low bytes separately, then a big-endian int. */
    u8(p, (uint8_t)packed);
    u8(p, (uint8_t)(packed >> 8));
    be(p, packed >> 16, 4);
    if (scale >= 4) var(p, (uint32_t)(scale >> 2));
}

static void send_velocity(Client *c, Velocity velocity, uint64_t now)
{
    if (c == &training.player) {
        training.push_x = velocity.x;
        training.push_z = velocity.z;
        training.vertical_speed = velocity.y;
    }

    c->knockback_until = now + 14 * TICK_MS;
    c->move_budget = fmax(c->move_budget, 1.6);
    Packet p = {.data = {CB_VELOCITY}, .len = 1};
    var(&p, c->id);
    write_velocity(&p, velocity);
    broadcast(&p, NULL);
}

static void tick_consumables(Client *c, uint64_t now)
{
    if (c->eating && now >= c->eat_until) {
        --c->apples;
        entity_status(c, 9); /* Finish using the active item. */
        eat_apple(c, false, now);
        inventory(c);
        equipment(NULL, c);
        healing_effects(c, 100, 2400, 0, now);
        combat_sound(c, "minecraft:entity.player.burp", now);
    }
    if (c->regen_until && now >= c->regen_until) {
        c->regen_until = 0;
        effect(c, REGENERATION, 0, 0);
    } else if (c->regen_until && now >= c->next_regen) {
        c->next_regen += 25 * TICK_MS;
        if (c->health < 20) set_health(c, fminf(20, c->health + 1));
    }
    if (c->absorption_until && now >= c->absorption_until) {
        c->absorption_until = 0;
        effect(c, ABSORPTION, 0, 0);
        absorption(c, 0);
    }
    if (c->fire_resist_until && now >= c->fire_resist_until) {
        c->fire_resist_until = 0;
        effect(c, FIRE_RESISTANCE, 0, 0);
    }
}

static bool rescue_with_totem(Client *c, uint64_t now)
{
    if (c->slot != 3 || !c->totem) return false;
    c->totem = false;
    entity_status(c, 35);
    clear_effects(c);
    set_health(c, 1);
    healing_effects(c, 900, 100, 1, now);
    c->fire_resist_until = now + 800 * TICK_MS;
    effect(c, FIRE_RESISTANCE, 0, 800);
    inventory(c);
    equipment(NULL, c);
    return true;
}

static Client *attack_target(const Client *attacker, uint32_t id)
{
    if (attacker == training.opponent && id == training.player.id) return &training.player;
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[i]) && clients[i].id == id) return &clients[i];
    return NULL;
}

static void animate(const Client *c, uint8_t animation, const Client *except)
{
    Packet p = {.data = {CB_SWING}, .len = 1};
    var(&p, c->id);
    u8(&p, animation);
    broadcast(&p, except);
}

static void select_weapon(Client *c, unsigned slot, uint64_t now)
{
    if (held_item_id(c, c->slot) != held_item_id(c, slot)) c->charge_at = now;
    if (c->slot != slot) {
        eat_apple(c, false, now);
        c->anticheat.aim_target = 0;
    }
    c->slot = slot;
}

static float attack_charge(const Client *c, uint64_t now)
{
    unsigned held = weapon(c, c->slot);
    double speed = held == IRON_SWORD ? 1.6 : held == IRON_AXE ? 0.9 : 4.0;
    uint64_t ticks = now / TICK_MS - c->charge_at / TICK_MS;
    return (float)fmin(1, ((double)ticks + 0.5) * speed / 20);
}

static CombatPose combat_pose(const Client *c, uint64_t now)
{
    return (CombatPose){c->x, c->y, c->z, c->sneaking ? 1.5 : 1.8, now};
}

static double reach_squared(const Client *attacker, CombatPose pose)
{
    double dx = fmax(fabs(pose.x - attacker->x) - PLAYER_HALF_WIDTH, 0);
    double dz = fmax(fabs(pose.z - attacker->z) - PLAYER_HALF_WIDTH, 0);
    double eye = attacker->y + (attacker->sneaking ? 1.27 : 1.62);
    double dy = fmax(fmax(pose.y - eye, eye - (pose.y + pose.height)), 0);
    return dx * dx + dy * dy + dz * dz;
}

static void remember_pose(Client *c, uint64_t now)
{
    c->anticheat.poses[c->anticheat.pose_index] = combat_pose(c, now);
    c->anticheat.pose_index = (c->anticheat.pose_index + 1) % REACH_HISTORY;
    if (c->anticheat.pose_count < REACH_HISTORY) ++c->anticheat.pose_count;
}

static bool facing_pose(const Client *attacker, CombatPose pose)
{
    double dx = pose.x - attacker->x, dz = pose.z - attacker->z;
    double eye = attacker->y + (attacker->sneaking ? 1.27 : 1.62);
    double dy = fmax(pose.y + 0.25, fmin(eye, pose.y + pose.height - 0.15)) - eye;
    if (dx * dx + dz * dz < 0.85 * 0.85 && fabs(dy) < 0.5) return true;
    double yaw = attacker->yaw / DEGREES_PER_RADIAN;
    double pitch = attacker->pitch / DEGREES_PER_RADIAN;
    double dot = -dx * sin(yaw) * cos(pitch) - dy * sin(pitch) +
                 dz * cos(yaw) * cos(pitch);
    return dot >= 0.45 * sqrt(dx * dx + dy * dy + dz * dz);
}

static bool aim_intersects(const Client *attacker, CombatPose pose, double margin, double reach)
{
    double yaw = attacker->yaw / DEGREES_PER_RADIAN;
    double pitch = attacker->pitch / DEGREES_PER_RADIAN;
    double eye = attacker->y + (attacker->sneaking ? 1.27 : 1.62);
    double half_width = PLAYER_HALF_WIDTH + margin;
    const double direction[] = {-sin(yaw) * cos(pitch), -sin(pitch), cos(yaw) * cos(pitch)};
    const double origin[] = {attacker->x, eye, attacker->z};
    const double low[] = {pose.x - half_width, pose.y - margin, pose.z - half_width};
    const double high[] = {pose.x + half_width, pose.y + pose.height + margin, pose.z + half_width};
    double near = 0, far = reach;
    for (size_t i = 0; i < ARRAY_COUNT(direction); ++i) {
        if (fabs(direction[i]) < 0.000001) {
            if (origin[i] < low[i] || origin[i] > high[i]) return false;
            continue;
        }
        double a = (low[i] - origin[i]) / direction[i];
        double b = (high[i] - origin[i]) / direction[i];
        near = fmax(near, fmin(a, b));
        far = fmin(far, fmax(a, b));
        if (near > far) return false;
    }
    return true;
}

typedef struct {
    double nearest;
    CombatPose pose;
    bool facing, near_edge, hit, exact;
} AttackCheck;

static void check_attack_pose(const Client *attacker, CombatPose pose, AttackCheck *check)
{
    double distance = reach_squared(attacker, pose);
    check->nearest = fmin(check->nearest, distance);
    if (distance > MELEE_REACH * MELEE_REACH) return;
    check->facing |= facing_pose(attacker, pose);
    if (!aim_intersects(attacker, pose, 0.035, MELEE_REACH)) {
        if (!check->near_edge) check->near_edge = aim_intersects(attacker, pose, 0.10, MELEE_REACH);
        return;
    }
    bool exact = aim_intersects(attacker, pose, 0, MELEE_REACH);
    if (!check->hit || (exact && !check->exact)) {
        check->pose = pose;
        check->hit = true;
        check->exact = exact;
    }
}

static AttackCheck plausible_attack(const Client *attacker, const Client *victim, uint64_t now)
{
    AttackCheck check = {.nearest = INFINITY};
    CombatPose newer = combat_pose(victim, now);
    check_attack_pose(attacker, newer, &check);

    uint64_t window = 150 + attacker->anticheat.ping_ms / 2;
    if (window > 250) window = 250;
    size_t index = victim->anticheat.pose_index;
    for (size_t i = 0; i < victim->anticheat.pose_count && !check.exact; ++i) {
        index = (index + REACH_HISTORY - 1) % REACH_HISTORY;
        CombatPose older = victim->anticheat.poses[index];
        if (now - older.time > window || older.time < victim->anticheat.teleported_at) break;
        /* A client may attack at an interpolated position between snapshots. */
        if (newer.time > older.time && newer.time - older.time <= 75 &&
            newer.height == older.height) {
            for (unsigned part = 1; part <= 3 && !check.exact; ++part) {
                double fraction = part * 0.25;
                CombatPose between = {
                    older.x + (newer.x - older.x) * fraction,
                    older.y + (newer.y - older.y) * fraction,
                    older.z + (newer.z - older.z) * fraction,
                    newer.height, older.time + (newer.time - older.time) * part / 4
                };
                check_attack_pose(attacker, between, &check);
            }
        }
        if (!check.exact) check_attack_pose(attacker, older, &check);
        newer = older;
    }
    return check;
}

static void log_aim_pattern(Client *c, unsigned kind, const char *description, uint64_t now)
{
    uint64_t *last_notice = &c->anticheat.aim.last_notice_at[kind];
    if (*last_notice && now - *last_notice < 30000) return;
    *last_notice = now;
    fprintf(stderr, "[anticheat] %s: suspicious %s (review only)\n", c->name, description);
}

static void record_attack_aim(Client *c, const Client *victim, AttackCheck check, uint64_t now)
{
    AimEvidence *aim = &c->anticheat.aim;
    if (aim->last_hit_at && now - aim->last_hit_at < 150) return;
    CombatPose pose = check.pose;
    double dx = pose.x - c->x, dz = pose.z - c->z;
    double distance = hypot(dx, dz);
    double eye = c->y + (c->sneaking ? 1.27 : 1.62);
    double yaw = atan2(-dx, dz) * DEGREES_PER_RADIAN;
    double pitch = atan2(eye - (pose.y + pose.height * 0.55), distance) * DEGREES_PER_RADIAN;
    double error_yaw = remainder(c->yaw - yaw, 360);
    double error_pitch = c->pitch - pitch;
    bool recent = aim->last_hit_at && now - aim->last_hit_at <= 2500;
    bool centered = check.exact && distance >= 1.6 && hypot(error_yaw, error_pitch) <= 1.5;
    bool snap = centered && aim->turn_degrees >= 45 && now - aim->turn_at <= 100 &&
                aim->turn_at > aim->last_hit_at;
    aim->snap_hits = snap ? (recent ? aim->snap_hits + 1 : 1) : 0;
    if (aim->snap_hits >= 4) log_aim_pattern(c, 0, "snap aim / aimbot", now);

    double bearing_change = hypot(remainder(yaw - aim->target_yaw, 360), pitch - aim->target_pitch);
    bool tracks = centered && recent && aim->target_id == victim->id &&
        aim->target_spawn_at == victim->anticheat.teleported_at &&
        bearing_change >= 3 && bearing_change <= 35 &&
        hypot(error_yaw - aim->error_yaw, error_pitch - aim->error_pitch) <= 0.65;
    aim->tracked_hits = tracks ? aim->tracked_hits + 1 : 0;
    if (aim->tracked_hits >= 7) log_aim_pattern(c, 1, "target tracking / aim assist", now);

    aim->last_hit_at = now;
    aim->target_id = victim->id;
    aim->target_spawn_at = victim->anticheat.teleported_at;
    aim->target_yaw = yaw;
    aim->target_pitch = pitch;
    aim->error_yaw = error_yaw;
    aim->error_pitch = error_pitch;
}

static bool victim_ready(const Client *victim, uint64_t now)
{
    return !victim->pending_teleport && now >= victim->protected_until;
}

static bool blocks_attack(const Client *victim, const Client *attacker, uint64_t now)
{
    if (!victim->using_shield || now - victim->shield_raised_at < SHIELD_RAISE_MS) return false;
    double yaw = victim->yaw / DEGREES_PER_RADIAN;
    return -(attacker->x - victim->x) * sin(yaw) +
            (attacker->z - victim->z) * cos(yaw) > 0;
}

static void disable_shield(Client *victim, uint64_t now)
{
    shield_use(victim, false, now);
    shield_cooldown(victim, SHIELD_DISABLE_TICKS, now);
    combat_sound(victim, "minecraft:item.shield.break", now);
}

static void wear_gear(Client *c, enum Gear piece, unsigned amount, uint64_t now)
{
    if (!has_gear(c, piece)) return;
    c->wear[piece] = (uint16_t)fmin(gear[piece].max_damage, c->wear[piece] + amount);
    update_gear_slot(c, piece);
    if (c->wear[piece] == gear[piece].max_damage) {
        if (piece == OFFHAND) shield_use(c, false, now);
        combat_sound(c, "minecraft:entity.item.break", now);
        equipment(NULL, c);
    }
}

enum HitResult { HIT_MISSED, HIT_LANDED, HIT_ROUND_END };

static enum HitResult register_elimination(Client *attacker, Client *victim, uint64_t now)
{
    ++attacker->kills;
    char text[128];
    if (attacker->kills < KILLS_TO_WIN) {
        snprintf(text, sizeof(text), "%s eliminated %s (%u/%d).",
                 attacker->name, victim->name, attacker->kills, KILLS_TO_WIN);
        message(NULL, text, false);
        send_score(attacker);
        respawn(victim, now);
        return HIT_LANDED;
    }
    snprintf(text, sizeof(text), "%s wins the match! A new round has started.", attacker->name);
    message(NULL, text, false);
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (playing(&clients[i])) reset_player(&clients[i], now);
    if (training.opponent) reset_player(&training.player, now);
    return HIT_ROUND_END;
}

static enum HitResult melee_damage(Client *attacker, Client *victim, float damage,
                                   double extra_knockback, bool critical, uint64_t now)
{
    double dx = victim->x - attacker->x;
    double dz = victim->z - attacker->z;
    double yaw = attacker->yaw / DEGREES_PER_RADIAN;
    if (hypot(dx, dz) < 0.0032) {
        dx = -sin(yaw);
        dz = cos(yaw);
    }
    if (blocks_attack(victim, attacker, now)) {
        combat_sound(victim, "minecraft:item.shield.block", now);
        if (damage >= 3) wear_gear(victim, OFFHAND, (unsigned)damage + 1, now);
        if (weapon(attacker, attacker->slot) == IRON_AXE && has_gear(victim, OFFHAND))
            disable_shield(victim, now);
        Velocity v = take_knockback(current_velocity(attacker, now), attacker->grounded,
                                     0.5, -dx, -dz);
        send_velocity(attacker, v, now);
        return HIT_MISSED;
    }

    bool fresh = now >= victim->hurt_until;
    float applied = fresh ? damage : damage - victim->last_damage;
    if (applied <= 0) return HIT_MISSED;
    victim->last_damage = damage;
    if (fresh) victim->hurt_until = now + HURT_WINDOW_MS;
    if (victim->armored) {
        unsigned points = 0;
        for (enum Gear piece = HELMET; piece <= BOOTS; ++piece) {
            if (!has_gear(victim, piece)) continue;
            wear_gear(victim, piece, (unsigned)fmaxf(1, applied / 4), now);
            if (has_gear(victim, piece)) points += gear[piece].armor;
        }
        /* Iron armor has zero armor toughness. */
        float effective = fminf(20, fmaxf(points / 5.0f, points - applied / 2));
        applied *= 1 - effective / 25;
    }

    if (fresh) {
        Packet p = {.data = {CB_DAMAGE}, .len = 1};
        var(&p, victim->id);
        var(&p, damage_player_attack);
        var(&p, attacker->id + 1);
        var(&p, attacker->id + 1);
        u8(&p, 0);
        broadcast(&p, NULL);

        p.len = 1;
        p.data[0] = CB_HURT;
        var(&p, victim->id);
        float tilt = (float)(atan2(-dz, -dx) * DEGREES_PER_RADIAN - victim->yaw);
        f32(&p, tilt);
        send_packet(victim, &p);
    }
    if (critical) animate(victim, 4, NULL);
    if (victim->absorption > 0) {
        float absorbed = fminf(applied, victim->absorption);
        absorption(victim, victim->absorption - absorbed);
        applied -= absorbed;
    }
    if (victim->health > applied) {
        if (applied > 0) set_health(victim, victim->health - applied);
    } else if (!rescue_with_totem(victim, now)) {
        return register_elimination(attacker, victim, now);
    }
    if (fresh || extra_knockback > 0) {
        Velocity v = current_velocity(victim, now);
        if (fresh) v = take_knockback(v, victim->grounded, 0.4, dx, dz);
        if (extra_knockback > 0)
            v = take_knockback(v, victim->grounded, extra_knockback, -sin(yaw), cos(yaw));
        send_velocity(victim, v, now);
    }
    return HIT_LANDED;
}

static void sweep_particles(const Client *c)
{
    double yaw = c->yaw / DEGREES_PER_RADIAN;
    Packet p = {.data = {CB_PARTICLE, 0, 0}, .len = 3};
    f64(&p, c->x - sin(yaw));
    f64(&p, c->y + 0.9);
    f64(&p, c->z + cos(yaw));
    for (unsigned i = 0; i < 4; ++i) f32(&p, 0);
    be(&p, 1, 4);
    var(&p, 65); /* minecraft:sweep_attack */
    broadcast(&p, NULL);
}

static void apply_attack(Client *attacker, Client *victim, uint64_t now)
{
    if (!victim || victim == attacker || attacker->using_shield || attacker->eating ||
        !victim_ready(attacker, now) || !victim_ready(victim, now)) return;
    unsigned held = weapon(attacker, attacker->slot);
    float base = held == IRON_SWORD ? 6 : held == IRON_AXE ? 9 : 1;
    float charge = attack_charge(attacker, now);
    attacker->charge_at = now;
    bool charged = charge > 0.9f;
    bool sprint_hit = charged && attacker->sprinting;
    bool critical = charged && attacker->falling && !attacker->grounded && !attacker->sprinting;
    Velocity movement = current_velocity(attacker, now);
    bool sweep = charged && held == IRON_SWORD && !critical && !sprint_hit &&
                 attacker->grounded && hypot(movement.x, movement.z) < 0.25;
    float damage = base * (0.2f + 0.8f * charge * charge);
    if (critical) damage *= 1.5f;
    if (sprint_hit) combat_sound(attacker, "minecraft:entity.player.attack.knockback", now);

    double x = victim->x, y = victim->y, z = victim->z;
    enum HitResult result = melee_damage(attacker, victim, damage,
                                          sprint_hit ? 0.5 : 0, critical, now);
    if (result == HIT_MISSED) {
        combat_sound(attacker, "minecraft:entity.player.attack.nodamage", now);
        return;
    }
    attacker->last_hit = now;
    if (result != HIT_ROUND_END && held)
        wear_gear(attacker, weapon_slot(attacker->slot), held == IRON_AXE ? 2 : 1, now);
    if (sprint_hit) {
        update_stance(attacker, attacker->sneaking, false);
        if (attacker == &training.player && result != HIT_ROUND_END) {
            training.push_x *= 0.6;
            training.push_z *= 0.6;
        }
    }
    const char *sound = critical ? "minecraft:entity.player.attack.crit" :
                        sweep ? "minecraft:entity.player.attack.sweep" :
                        charged ? "minecraft:entity.player.attack.strong" :
                                  "minecraft:entity.player.attack.weak";
    combat_sound(attacker, sound, now);
    if (!sweep || result == HIT_ROUND_END) return;
    sweep_particles(attacker);
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *other = &clients[i];
        if (!playing(other) || other == attacker || other == victim || !victim_ready(other, now) ||
            fabs(other->x - x) >= 1.6 || fabs(other->z - z) >= 1.6 ||
            fabs(other->y - y) >= 2.05) continue;
        double dx = other->x - attacker->x;
        double dy = other->y - attacker->y;
        double dz = other->z - attacker->z;
        if (dx * dx + dy * dy + dz * dz >= 9) continue;
        if (melee_damage(attacker, other, charge, 0.4, false, now) == HIT_ROUND_END) break;
    }
}

static void attack(Client *attacker, Client *victim, uint64_t now)
{
    if (victim && reach_squared(attacker, combat_pose(victim, now)) < 9)
        apply_attack(attacker, victim, now);
}

static void apply_player_attack(Client *c, Client *victim, AttackCheck check, uint64_t now)
{
    if (c->using_shield || c->eating) return;
    if (c == training.opponent && victim == &training.player &&
        training.copy.mode == COPY_RECORDING) training.copy.actions |= COPY_ATTACK;
    if (anticheat_enabled) record_attack_aim(c, victim, check, now);
    apply_attack(c, victim, now);
}

static void check_pending_attack(Client *c, uint64_t now)
{
    if (!c->anticheat.aim_target) return;
    Client *victim = attack_target(c, c->anticheat.aim_target);
    if (!victim || !victim_ready(victim, now) || !victim_ready(c, now) ||
        victim->anticheat.teleported_at != c->anticheat.aim_target_teleport) {
        c->anticheat.aim_target = 0;
        return;
    }
    AttackCheck check = plausible_attack(c, victim, now);
    if (now <= c->anticheat.aim_until && check.hit) {
        c->anticheat.aim_target = 0;
        apply_player_attack(c, victim, check, now);
    } else if (now >= c->anticheat.aim_until) {
        c->anticheat.aim_target = 0;
        if (!check.hit && !check.near_edge && check.nearest <= MELEE_REACH * MELEE_REACH)
            flag_violation(c, check.facing ? "attack misses server hitbox (possible hitbox expansion)" :
                                           "attacks while facing away", 1, now);
    }
}

static void validate_player_attack(Client *c, uint32_t id, uint64_t now)
{
    if (anticheat_enabled && !take_token(&c->anticheat.attacks, now, 0.035, 32)) {
        flag_violation(c, "attack packet rate", 2, now);
        return;
    }
    if (id == c->id) {
        flag_violation(c, "self-targeted melee attack", 2, now);
        return;
    }
    Client *victim = attack_target(c, id);
    if (!victim || !victim_ready(victim, now) || !victim_ready(c, now) ||
        c->using_shield || c->eating) return;
    if (!anticheat_enabled) {
        if (reach_squared(c, combat_pose(victim, now)) <= MELEE_REACH * MELEE_REACH)
            apply_player_attack(c, victim, (AttackCheck){0}, now);
        return;
    }

    AttackCheck check = plausible_attack(c, victim, now);
    if (check.hit) {
        c->anticheat.aim_target = 0;
        apply_player_attack(c, victim, check, now);
    } else if (check.nearest > MELEE_REACH * MELEE_REACH) {
        if (check.nearest > 3.35 * 3.35) flag_violation(c, "melee outside reach", 2, now);
    } else if (!c->anticheat.aim_target) {
        /* An attack can arrive just before the corresponding look packet. */
        c->anticheat.aim_target = id;
        c->anticheat.aim_until = now + 100;
        c->anticheat.aim_target_teleport = victim->anticheat.teleported_at;
    }
}

static void remember_copy_frame(uint64_t now)
{
    const Client *c = training.opponent;
    CopyFrame *frame = &training.copy.frames[training.copy.count++];
    double heading = training.copy.heading;
    double dx = c->x - training.copy.x;
    double dz = c->z - training.copy.z;
    training.copy.heading = bearing_to(c, &training.player);
    *frame = (CopyFrame){
        .forward = (float)(-dx * sin(heading) + dz * cos(heading)),
        .side = (float)(dx * cos(heading) + dz * sin(heading)),
        .height = (float)fmax(0, c->y - ARENA_FLOOR),
        .yaw_offset = (float)remainder(c->yaw - training.copy.heading * DEGREES_PER_RADIAN, 360),
        .pitch = c->pitch, .slot = (uint8_t)c->slot,
        .actions = (uint8_t)training.copy.actions,
        .grounded = c->grounded, .sprinting = c->sprinting,
        .sneaking = c->sneaking, .using_shield = c->using_shield, .eating = c->eating
    };
    training.copy.x = c->x;
    training.copy.z = c->z;
    training.copy.actions = 0;
    if (training.copy.count == COPY_FRAMES) finish_recording(now);
}

static void copy_command(Client *c, uint64_t now)
{
    if (c != training.opponent) {
        message(c, "Use /copy when you are alone with the training bot.", false);
    } else if (training.copy.mode == COPY_RECORDING) {
        if (training.copy.actions) remember_copy_frame(now);
        if (training.copy.mode == COPY_RECORDING) finish_recording(now);
    } else if (training.copy.mode != COPY_OFF) {
        training.copy.mode = COPY_OFF;
        message(c, "Normal practice resumed. Use /copy to record again.", false);
    } else if (!c->grounded || c->pending_teleport) {
        message(c, "Land before starting the recording.", false);
    } else {
        training.copy.mode = COPY_RECORDING;
        training.copy.count = 0;
        training.copy.actions = 0;
        training.copy.record_until = now + COPY_DURATION_MS;
        training.copy.x = c->x;
        training.copy.z = c->z;
        training.copy.heading = bearing_to(c, &training.player);
        training.copy.start_distance = hypot(c->x - training.player.x, c->z - training.player.z);
        message(c, "Recording for up to 15 seconds. Fight normally. Use /copy to replay now.", false);
    }
}

static void walk_bot(double heading, double forward, double side)
{
    Client *bot = &training.player;
    double x = bot->x - sin(heading) * forward + cos(heading) * side + training.push_x;
    double z = bot->z + cos(heading) * forward + sin(heading) * side + training.push_z;
    bot->x = fmax(-ARENA_EDGE, fmin(ARENA_EDGE, x));
    bot->z = fmax(-ARENA_EDGE, fmin(ARENA_EDGE, z));
    double friction = bot->grounded ? 0.546 : 0.91;
    training.push_x = x == bot->x && fabs(training.push_x) > 0.001 ? training.push_x * friction : 0;
    training.push_z = z == bot->z && fabs(training.push_z) > 0.001 ? training.push_z * friction : 0;
}

static void advance_bot_jump(void)
{
    Client *bot = &training.player;
    bot->falling = training.vertical_speed < 0;
    bot->y += training.vertical_speed;
    bot->grounded = bot->y <= ARENA_FLOOR;
    if (bot->grounded) {
        bot->y = ARENA_FLOOR;
        bot->falling = false;
        training.vertical_speed = 0;
    } else {
        training.vertical_speed = (training.vertical_speed - 0.08) * 0.98;
    }
}

static void aim_bot(double max_turn)
{
    Client *bot = &training.player;
    Client *opponent = training.opponent;
    double target_yaw = bearing_to(bot, opponent) * DEGREES_PER_RADIAN;
    double distance = hypot(bot->x - opponent->x, bot->z - opponent->z);
    double eye = bot->y + (bot->sneaking ? 1.27 : 1.62);
    double torso = opponent->y + (opponent->sneaking ? 0.8 : 0.95);
    double target_pitch = atan2(eye - torso, distance) * DEGREES_PER_RADIAN;
    double yaw_delta = remainder(target_yaw - bot->yaw, 360);
    double pitch_delta = target_pitch - bot->pitch;
    double turn = hypot(yaw_delta, pitch_delta);
    double fraction = turn > max_turn ? max_turn / turn : 1;
    bot->yaw = (float)remainder(bot->yaw + yaw_delta * fraction, 360);
    bot->pitch += (float)(pitch_delta * fraction);
}

/* A replayed swing can miss when its recorded aim crosses empty space. */
static bool bot_aim_hits(double reach)
{
    return aim_intersects(&training.player, combat_pose(training.opponent, 0), 0.03, reach);
}

static void replay_bot_frame(uint64_t now, double heading)
{
    Client *bot = &training.player;
    const CopyFrame *frame = &training.copy.frames[training.copy.index++];
    walk_bot(heading, frame->forward, frame->side);
    if (now < bot->knockback_until && (!bot->grounded || training.vertical_speed > 0)) {
        advance_bot_jump();
    } else {
        double y = ARENA_FLOOR + frame->height;
        training.vertical_speed = frame->grounded ? 0 : (y - bot->y - 0.08) * 0.98;
        bot->falling = !frame->grounded && y < bot->y - 0.001;
        bot->grounded = frame->grounded;
        bot->y = y;
    }
    bot->yaw = (float)remainder(bearing_to(bot, training.opponent) * DEGREES_PER_RADIAN +
                                frame->yaw_offset, 360);
    bot->pitch = frame->pitch;
    update_stance(bot, frame->sneaking, frame->sprinting);
    if (bot->slot != frame->slot) {
        select_weapon(bot, frame->slot, now);
        equipment(NULL, bot);
    }
    if (!frame->using_shield) shield_use(bot, false, now);
    if (!frame->eating) eat_apple(bot, false, now);
    if (frame->using_shield) shield_use(bot, true, now);
    if (frame->eating) eat_apple(bot, true, now);
    publish_move(bot);
    if (frame->actions & (COPY_SWING_MAIN | COPY_ATTACK)) animate(bot, 0, bot);
    if (frame->actions & COPY_SWING_OFF) animate(bot, 3, bot);
    if ((frame->actions & COPY_ATTACK) && bot_aim_hits(MELEE_REACH)) attack(bot, training.opponent, now);
    if (training.copy.mode == COPY_REPLAY && training.copy.index == training.copy.count)
        prepare_replay(now);
}

static void tick_training(uint64_t now)
{
    Client *opponent = training.opponent;
    if (!opponent || !playing(opponent) || opponent->pending_teleport) return;
    if (training.copy.mode == COPY_RECORDING && now >= training.copy.record_until)
        finish_recording(now);

    Client *bot = &training.player;
    double heading = bearing_to(bot, opponent);
    double distance = hypot(bot->x - opponent->x, bot->z - opponent->z);
    if (training.copy.mode == COPY_APPROACH) {
        shield_use(bot, false, now);
        eat_apple(bot, false, now);
        update_stance(bot, false, false);
        double error = distance - training.copy.start_distance;
        if (!bot->grounded || training.vertical_speed > 0 ||
            now < bot->protected_until || now < opponent->protected_until ||
            (fabs(error) > 0.4 && now < training.copy.approach_until)) {
            walk_bot(heading, fmax(-0.24, fmin(0.24, error)), 0);
            advance_bot_jump();
            aim_bot(180);
            publish_move(bot);
            return;
        }
        training.copy.mode = COPY_REPLAY;
    }
    if (training.copy.mode == COPY_REPLAY) {
        replay_bot_frame(now, heading);
        return;
    }

    unsigned level = bot_level(opponent);
    const BotDifficulty *difficulty = &bot_difficulties[level - 1];
    if (level >= 4 && opponent->using_shield && now - opponent->shield_raised_at >= SHIELD_RAISE_MS)
        training.axe_until = now + 1400;
    unsigned slot = level >= 4 && now < training.axe_until && has_gear(bot, AXE) ? AXE : SWORD;
    if (!has_gear(bot, SWORD) && has_gear(bot, AXE)) slot = AXE;
    if (bot->eating || (level >= 5 && bot->health <= 8 && distance > 4.5 && bot->apples)) slot = 2;
    if (bot->slot != slot) {
        select_weapon(bot, slot, now);
        equipment(NULL, bot);
    }
    if (slot == 2) eat_apple(bot, true, now);
    if (difficulty->dodge_ms && !opponent->grounded && distance < 3.6 && now >= training.next_dodge) {
        training.dodge_until = now + 250;
        training.next_dodge = now + difficulty->dodge_ms;
    }
    bool dodging = difficulty->dodge_ms && now < training.dodge_until;
    shield_use(bot, level >= 4 && !dodging && !opponent->grounded && bot->grounded && distance < 3.0,
               now);
    if (distance > difficulty->reach + 0.35 || now < opponent->protected_until)
        training.engaged_at = 0;
    else if (!training.engaged_at)
        training.engaged_at = now;
    bool ready = !bot->eating && now >= training.next_swing && now >= bot->protected_until &&
                 training.engaged_at && now - training.engaged_at >= difficulty->reaction_ms &&
                 attack_charge(bot, now) > 0.9f;
    if (difficulty->jump_ms && ready && !dodging && !bot->using_shield &&
        bot->grounded && training.vertical_speed <= 0 && distance >= 1.7 &&
        now >= training.next_jump) {
        training.vertical_speed = 0.42;
        training.next_jump = now + difficulty->jump_ms;
    }

    double forward = fmax(-0.14, fmin(difficulty->speed, (distance - 2.2) * 0.4));
    double strafe = distance < 4 ? difficulty->strafe : 0;
    if (dodging) {
        forward = -0.23;
        strafe = 0.19;
    } else if (now - bot->last_hit < 150) {
        forward = -0.12;
    }
    if ((now / 650) % 2) strafe = -strafe;
    if (bot->eating) {
        forward = -0.06;
        strafe *= 0.2;
    } else if (bot->using_shield) {
        forward *= 0.2;
        strafe *= 0.2;
    }
    if (hypot(training.push_x, training.push_z) > 0.07) forward = strafe = 0;
    walk_bot(heading, forward, strafe);
    advance_bot_jump();
    update_stance(bot, false, bot->grounded && forward > 0.24);
    aim_bot(difficulty->turn_degrees);
    publish_move(bot);
    if (ready && !dodging && !bot->using_shield &&
        (bot->grounded || bot->falling) && bot_aim_hits(difficulty->reach)) {
        animate(bot, 0, bot);
        training.next_swing = now + difficulty->swing_ms;
        attack(bot, opponent, now);
    }
}

static void block_action(Client *c, uint32_t id, Reader *r, uint64_t now)
{
    uint32_t action = read_var(r);
    uint64_t pos = read_be(r, 8);
    unsigned face;
    float hit_y = 0.5f;
    if (id == SB_DIG) {
        face = (unsigned)read_be(r, 1);
    } else {
        face = read_var(r);
        read_float(r); /* Cursor x. */
        hit_y = read_float(r);
        read_be(r, 6); /* Cursor z, two flags. */
        if (!isfinite(hit_y) || hit_y < -0.001f || hit_y > 1.001f) return;
    }
    uint32_t sequence = read_var(r);
    if (!done(r)) return;
    if (id == SB_DIG && action >= 3) {
        if (survival_mode && (action == 3 || action == 4)) {
            SurvivalStack *slot = &c->survival.slots[36 + c->slot];
            survival_drop_stack(c, slot, action == 3 ? slot->count : 1, now);
            inventory(c);
            equipment(NULL, c);
        } else if (action == 6 && survival_mode) {
            SurvivalStack *held = &c->survival.slots[36 + c->slot];
            SurvivalStack temporary = c->survival.slots[45];
            c->survival.slots[45] = *held;
            *held = temporary;
            inventory(c);
            equipment(NULL, c);
        } else if (action == 5) {
            if (survival_mode) survival_stop_eating(c);
            else {
                shield_use(c, false, now);
                eat_apple(c, false, now);
            }
        } else inventory(c);
        return;
    }

    int x = (int)(pos >> 38);
    int y = (int)(pos & 4095);
    int z = (int)((pos >> 12) & 0x3ffffff);
    if (x >= (1 << 25)) x -= 1 << 26;
    if (y >= (1 << 11)) y -= 1 << 12;
    if (z >= (1 << 25)) z -= 1 << 26;
    if (survival_mode) {
        survival_edit(c, id, action, face, x, y, z, hit_y, now);
        Packet p = {.data = {CB_BLOCK_ACK}, .len = 1};
        var(&p, sequence);
        send_packet(c, &p);
        return;
    }
    Packet p = {.data = {CB_BLOCK_UPDATE}, .len = 1};
    be(&p, pos, 8);
    var(&p, arena_block(x, y, z));
    send_packet(c, &p);
    p.len = 1;
    p.data[0] = CB_BLOCK_ACK;
    var(&p, sequence);
    send_packet(c, &p);
}

static bool normalize_chat(char *text)
{
    uint8_t *read = (uint8_t *)text, *write = (uint8_t *)text;
    while (*read) {
        uint8_t first = *read;
        if (first < 128) {
            *write++ = first < 32 || first == 127 ? ' ' : first;
            ++read;
            continue;
        }
        unsigned width = first >= 0xc2 && first <= 0xdf ? 2 :
                         first >= 0xe0 && first <= 0xef ? 3 :
                         first >= 0xf0 && first <= 0xf4 ? 4 : 0;
        if (!width) return false;
        for (unsigned i = 1; i < width; ++i)
            if ((read[i] & 0xc0) != 0x80) return false;
        if ((first == 0xe0 && read[1] < 0xa0) || (first == 0xed && read[1] >= 0xa0) ||
            (first == 0xf0 && read[1] < 0x90) || (first == 0xf4 && read[1] >= 0x90)) return false;
        /* Keep the NBT component in the common subset of UTF-8 and Java modified UTF-8. */
        if (width == 4) *write++ = '?';
        else for (unsigned i = 0; i < width; ++i) write[i] = read[i];
        if (width < 4) write += width;
        read += width;
    }
    *write = 0;
    return true;
}

#include "dashboard_control.h"

static void handle_play(Client *c, uint32_t id, Reader *r, uint64_t now)
{
    active_dimension = c->dimension;
    switch (id) {
    case SB_CHAT: {
        char text[769];
        if (!read_string(r, text, sizeof(text))) break;
        read_be(r, 8); /* Timestamp. */
        read_be(r, 8); /* Salt. */
        uint64_t signature = read_be(r, 1);
        if (signature > 1) break;
        if (signature) for (unsigned i = 0; i < 32; ++i) read_be(r, 8);
        read_var(r); /* Last-seen offset. */
        read_be(r, 4); /* Acknowledgment bitset and checksum. */
        if (!done(r) || !*text || now < c->next_chat) break;
        if (!normalize_chat(text)) break;
        char line[800];
        snprintf(line, sizeof(line), "<%s> %s", c->name, text);
        c->next_chat = now + 750;
        record_dashboard_chat(c->name, text);
        message(NULL, line, false);
        break;
    }
    case SB_TELEPORT_ACK: {
        uint32_t value = read_var(r);
        if (done(r) && value == c->pending_teleport) c->pending_teleport = 0;
        break;
    }
    case SB_KEEPALIVE: {
        uint64_t value = read_be(r, 8);
        if (done(r) && c->pending_ping && value == c->pending_ping) {
            uint64_t ping = now - c->pending_ping;
            bool changed = !c->ping_sampled || c->anticheat.ping_ms != ping;
            c->anticheat.ping_ms = ping;
            c->ping_sampled = true;
            c->pending_ping = 0;
            if (changed) tab_update_latency(c);
        }
        break;
    }
    case SB_CHUNK_BATCH_RECEIVED: {
        float requested = read_float(r);
        if (survival_mode && done(r) && isfinite(requested) && requested > 0 &&
            c->survival.chunk_batches) --c->survival.chunk_batches;
        break;
    }
    case SB_TICK_END:
        if (survival_mode || !done(r) || c->pending_teleport) break;
        if (c->y > ARENA_FLOOR + 0.04 &&
            !validate_airtime(c, c->x, c->y, c->z, now < c->knockback_until, now)) break;
        if (c == training.opponent && training.copy.mode == COPY_RECORDING)
            remember_copy_frame(now);
        break;
    case SB_MOVE:
    case SB_MOVE_LOOK:
    case SB_LOOK:
    case SB_GROUND:
        move_player(c, id, r, now);
        if (playing(c)) check_pending_attack(c, now);
        break;
    case SB_PLAYER_ACTION: {
        uint32_t entity = read_var(r);
        uint32_t action = read_var(r);
        read_var(r); /* Jump boost */
        if (done(r) && entity == c->id && (action == 1 || action == 2))
            update_stance(c, c->sneaking, action == 1);
        break;
    }
    case SB_PLAYER_INPUT: {
        uint8_t flags = (uint8_t)read_be(r, 1);
        if (done(r)) update_stance(c, (flags & 32) != 0, c->sprinting);
        break;
    }
    case SB_INTERACT: {
        uint32_t target = read_var(r);
        uint32_t action = read_var(r);
        if (action > 2) break;
        if (action == 2) { read_float(r); read_float(r); read_float(r); }
        uint32_t hand = action == 1 ? 0 : read_var(r);
        read_be(r, 1);
        if (!done(r)) break;
        if (action == 1) {
            if (survival_mode) attack_survival_mob(c, target, now);
            else validate_player_attack(c, target, now);
        } else if (survival_mode && hand == 0) open_survival_trade(c, target, now);
        break;
    }
    case SB_SWING: {
        uint32_t hand = read_var(r);
        if (!done(r) || hand > 1) break;
        if (c == training.opponent && training.copy.mode == COPY_RECORDING)
            training.copy.actions |= hand ? COPY_SWING_OFF : COPY_SWING_MAIN;
        animate(c, hand ? 3 : 0, c);
        break;
    }
    case SB_HELD_SLOT: {
        unsigned slot = (unsigned)read_be(r, 2);
        if (!done(r) || slot > 8) break;
        if (survival_mode) {
            if (c->slot != slot) survival_stop_eating(c);
            c->slot = slot;
        } else select_weapon(c, slot, now);
        equipment(NULL, c);
        break;
    }
    case SB_SELECT_TRADE: {
        unsigned offer = read_var(r);
        if (survival_mode && done(r)) select_survival_trade(c, offer, now);
        break;
    }
    case SB_CONTAINER_CLICK:
        if (survival_mode) survival_click(c, r, now);
        else inventory(c);
        break;
    case SB_CLOSE_WINDOW:
        if (survival_mode) {
            unsigned window = read_var(r);
            if (done(r)) {
                if (window == (c->survival.merchant_id ? 2u : 1u))
                    close_survival_menu(c, false);
                else if (window == 0 && !survival_menu_size(c))
                    close_personal_crafting(c, now);
            }
        }
        break;
    case SB_DIG:
    case SB_USE_ON:
        block_action(c, id, r, now);
        break;
    case SB_USE_ITEM: {
        uint32_t hand = read_var(r);
        uint32_t sequence = read_var(r);
        read_be(r, 8); /* Yaw and pitch. */
        if (!done(r) || hand > 1) break;
        if (survival_mode) {
            if (hand == 0) survival_use_held(c, now);
        } else if (hand == 1) shield_use(c, true, now);
        else eat_apple(c, true, now);
        Packet p = {.data = {CB_BLOCK_ACK}, .len = 1};
        var(&p, sequence);
        send_packet(c, &p);
        break;
    }
    case SB_COMMAND: {
        char command[400], text[80];
        if (!read_string(r, command, sizeof(command)) || !done(r)) break;
        if (!strncmp(command, "admin ", 6)) {
            message(c, dashboard_command(c, command + 6, now), false);
            break;
        }
        if (!strcmp(command, "anticheat")) {
            anticheat_command(c, "");
            break;
        }
        if (!strncmp(command, "anticheat ", 10)) {
            anticheat_command(c, command + 10);
            break;
        }
        if (survival_mode) {
            if (!strcmp(command, "locateend")) {
                snprintf(text, sizeof(text), "End portal chamber: %d, %d, %d (Overworld).",
                         END_VAULT_X, end_vault_floor() + 1, END_VAULT_Z);
                message(c, text, false);
                break;
            }
            if (!strcmp(command, "locatefortress") || !strcmp(command, "locatebastion") ||
                !strcmp(command, "locateendcity")) {
                locate_survival_structure(c, !strcmp(command, "locatefortress") ? NETHER_FORTRESS :
                    !strcmp(command, "locatebastion") ? NETHER_BASTION : END_CITY);
                break;
            }
            if (c->dimension) {
                if (!strcmp(command, "spawn") || !strcmp(command, "home"))
                    survival_change_dimension(c, DIM_OVERWORLD, false, now);
                else if (!strcmp(command, "sethome")) message(c, "Homes are saved in the Overworld.", false);
                break;
            }
            if (!strcmp(command, "sethome")) {
                if (!c->pending_teleport && c->grounded &&
                    survival_body_clear(c->x, c->y, c->z, false) &&
                    survival_solid(survival_block((int)floor(c->x), (int)floor(c->y - 0.1), (int)floor(c->z)))) {
                    set_survival_home(c);
                    message(c, "Home saved. Use /home to return.", false);
                } else message(c, "Stand on solid ground to save your home.", false);
            } else if (!strcmp(command, "spawn") || !strcmp(command, "home")) {
                bool home = !strcmp(command, "home");
                if (home && (!c->survival.has_home ||
                    !survival_body_clear(c->survival.home_x, c->survival.home_y, c->survival.home_z, false) ||
                    !survival_solid(survival_block((int)floor(c->survival.home_x),
                        (int)floor(c->survival.home_y - 0.1), (int)floor(c->survival.home_z))))) {
                    message(c, "Your home is missing or blocked. Use /sethome at a safe spot.", false);
                    break;
                }
                close_survival_menu(c, true);
                survival_stop_eating(c);
                if (home) move_to_survival_home(c);
                else survival_spawn(c);
                teleport(c, now);
                c->moved = true;
                send_chunks(c);
            }
            break;
        }
        if (!strcmp(command, "lvl") || !strncmp(command, "lvl ", 4)) {
            level_command(c, command + 3);
            break;
        }
        if (!strcmp(command, "copy")) {
            copy_command(c, now);
            break;
        }
        if (!strcmp(command, "armor")) {
            if (c != training.opponent && now >= c->protected_until) {
                message(c, "Change armor during spawn protection or solo practice.", false);
                break;
            }
            c->armored = !c->armored;
            if (c == training.opponent) {
                training.player.armored = c->armored;
                reset_player(c, now);
                reset_player(&training.player, now);
            } else {
                inventory(c);
                equipment(NULL, c);
            }
            message(c, c->armored ? "Full iron armor equipped." : "Armor removed.", false);
            break;
        }
        if (strcmp(command, "score")) break;
        if (c == training.opponent) {
            snprintf(text, sizeof(text), "Practice: you %u/%d, %s %u/%d.", c->kills,
                     KILLS_TO_WIN, training.player.name, training.player.kills, KILLS_TO_WIN);
        } else {
            snprintf(text, sizeof(text), "Your score: %u/%d. Players: %u/%d.",
                     c->kills, KILLS_TO_WIN, live_players, MAX_PLAYERS);
        }
        message(c, text, false);
        break;
    }
    default:
        break;
    }
}

static bool valid_name(const char *name)
{
    if (!*name) return false;
    for (size_t i = 0; name[i]; ++i) {
        char ch = name[i];
        if ((ch < 'a' || ch > 'z') && (ch < 'A' || ch > 'Z') &&
            (ch < '0' || ch > '9') && ch != '_') return false;
    }
    return true;
}

static void handle_status(Client *c, uint32_t id, Reader *r)
{
    Packet p = {0};
    if (id == 0 && done(r) && !c->status_sent) {
        char json[256];
        snprintf(json, sizeof(json),
            "{\"version\":{\"name\":\"" VERSION "\",\"protocol\":%d},"
            "\"players\":{\"max\":%d,\"online\":%u},"
            "\"description\":{\"text\":\"%s\"},"
            "\"enforcesSecureChat\":false}", PROTOCOL, MAX_PLAYERS, live_players,
            survival_mode ? "C Survival | Explore, craft and build" : "C Arena | Iron sword PvP");
        u8(&p, 0);
        string(&p, json);
        send_packet(c, &p);
        c->status_sent = true;
    } else if (id == 1 && c->status_sent && r->len - r->pos == 8) {
        u8(&p, 1);
        be(&p, read_be(r, 8), 8);
        send_packet(c, &p);
        c->drain = true;
    } else c->closed = true;
}

static void login_start(Client *c, Reader *r)
{
    if (!read_string(r, c->name, sizeof(c->name)) || !valid_name(c->name) ||
        r->len - r->pos != 16) {
        disconnect_client(c, "Invalid player profile.");
        return;
    }
    const char *allowed = getenv("MC_WHITELIST");
    if (allowed && *allowed) {
        size_t name_length = strlen(c->name);
        bool listed = false;
        while (*allowed) {
            allowed += strspn(allowed, " ,\t");
            size_t len = strcspn(allowed, " ,\t");
            if (len == name_length && !strncasecmp(allowed, c->name, len)) { listed = true; break; }
            allowed += len;
        }
        if (!listed) {
            disconnect_client(c, "This server is for invited players.");
            return;
        }
    }
    unsigned reserved = 0;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *other = &clients[i];
        if (other == c || other->fd < 0 || other->closed || other->drain ||
            other->state < LOGIN_ACK) continue;
        ++reserved;
        if (!strcasecmp(other->name, c->name)) {
            disconnect_client(c, "That player name is already in use.");
            return;
        }
    }

    if (reserved >= MAX_PLAYERS) {
        disconnect_client(c, "The arena is full.");
        return;
    }
    /* A session UUID controlled by this server, independent of client input. */
    assign_uuid(c);

    Packet p = {.data = {2}, .len = 1};
    bytes(&p, c->uuid, sizeof(c->uuid));
    string(&p, c->name);
    var(&p, 0);
    send_packet(c, &p);
    c->state = LOGIN_ACK;
}

static void handle_packet(Client *c, const uint8_t *data, size_t len, uint64_t now)
{
    Reader r = {.data = data, .len = len};
    uint32_t id = read_var(&r);
    if (r.bad) {
        c->closed = true;
        return;
    }
    switch (c->state) {
    case HANDSHAKE: {
        uint32_t protocol = read_var(&r);
        char host[256];
        read_string(&r, host, sizeof(host));
        read_be(&r, 2);
        uint32_t intention = read_var(&r);
        if (id != 0 || !done(&r) || (intention != 1 && intention != 2)) {
            c->closed = true;
        } else if (intention == 1) {
            c->state = STATUS;
        } else {
            c->state = LOGIN;
            if (protocol != PROTOCOL) disconnect_client(c, "Use Minecraft Java " VERSION ".");
        }
        break;
    }
    case STATUS:
        handle_status(c, id, &r);
        break;
    case LOGIN:
        if (id == 0) login_start(c, &r);
        else c->closed = true;
        break;
    case LOGIN_ACK:
        if (id == 3 && done(&r)) {
            Packet p = {.data = {0x0e, 1}, .len = 2};
            string(&p, "minecraft");
            string(&p, "core");
            string(&p, VERSION);
            send_packet(c, &p);
            c->state = KNOWN_PACKS;
        } else c->closed = true;
        break;
    case KNOWN_PACKS:
        if (id == 7) known_packs(c, &r);
        else if (id != 0 && id != 2) c->closed = true;
        break;
    case CONFIG_ACK:
        if (id == 3 && done(&r)) join_world(c, now);
        else if (id != 0 && id != 2) c->closed = true;
        break;
    case PLAY:
        if (!take_token(&c->anticheat.packets, now, 0.18, 256)) {
            fprintf(stderr, "[anticheat] %s: incoming packet flood\n", c->name);
            anticheat_disconnect(c, "Too many packets.", now);
            break;
        }
        handle_play(c, id, &r, now);
        break;
    }
}

/* The frame length itself is limited to three VarInt bytes by Minecraft. */
static void consume(Client *c, uint64_t now)
{
    size_t pos = 0;
    while (pos < c->input_len && !c->closed && !c->drain) {
        size_t available = c->input_len - pos;
        size_t size = 0, header = 0;
        uint8_t byte;
        do {
            if (header == available) goto partial;
            byte = c->input[pos + header];
            size |= (size_t)(byte & 127) << (7 * header++);
            if (header == 3 && (byte & 128)) {
                c->closed = true;
                return;
            }
        } while (byte & 128);
        if (!size || size > INPUT_LIMIT - header) {
            c->closed = true;
            return;
        }
        if (size > available - header) break;
        handle_packet(c, c->input + pos + header, size, now);
        pos += header + size;
    }
partial:
    if (pos) {
        c->input_len -= pos;
        memmove(c->input, c->input + pos, c->input_len);
    }
}

static void read_socket(Client *c, uint64_t now)
{
    ssize_t n = recv(c->fd, c->input + c->input_len, INPUT_LIMIT - c->input_len, 0);
    if (n > 0) {
        performance.received_bytes += (uint64_t)n;
        c->input_len += (size_t)n;
        consume(c, now);
    } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        c->closed = true;
    }
}

static void write_socket(Client *c)
{
    if (c->output_start == c->output_end) return;
    ssize_t n = send(c->fd, c->output + c->output_start,
                     c->output_end - c->output_start, MSG_NOSIGNAL);
    if (n > 0) {
        performance.sent_bytes += (uint64_t)n;
        c->output_start += (size_t)n;
        if (c->output_start == c->output_end) c->output_start = c->output_end = 0;
    } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        c->closed = true;
    }
}

static void close_client(Client *c, uint64_t now)
{
    c->closed = true;
    if (c->state == PLAY) {
        if (survival_mode) {
            active_dimension = c->dimension;
            clear_drop_visibility(c);
            clear_mob_visibility(c);
            save_survival_player(c);
        }
        --live_players;
        if (survival_mode) cancel_distant_chunk_work();
        remove_player(c);
        sidebar_online();
        if (training.opponent == c) stop_training();
        char text[96];
        snprintf(text, sizeof(text), "%s left the arena (%u/%d).", c->name, live_players, MAX_PLAYERS);
        message(NULL, text, false);
        puts(text);
        if (!survival_mode && live_players == 1) {
            for (size_t i = 0; i < MAX_CLIENTS; ++i) {
                if (!playing(&clients[i])) continue;
                reset_player(&clients[i], now);
                start_training(&clients[i], now);
                break;
            }
        }
    }
    close(c->fd);
    free(c->output);
    c->fd = -1;
}

static void tick(uint64_t now)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c)) continue;
        active_dimension = c->dimension;
        if (c->pending_teleport && now - c->anticheat.teleported_at >= 8000) {
            anticheat_disconnect(c, "Movement synchronization timed out.", now);
            continue;
        }
        remember_pose(c, now);
        check_pending_attack(c, now);
        if (!playing(c)) continue;
        if (survival_mode) survival_tick(c, now);
        else tick_consumables(c, now);
        if (c->moved) publish_move(c);
        if (now < c->next_ping) continue;
        if (c->pending_ping) {
            c->closed = true;
            continue;
        }
        c->pending_ping = now;
        c->next_ping = now + 15000;
        Packet p = {.data = {CB_KEEPALIVE}, .len = 1};
        be(&p, c->pending_ping, 8);
        send_packet(c, &p);
    }
    active_dimension = DIM_OVERWORLD;
    if (training.opponent) tick_consumables(&training.player, now);
    tick_training(now);
    if (training.opponent) remember_pose(&training.player, now);
    if (survival_mode) {
        tick_survival_drops(now);
        tick_survival_mobs(now);
        tick_survival_projectiles(now);
        tick_world_containers(now);
        tick_survival_crops(now);
        tick_survival_fluids(now);
        tick_survival_sleep(now);
        static size_t cursor;
        uint64_t deadline = monotonic_ns() + 12000000;
        unsigned budget = 6;
        for (size_t offset = 0; offset < MAX_CLIENTS && budget; ++offset) {
            size_t i = (cursor + offset) % MAX_CLIENTS;
            Client *c = &clients[i];
            if (!playing(c) || !c->survival.chunks_sent) continue;
            active_dimension = c->dimension;
            if (stream_survival_chunks(c, deadline, &budget) && monotonic_ns() >= deadline) {
                cursor = (i + 1) % MAX_CLIENTS;
                return;
            }
        }
        cursor = (cursor + 1) % MAX_CLIENTS;
    }
}

static bool nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void accept_client(int listener, uint64_t now)
{
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) return;
    size_t slot = 0;
    while (slot < MAX_CLIENTS && clients[slot].fd >= 0) ++slot;
    if (slot == MAX_CLIENTS || !nonblocking(fd)) {
        close(fd);
        return;
    }
    int yes = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    Client *c = &clients[slot];
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->id = ++next_entity_id;
    c->deadline = now + 15000;
}

static int run_server(int listener)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) clients[i].fd = -1;
    size_t chunk = 0;
    if (survival_mode) {
        world_started_at = milliseconds();
        prepare_chunk_order();
        if (!start_chunk_worker()) return 1;
    }
    else {
        for (int z = -VIEW_DISTANCE; z <= VIEW_DISTANCE; ++z)
            for (int x = -VIEW_DISTANCE; x <= VIEW_DISTANCE; ++x)
                chunk_packet(&chunks[chunk++], x, z);
    }
    for (size_t i = 0; i < ARRAY_COUNT(damage_types); ++i)
        if (!strcmp(damage_types[i], "player_attack")) damage_player_attack = (uint32_t)i;

    uint64_t next_tick = milliseconds();
    start_performance(next_tick);
    while (!shutdown_requested) {
        struct pollfd fds[MAX_CLIENTS + 3] = {{.fd = listener, .events = POLLIN}};
        fds[MAX_CLIENTS + 1] = (struct pollfd){.fd = dashboard_reply ? -1 : dashboard_read_fd, .events = POLLIN};
        fds[MAX_CLIENTS + 2] = (struct pollfd){.fd = dashboard_reply ? dashboard_write_fd : -1, .events = POLLOUT};
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *c = &clients[i];
            fds[i + 1].fd = c->fd;
            if (!c->drain) fds[i + 1].events = POLLIN;
            if (c->output_end > c->output_start) fds[i + 1].events |= POLLOUT;
        }
        uint64_t now = milliseconds();
        int timeout = now >= next_tick ? 0 : (int)(next_tick - now);
        if (poll(fds, ARRAY_COUNT(fds), timeout) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            if (survival_mode) stop_chunk_worker();
            return 1;
        }
        now = milliseconds();
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *c = &clients[i];
            short events = fds[i + 1].revents;
            if (c->fd < 0 || c->closed) continue;
            if (events & POLLIN) read_socket(c, now);
            if (!c->closed && (events & POLLOUT)) write_socket(c);
            if (events & (POLLERR | POLLHUP | POLLNVAL)) c->closed = true;
        }
        if (now >= next_tick) {
            uint64_t tick_started = monotonic_ns();
            tick(now);
            record_tick(monotonic_ns() - tick_started);
            next_tick += TICK_MS;
            if (next_tick <= now) next_tick = now + TICK_MS;
        }
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            Client *c = &clients[i];
            if (c->fd >= 0 && (c->closed || ((c->state != PLAY || c->drain) && now >= c->deadline) ||
                (c->drain && c->output_start == c->output_end))) close_client(c, now);
        }
        if (fds[0].revents & POLLIN) accept_client(listener, now);
        report_performance(milliseconds());
        short control_read = fds[MAX_CLIENTS + 1].revents;
        short control_write = fds[MAX_CLIENTS + 2].revents;
        if (control_read & POLLIN) read_dashboard_control(now);
        if (control_write & POLLOUT) write_dashboard_control();
        if ((control_read | control_write) & (POLLHUP | POLLERR | POLLNVAL))
            close_dashboard_control();
    }
    for (size_t i = 0; i < MAX_CLIENTS; ++i)
        if (clients[i].fd >= 0) close_client(&clients[i], milliseconds());
    if (survival_mode) stop_chunk_worker();
    return 0;
}

int main(int argc, char **argv)
{
    int arg = 1;
    survival_mode = argc > arg && !strcmp(argv[arg], "--survival");
    if (survival_mode) ++arg;
    const char *address = "127.0.0.1", *port_text = "25565";
    unsigned positional = 0;
    bool valid = true, view_set = false;
    while (arg < argc && valid) {
        const char *value = argv[arg++];
        if (survival_mode && !strcmp(value, "--view-distance")) {
            if (arg == argc || view_set) { valid = false; break; }
            char *view_end;
            value = argv[arg++];
            long distance = strtol(value, &view_end, 10);
            valid = *value && !*view_end && distance >= 2 && distance <= MAX_VIEW_DISTANCE;
            if (valid) survival_view_distance = (int)distance;
            view_set = true;
        } else if (positional == 0) {
            address = value;
            ++positional;
        } else if (positional == 1) {
            port_text = value;
            ++positional;
        } else if (positional == 2 && survival_mode) {
            world_path = value;
            ++positional;
        } else valid = false;
    }
    char *end = NULL;
    long port = strtol(port_text, &end, 10);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (!valid || !*world_path || strlen(world_path) > 990 || !*port_text || *end || port < 1 || port > 65535 ||
        inet_pton(AF_INET, address, &addr.sin_addr) != 1) {
        fprintf(stderr, "Usage: %s [IPv4 address] [port]\n       %s --survival [--view-distance 2..32] [IPv4 address] [port] [world file]\n",
                argv[0], argv[0]);
        return 1;
    }

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 1;
    }
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listener, MAX_CLIENTS) < 0 || !nonblocking(listener)) {
        perror("listen");
        close(listener);
        return 1;
    }
    if (survival_mode && !open_survival_world()) {
        fprintf(stderr, "Cannot open survival world %s (invalid, locked, or inaccessible).\n", world_path);
        if (world_journal) fclose(world_journal);
        close(listener);
        return 1;
    }
    if (survival_mode) {
        struct sigaction handler = {.sa_handler = request_shutdown};
        sigemptyset(&handler.sa_mask);
        sigaction(SIGINT, &handler, NULL);
        sigaction(SIGTERM, &handler, NULL);
    }

    const char *dashboard_in = getenv("MC_CONTROL_IN"), *dashboard_out = getenv("MC_CONTROL_OUT");
    if (dashboard_in && dashboard_out) {
        char *read_end, *write_end;
        long input = strtol(dashboard_in, &read_end, 10);
        long output = strtol(dashboard_out, &write_end, 10);
        if (!*read_end && !*write_end && input >= 3 && input <= INT32_MAX &&
            output >= 3 && output <= INT32_MAX && input != output &&
            nonblocking((int)input) && nonblocking((int)output)) {
            dashboard_read_fd = (int)input;
            dashboard_write_fd = (int)output;
            dashboard_managed = true;
            signal(SIGPIPE, SIG_IGN);
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("Minecraft Java %s %s | %s:%ld\n", VERSION, survival_mode ? "Survival" : "PvP", address, port);
    if (survival_mode) printf("View distance: %d chunks\n", survival_view_distance);
    int result = run_server(listener);
    close_dashboard_control();
    if (world_journal) fclose(world_journal);
    close(listener);
    return result;
}
