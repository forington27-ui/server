#ifndef PVP_SURVIVAL_STREAM_H
#define PVP_SURVIVAL_STREAM_H

#define CHUNK_CACHE_SLOTS 40
#define CHUNK_QUEUE_LIMIT 12
#define CHUNK_PREFETCH_PER_PLAYER 8

enum WorkState { WORK_FREE, WORK_QUEUED, WORK_RUNNING, WORK_READY };

typedef struct {
    enum WorkState state;
    bool stale;
    int x, z;
    unsigned dimension;
    uint32_t owner;
    uint64_t order;
    size_t lighting_offset;
    Packet packet;
} ChunkWork;

static ChunkWork chunk_work[CHUNK_CACHE_SLOTS];
static pthread_mutex_t chunk_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t chunk_available = PTHREAD_COND_INITIALIZER;
static pthread_t chunk_worker_thread;
static uint64_t chunk_order_serial;
static unsigned chunk_in_flight;
static bool chunk_worker_stopping;

static bool refresh_lighting_edits(void)
{
    pthread_mutex_lock(&world_edits_mutex);
    if (lighting_edit_revision == world_edit_revision) {
        pthread_mutex_unlock(&world_edits_mutex);
        return true;
    }
    if (lighting_edit_capacity != world_edit_capacity) {
        WorldEdit *updated = realloc(lighting_edits, world_edit_capacity * sizeof(*lighting_edits));
        if (!updated) {
            pthread_mutex_unlock(&world_edits_mutex);
            return false;
        }
        lighting_edits = updated;
        lighting_edit_capacity = world_edit_capacity;
    }
    memcpy(lighting_edits, world_edits, world_edit_capacity * sizeof(*lighting_edits));
    lighting_edit_revision = world_edit_revision;
    pthread_mutex_unlock(&world_edits_mutex);

    for (size_t i = 0; i < ARRAY_COUNT(terrain_cache); ++i) terrain_cache[i].valid = false;
    for (size_t i = 0; i < ARRAY_COUNT(lighting_cache); ++i) lighting_cache[i].valid = false;
    return true;
}

static ChunkWork *next_chunk_work(void)
{
    ChunkWork *next = NULL;
    for (size_t i = 0; i < ARRAY_COUNT(chunk_work); ++i) {
        ChunkWork *work = &chunk_work[i];
        if (work->state == WORK_QUEUED && (!next || work->order < next->order)) next = work;
    }
    return next;
}

static void *chunk_worker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&chunk_mutex);
    while (!chunk_worker_stopping) {
        ChunkWork *work = next_chunk_work();
        if (!work) {
            pthread_cond_wait(&chunk_available, &chunk_mutex);
            continue;
        }
        work->state = WORK_RUNNING;
        pthread_mutex_unlock(&chunk_mutex);

        bool built = refresh_lighting_edits();
        if (built) {
            active_dimension = work->dimension;
            work->packet.len = 0;
            work->lighting_offset = chunk_packet(&work->packet, work->x, work->z);
        }

        pthread_mutex_lock(&chunk_mutex);
        --chunk_in_flight;
        work->state = built && !work->stale ? WORK_READY : WORK_FREE;
    }
    pthread_mutex_unlock(&chunk_mutex);
    return NULL;
}

static bool start_chunk_worker(void)
{
    int error = pthread_create(&chunk_worker_thread, NULL, chunk_worker, NULL);
    if (!error) return true;
    fprintf(stderr, "Cannot start chunk worker: %s\n", strerror(error));
    return false;
}

static void stop_chunk_worker(void)
{
    pthread_mutex_lock(&chunk_mutex);
    chunk_worker_stopping = true;
    pthread_cond_signal(&chunk_available);
    pthread_mutex_unlock(&chunk_mutex);
    pthread_join(chunk_worker_thread, NULL);
    free(lighting_edits);
}

/* Only the game thread evicts ready slots. It consumes the packet before the next request. */
static const ChunkWork *request_chunk(const Client *c, int x, int z)
{
    pthread_mutex_lock(&chunk_mutex);
    ChunkWork *replace = NULL;
    unsigned owned = 0;
    for (size_t i = 0; i < ARRAY_COUNT(chunk_work); ++i) {
        ChunkWork *work = &chunk_work[i];
        if (work->owner == c->id && (work->state == WORK_QUEUED || work->state == WORK_RUNNING))
            ++owned;
        if (work->state != WORK_FREE && !work->stale && work->dimension == c->dimension && work->x == x && work->z == z) {
            bool ready = work->state == WORK_READY;
            if (ready) work->order = ++chunk_order_serial;
            pthread_mutex_unlock(&chunk_mutex);
            return ready ? work : NULL;
        }
        if (work->state == WORK_FREE ||
            (work->state == WORK_READY && (!replace ||
                (replace->state == WORK_READY && work->order < replace->order))))
            replace = work;
    }
    unsigned allowance = live_players > 1 ? CHUNK_QUEUE_LIMIT / live_players : CHUNK_PREFETCH_PER_PLAYER;
    if (replace && owned < allowance && chunk_in_flight < CHUNK_QUEUE_LIMIT) {
        replace->x = x;
        replace->dimension = c->dimension;
        replace->z = z;
        replace->owner = c->id;
        replace->order = ++chunk_order_serial;
        replace->stale = false;
        replace->state = WORK_QUEUED;
        ++chunk_in_flight;
        pthread_cond_signal(&chunk_available);
    }
    pthread_mutex_unlock(&chunk_mutex);
    return NULL;
}

static void invalidate_chunk_work(int min_x, int max_x, int min_z, int max_z)
{
    pthread_mutex_lock(&chunk_mutex);
    for (size_t i = 0; i < ARRAY_COUNT(chunk_work); ++i) {
        ChunkWork *work = &chunk_work[i];
        if (work->state == WORK_FREE || work->dimension != active_dimension || work->x < min_x || work->x > max_x ||
            work->z < min_z || work->z > max_z) continue;
        if (work->state == WORK_RUNNING) {
            work->stale = true;
        } else {
            if (work->state == WORK_QUEUED) --chunk_in_flight;
            work->state = WORK_FREE;
        }
    }
    pthread_mutex_unlock(&chunk_mutex);
}

static void cancel_distant_chunk_work(void)
{
    pthread_mutex_lock(&chunk_mutex);
    for (size_t i = 0; i < ARRAY_COUNT(chunk_work); ++i) {
        ChunkWork *work = &chunk_work[i];
        if (work->state != WORK_QUEUED) continue;
        bool wanted = false;
        for (size_t j = 0; j < MAX_CLIENTS; ++j) {
            const Client *c = &clients[j];
            if (playing(c) && c->dimension == work->dimension && c->survival.chunks_sent &&
                abs(c->survival.chunk_x - work->x) <= survival_view_distance &&
                abs(c->survival.chunk_z - work->z) <= survival_view_distance) {
                wanted = true;
                break;
            }
        }
        if (!wanted) {
            work->state = WORK_FREE;
            --chunk_in_flight;
        }
    }
    pthread_mutex_unlock(&chunk_mutex);
}

#endif
