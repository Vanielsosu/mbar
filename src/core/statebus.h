/* statebus.h — topic-based publish/subscribe for runtime state changes.
 *
 * Widgets declare which state topics they care about (WidgetOps.topics) and
 * the bar subscribes once to the topics used on it.  Publishing a topic only
 * invalidates the widgets subscribed to that topic instead of forcing a full
 * bar repaint on every monitor/client/keyboard/tray/notification update. */
#ifndef MP_STATEBUS_H
#define MP_STATEBUS_H

#include <stdint.h>

enum {
    STATEBUS_TOPIC_MONITORS = 1u << 0,
    STATEBUS_TOPIC_CLIENTS  = 1u << 1,
    STATEBUS_TOPIC_KEYBOARD = 1u << 2,
    STATEBUS_TOPIC_TRAY     = 1u << 3,
    STATEBUS_TOPIC_NOTIFY   = 1u << 4,
    STATEBUS_TOPIC_THEME    = 1u << 5,
    STATEBUS_TOPIC_CONFIG   = 1u << 6,
    STATEBUS_TOPIC_ALL      = (1u << 7) - 1u
};

typedef struct StateBus StateBus;
typedef void (*StateBusCallback)(void *ud, uint32_t topics);

/* Create an empty bus (never NULL unless out of memory). */
StateBus *statebus_new(void);
void statebus_destroy(StateBus *bus);

/* Subscribe to a non-zero topic mask. Returns a positive subscription id, or
 * 0 on allocation failure / invalid mask. */
int statebus_subscribe(StateBus *bus, uint32_t topics, StateBusCallback cb,
                       void *ud);
/* Remove one subscription; ignores unknown ids. */
void statebus_unsubscribe(StateBus *bus, int id);
/* Deliver `topics & subscription.topics` to every matching subscriber. */
void statebus_publish(StateBus *bus, uint32_t topics);
/* Number of active subscriptions (test/diagnostic helper). */
int statebus_subscriber_count(const StateBus *bus);

/* Map a topic name ("monitors", "clients", "keyboard", "tray", "notify",
 * "theme", "config") to its STATEBUS_TOPIC_* bit; 0 for custom names. */
uint32_t statebus_topic_bit(const char *name);

#endif
