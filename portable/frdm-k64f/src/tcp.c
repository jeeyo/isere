#include "tcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/tcpip.h"
#include "lwip/dhcp.h"
#include "lwip/netif.h"
#include "lwip/apps/sntp.h"

#include "board.h"

#include "ethernetif.h"

static volatile uint8_t initialized = 0;
static struct netif __netif;

static void __net_task(void *param);

int isere_tcp_init(isere_tcp_t *tcp)
{
  (void)tcp;
  if (xTaskCreate(__net_task, "net", 1024, NULL, tskIDLE_PRIORITY + 3, NULL) != pdPASS) {
    return -1;
  }
  return 0;
}

int isere_tcp_deinit(isere_tcp_t *tcp)
{
  (void)tcp;
  return 0;
}

int isere_tcp_is_local(const char *ip_addr)
{
  ip4_addr_t wanted;
  if (!ip4addr_aton(ip_addr, &wanted)) {
    return 0;
  }
  LOCK_TCPIP_CORE();
  int found = ip4_addr_cmp(&wanted, netif_ip4_addr(&__netif)) != 0;
  UNLOCK_TCPIP_CORE();
  return found;
}

int isere_tcp_is_initialized()
{
  return initialized;
}

static void __tcpip_ready(void *param)
{
  xSemaphoreGive((SemaphoreHandle_t)param);
}

// brings up lwIP and the Ethernet interface, then waits for DHCP; the httpd task starts
// listening once this sets `initialized`. The address goes to the UART for tools/hil.sh.
static void __net_task(void *param)
{
  (void)param;

  SemaphoreHandle_t ready = xSemaphoreCreateBinary();
  tcpip_init(__tcpip_ready, ready);
  xSemaphoreTake(ready, portMAX_DELAY);
  vSemaphoreDelete(ready);

  LOCK_TCPIP_CORE();
  if (netif_add(&__netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL, ethernetif_init, tcpip_input) == NULL) {
    UNLOCK_TCPIP_CORE();
    printf("isere: unable to add the Ethernet interface\n");
    vTaskDelete(NULL);
    return;
  }
  netif_set_default(&__netif);
  netif_set_up(&__netif);
  dhcp_start(&__netif);
  UNLOCK_TCPIP_CORE();

  while (ip4_addr_isany_val(*netif_ip4_addr(&__netif))) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  char ip[IP4ADDR_STRLEN_MAX];
  ip4addr_ntoa_r(netif_ip4_addr(&__netif), ip, sizeof(ip));
  printf("isere: ip %s\n", ip);

  LOCK_TCPIP_CORE();
  sntp_setoperatingmode(SNTP_OPMODE_POLL);
  const char *ntp_server = getenv("ISERE_NTP_SERVER");
  sntp_setservername(0, ntp_server != NULL && ntp_server[0] != '\0' ? ntp_server : "pool.ntp.org");
  sntp_init();
  UNLOCK_TCPIP_CORE();
  // JWT expiry needs the time of day; serve without it after 10 s rather than never
  for (int i = 0; i < 100 && !board_has_epoch(); i++) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  printf("isere: %s\n", board_has_epoch() ? "clock set by SNTP" : "no SNTP answer, the clock is time since boot");
  initialized = 1;

  vTaskDelete(NULL);
}
