#ifndef PVP_DASHBOARD_CONTROL_H
#define PVP_DASHBOARD_CONTROL_H

static struct {
    char author[20], text[769];
    time_t at;
} dashboard_chat[48];
static uint64_t dashboard_chat_total;

static void record_dashboard_chat(const char *author, const char *text)
{
    if (!dashboard_managed) return;
    size_t index = dashboard_chat_total++ % ARRAY_COUNT(dashboard_chat);
    snprintf(dashboard_chat[index].author, sizeof(dashboard_chat[index].author), "%s", author);
    snprintf(dashboard_chat[index].text, sizeof(dashboard_chat[index].text), "%s", text);
    dashboard_chat[index].at = time(NULL);
}

static void json_text(FILE *out, const char *text)
{
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p == '"' || *p == '\\') fputc('\\', out);
        if (*p < 32) fprintf(out, "\\u%04x", (unsigned)*p);
        else fputc(*p, out);
    }
    fputc('"', out);
}

static Client *dashboard_player(const char *target)
{
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c)) continue;
        char session[16];
        snprintf(session, sizeof(session), "#%u", c->id);
        if (!strcasecmp(c->name, target) || !strcmp(target, session)) return c;
    }
    return NULL;
}

/* actor is NULL for the authenticated web console. */
static const char *dashboard_command(Client *actor, char *command, uint64_t now)
{
    if (actor && !actor->web_operator) return "Сначала нужны права администратора.";
    if (!normalize_chat(command)) return "Некорректный текст команды.";
    char *word = strchr(command, ' ');
    if (word) {
        *word++ = 0;
        word += strspn(word, " ");
    } else word = command + strlen(command);
    if (!strcmp(command, "help")) return actor ? "Команды: kick <ник>, say <текст>, anticheat on/off." :
        "Команды: list, say <текст>, kick <ник>, op <ник>, deop <ник>, anticheat on/off, help.";
    if (!actor && !strcmp(command, "list")) {
        static char list[256];
        size_t used = (size_t)snprintf(list, sizeof(list), "Онлайн %u/%u", live_players, MAX_PLAYERS);
        bool first = true;
        for (size_t i = 0; i < MAX_CLIENTS; ++i) {
            if (!playing(&clients[i])) continue;
            used += (size_t)snprintf(list + used, sizeof(list) - used, "%s%s",
                                     first ? ": " : ", ", clients[i].name);
            first = false;
        }
        return list;
    }
    if (!strcmp(command, "say") && *word) {
        char line[810];
        snprintf(line, sizeof(line), "[Server] %s", word);
        message(NULL, line, false);
        record_dashboard_chat("Server", word);
        return "Сообщение отправлено в игру.";
    }
    if (!strcmp(command, "anticheat") && (!strcmp(word, "on") || !strcmp(word, "off"))) {
        set_anticheat(!strcmp(word, "on"));
        return anticheat_enabled ? "Античит включён." : "Античит выключен.";
    }
    bool kick = !strcmp(command, "kick");
    bool grant = !actor && !strcmp(command, "op");
    bool revoke = !actor && !strcmp(command, "deop");
    if (kick || grant || revoke) {
        Client *target = dashboard_player(word);
        if (!target) return "Игрок с таким ником или ID сессии не в сети.";
        if (kick) {
            disconnect_client(target, "Disconnected by a server administrator.");
            target->deadline = now + 3000;
            return "Игрок отключён.";
        }
        target->web_operator = grant;
        send_commands(target);
        message(target, grant ? "Admin granted for this session. Use /admin help." :
                                "Your admin rights were revoked.", false);
        return grant ? "Права выданы до выхода игрока." : "Права сняты.";
    }
    return "Неизвестная команда. Введи help.";
}

