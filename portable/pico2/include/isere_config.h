#ifndef ISERE_CONFIG_H_
#define ISERE_CONFIG_H_

#define ISERE_TCP_MAX_CONNECTIONS 4
#define ISERE_SOCKET_MAX 4
#define ISERE_SOCKET_READ_CHUNK 4096

// FreeRTOS stack depth in words, including the 16 KB engine budget.
#define ISERE_HTTPD_TASK_STACK_SIZE (1024 * 7)

#endif
