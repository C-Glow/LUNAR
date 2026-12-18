/**
 * @file app_event.c
 * @brief 按键事件异步派发：扫描任务只投递消息，业务回调在独立任务执行
 */

#include "app_event.h"

#include "FreeRTOS.h"
#include "app_config.h"
#include "cmsis_os2.h"

typedef struct {
    uint8_t key_id;
    key_event_t event;
} app_key_msg_t;

static osMessageQueueId_t s_event_queue;
static StaticQueue_t s_queue_cb;
static uint8_t s_queue_buf[APP_EVENT_QUEUE_LEN * sizeof(app_key_msg_t)];
static StaticTask_t s_task_tcb;
static StackType_t s_task_stack[TASK_APP_EVENT_STACK / sizeof(StackType_t)];
static app_key_handler_t s_handler;

static void app_event_task(void* arg) {
    (void)arg;
    app_key_msg_t msg;
    for (;;) {
        if (osMessageQueueGet(s_event_queue, &msg, NULL, osWaitForever) == osOK) {
            if (s_handler) {
                s_handler(msg.key_id, msg.event);
            }
        }
    }
}

bool app_event_init(app_key_handler_t handler) {
    s_handler = handler;
    if (s_event_queue != NULL) {
        return true;
    }
    const osMessageQueueAttr_t qattr = {
        .name    = "app_evt_q",
        .cb_mem  = &s_queue_cb,
        .cb_size = sizeof(s_queue_cb),
        .mq_mem  = s_queue_buf,
        .mq_size = sizeof(s_queue_buf),
    };
    s_event_queue = osMessageQueueNew(APP_EVENT_QUEUE_LEN, sizeof(app_key_msg_t), &qattr);
    return s_event_queue != NULL;
}

void app_event_post_key(uint8_t key_id, key_event_t event) {
    if (!s_event_queue) {
        return;
    }
    app_key_msg_t msg = {.key_id = key_id, .event = event};
    /* 零超时：队列满时丢弃本次事件，绝不阻塞按键扫描任务 */
    (void)osMessageQueuePut(s_event_queue, &msg, 0, 0);
}

bool app_event_start(void) {
    const osThreadAttr_t attr = {
        .name       = TASK_APP_EVENT_NAME,
        .cb_mem     = &s_task_tcb,
        .cb_size    = sizeof(s_task_tcb),
        .stack_mem  = s_task_stack,
        .stack_size = sizeof(s_task_stack),
        .priority   = (osPriority_t)TASK_APP_EVENT_PRIORITY,
    };
    return osThreadNew(app_event_task, NULL, &attr) != NULL;
}
