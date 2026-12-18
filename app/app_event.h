#ifndef APP_EVENT_H
#define APP_EVENT_H

#include <stdbool.h>
#include <stdint.h>

#include "key_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*app_key_handler_t)(uint8_t key_id, key_event_t event);

bool app_event_init(app_key_handler_t handler);
bool app_event_start(void);
void app_event_post_key(uint8_t key_id, key_event_t event);

#ifdef __cplusplus
}
#endif

#endif /* APP_EVENT_H */
