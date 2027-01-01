#ifndef ISERE_CONFIG_H_
#define ISERE_CONFIG_H_

#define ISERE_TCP_MAX_CONNECTIONS 4
#define ISERE_SOCKET_MAX 4
#define ISERE_SOCKET_READ_CHUNK 4096

// FreeRTOS stack depth in words, with 12 KiB beyond the engine budget.
#define ISERE_HTTPD_TASK_STACK_SIZE ((ISERE_JS_STACK_SIZE + 12 * 1024) / 4)

#endif
