/* statebus.c — dynamic topic subscription registry. */

#include "statebus.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int id;
    uint32_t topics;
    StateBusCallback cb;
    void *ud;
} Subscriber;

struct StateBus {
    Subscriber *subs;
    int count;
    int cap;
    int next_id;
};

StateBus *statebus_new(void) {
    StateBus *bus = calloc(1, sizeof(*bus));
    if (!bus) return NULL;
    bus->next_id = 1;
    return bus;
}

void statebus_destroy(StateBus *bus) {
    if (!bus) return;
    free(bus->subs);
    free(bus);
}

int statebus_subscribe(StateBus *bus, uint32_t topics, StateBusCallback cb,
                       void *ud) {
    if (!bus || !cb || (topics & STATEBUS_TOPIC_ALL) == 0) return 0;
    if (bus->count >= bus->cap) {
        int nc = bus->cap ? bus->cap * 2 : 8;
        Subscriber *ns = realloc(bus->subs, (size_t)nc * sizeof(*ns));
        if (!ns) return 0;
        bus->subs = ns;
        bus->cap = nc;
    }
    int id = bus->next_id++;
    if (id <= 0) id = bus->next_id = 1;
    Subscriber *s = &bus->subs[bus->count++];
    s->id = id;
    s->topics = topics & STATEBUS_TOPIC_ALL;
    s->cb = cb;
    s->ud = ud;
    return id;
}

void statebus_unsubscribe(StateBus *bus, int id) {
    if (!bus || id <= 0) return;
    for (int i = 0; i < bus->count; i++) {
        if (bus->subs[i].id != id) continue;
        if (i + 1 < bus->count)
            memmove(&bus->subs[i], &bus->subs[i + 1],
                    (size_t)(bus->count - i - 1) * sizeof(*bus->subs));
        bus->count--;
        return;
    }
}

void statebus_publish(StateBus *bus, uint32_t topics) {
    if (!bus || !bus->count) return;
    topics &= STATEBUS_TOPIC_ALL;
    if (!topics) return;
    /* Snapshot the subscriber list so a callback that unsubscribes (or
     * subscribes) during delivery cannot invalidate the iteration. */
    int n = bus->count;
    Subscriber stack_snap[16];
    Subscriber *snap = (n <= 16) ? stack_snap : malloc((size_t)n * sizeof(*snap));
    if (!snap) {
        /* Fall back to in-place iteration; callbacks in this project never
         * mutate the bus while being called. */
        for (int i = 0; i < bus->count; i++) {
            Subscriber *s = &bus->subs[i];
            uint32_t hit = s->topics & topics;
            if (hit) s->cb(s->ud, hit);
        }
        return;
    }
    memcpy(snap, bus->subs, (size_t)n * sizeof(*snap));
    for (int i = 0; i < n; i++) {
        uint32_t hit = snap[i].topics & topics;
        if (!hit) continue;
        bool alive = false;
        for (int j = 0; j < bus->count; j++) {
            if (bus->subs[j].id == snap[i].id) { alive = true; break; }
        }
        if (alive) snap[i].cb(snap[i].ud, hit);
    }
    if (snap != stack_snap) free(snap);
}

int statebus_subscriber_count(const StateBus *bus) {
    return bus ? bus->count : 0;
}

uint32_t statebus_topic_bit(const char *name) {
    if (!name) return 0;
    if (strcmp(name, "monitors") == 0) return STATEBUS_TOPIC_MONITORS;
    if (strcmp(name, "clients") == 0) return STATEBUS_TOPIC_CLIENTS;
    if (strcmp(name, "keyboard") == 0) return STATEBUS_TOPIC_KEYBOARD;
    if (strcmp(name, "tray") == 0) return STATEBUS_TOPIC_TRAY;
    if (strcmp(name, "notify") == 0) return STATEBUS_TOPIC_NOTIFY;
    if (strcmp(name, "theme") == 0) return STATEBUS_TOPIC_THEME;
    if (strcmp(name, "config") == 0) return STATEBUS_TOPIC_CONFIG;
    return 0;
}