static void dashboard_state(FILE *out, uint64_t now, bool private)
{
    fprintf(out, "{\"version\":\"%s\",\"mode\":\"%s\",\"online\":%u,\"slots\":%u,"
                 "\"viewDistance\":%u,\"anticheat\":%s,\"uptime\":%" PRIu64 ",\"sample\":%" PRIu64,
            VERSION, survival_mode ? "Survival" : "PvP", live_players, MAX_PLAYERS,
            survival_mode ? (unsigned)survival_view_distance : VIEW_DISTANCE,
            anticheat_enabled ? "true" : "false", (now - performance.started_at) / 1000,
            performance.sample_at);
    fputs(",\"metrics\":", out);
    if (performance.sampled) {
        fprintf(out, "{\"tps\":%.2f,\"avgMs\":%.2f,\"maxMs\":%.2f,\"cpu\":%.2f,"
                     "\"rssMiB\":%.2f,\"peakMiB\":%.2f,\"rx\":%.2f,\"tx\":%.2f}",
                performance.tps, performance.average_ms, performance.maximum_ms, performance.cpu_percent,
                performance.rss_kib / 1024.0, performance.peak_rss_kib / 1024.0,
                performance.inbound_kib, performance.outbound_kib);
    } else fputs("null", out);
    fputs(",\"players\":[", out);
    bool comma = false;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        if (!playing(c)) continue;
        if (comma) fputc(',', out);
        fputs("{\"name\":", out);
        json_text(out, c->name);
        fputs(",\"ping\":", out);
        if (c->ping_sampled) fprintf(out, "%" PRIu64, c->anticheat.ping_ms);
        else fputs("null", out);
        if (private)
            fprintf(out, ",\"id\":%u,\"op\":%s,\"health\":%.1f,\"food\":%u,\"kills\":%u,"
                         "\"x\":%.0f,\"y\":%.0f,\"z\":%.0f,\"onlineFor\":%" PRIu64,
                    c->id, c->web_operator ? "true" : "false", c->health,
                    survival_mode ? c->survival.food : 20, c->kills, floor(c->x), floor(c->y), floor(c->z),
                    (now - c->joined_at) / 1000);
        fputc('}', out);
        comma = true;
    }
    fputc(']', out);
    if (private) {
        fputs(",\"chat\":[", out);
        uint64_t count = dashboard_chat_total < ARRAY_COUNT(dashboard_chat) ?
                         dashboard_chat_total : ARRAY_COUNT(dashboard_chat);
        for (uint64_t i = 0; i < count; ++i) {
            size_t index = (dashboard_chat_total - count + i) % ARRAY_COUNT(dashboard_chat);
            if (i) fputc(',', out);
            fprintf(out, "{\"at\":%lld,\"author\":", (long long)dashboard_chat[index].at);
            json_text(out, dashboard_chat[index].author);
            fputs(",\"text\":", out);
            json_text(out, dashboard_chat[index].text);
            fputc('}', out);
        }
        fputc(']', out);
    }
    fputs("}", out);
}

static char *dashboard_reply;
static size_t dashboard_reply_size, dashboard_reply_sent;
static char dashboard_request[1024];
static size_t dashboard_request_size;

static void close_dashboard_control(void)
{
    if (dashboard_read_fd >= 0) close(dashboard_read_fd);
    if (dashboard_write_fd >= 0) close(dashboard_write_fd);
    dashboard_read_fd = dashboard_write_fd = -1;
    free(dashboard_reply);
    dashboard_reply = NULL;
}

static void read_dashboard_control(uint64_t now)
{
    ssize_t n = read(dashboard_read_fd, dashboard_request + dashboard_request_size,
                     sizeof(dashboard_request) - dashboard_request_size - 1);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (n <= 0) { close_dashboard_control(); return; }
    dashboard_request_size += (size_t)n;
    char *newline = memchr(dashboard_request, '\n', dashboard_request_size);
    if (!newline) {
        if (dashboard_request_size == sizeof(dashboard_request) - 1) close_dashboard_control();
        return;
    }
    if ((size_t)(newline - dashboard_request) + 1 != dashboard_request_size) {
        close_dashboard_control();
        return;
    }
    *newline = 0;
    dashboard_request_size = 0;
    FILE *out = open_memstream(&dashboard_reply, &dashboard_reply_size);
    if (!out) { close_dashboard_control(); return; }
    if (!strcmp(dashboard_request, "public")) dashboard_state(out, now, false);
    else if (!strcmp(dashboard_request, "private")) dashboard_state(out, now, true);
    else if (!strncmp(dashboard_request, "command ", 8)) {
        const char *result = dashboard_command(NULL, dashboard_request + 8, now);
        fputs("{\"result\":", out);
        json_text(out, result);
        fputc('}', out);
    } else fputs("{\"error\":\"Unknown request\"}", out);
    fputc('\n', out);
    if (fclose(out) != 0) close_dashboard_control();
}

static void write_dashboard_control(void)
{
    ssize_t n = write(dashboard_write_fd, dashboard_reply + dashboard_reply_sent,
                      dashboard_reply_size - dashboard_reply_sent);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (n <= 0) { close_dashboard_control(); return; }
    dashboard_reply_sent += (size_t)n;
    if (dashboard_reply_sent == dashboard_reply_size) {
        free(dashboard_reply);
        dashboard_reply = NULL;
        dashboard_reply_size = dashboard_reply_sent = 0;
    }
}
#endif
