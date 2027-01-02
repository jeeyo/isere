#include "tcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "lwip/apps/sntp.h"
#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/tcpip.h"
#include "pico/unique_id.h"
#include "tusb.h"
#include "class/net/ncm.h"

#include "platform.h"

static struct netif usb_netif;
static struct dhcp usb_dhcp;
static QueueHandle_t tx_queue;
static TaskHandle_t usb_task_handle;
static volatile bool initialized;

// TinyUSB exposes the host-side MAC in the NCM descriptor. lwIP has a separate MAC.
uint8_t tud_network_mac_address[6];
static bool ncm_ready;
static unsigned usb_generation;
enum { USB_TX_QUEUE_LEN = 8, USB_DETACH_MS = 500 };

struct tx_frame {
  uint16_t length;
  uint8_t bytes[];
};

static void set_macs(struct netif *netif)
{
  pico_unique_board_id_t id;
  pico_get_unique_board_id(&id);
  uint64_t hash = UINT64_C(14695981039346656037);
  for (size_t i = 0; i < sizeof(id.id); ++i) {
    hash = (hash ^ id.id[i]) * UINT64_C(1099511628211);
  }

  tud_network_mac_address[0] = 0x02; // locally administered unicast
  for (unsigned i = 1; i < sizeof(tud_network_mac_address); ++i) {
    tud_network_mac_address[i] = (uint8_t)(hash >> (8 * (i - 1)));
  }
  tud_network_mac_address[5] &= 0xfe;
  netif->hwaddr_len = sizeof(tud_network_mac_address);
  memcpy(netif->hwaddr, tud_network_mac_address, netif->hwaddr_len);
  netif->hwaddr[5] |= 1;
}

// Called by lwIP with its core lock held. TinyUSB is serviced only by usb_task.
static err_t usb_output(struct netif *netif, struct pbuf *p)
{
  if (!netif_is_link_up(netif) || p->tot_len > CFG_TUD_NET_MTU) {
    return ERR_IF;
  }
  struct tx_frame *frame = pvPortMalloc(sizeof(*frame) + p->tot_len);
  if (!frame) {
    return ERR_MEM;
  }
  frame->length = pbuf_copy_partial(p, frame->bytes, p->tot_len, 0);
  if (xQueueSend(tx_queue, &frame, 0) != pdPASS) {
    vPortFree(frame);
    return ERR_MEM;
  }
  xTaskNotifyGive(usb_task_handle);
  return ERR_OK;
}

static err_t usb_netif_init(struct netif *netif)
{
  netif->name[0] = 'u';
  netif->name[1] = 's';
  netif->hostname = "isere-pico2";
  netif->mtu = CFG_TUD_NET_MTU - SIZEOF_ETH_HDR;
  netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
  netif->output = etharp_output;
  netif->linkoutput = usb_output;
  set_macs(netif);
  return ERR_OK;
}

// TinyUSB calls this after putting a controller event on its queue.
void tud_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr)
{
  (void)rhport;
  (void)eventid;
  if (in_isr) {
    BaseType_t woke = pdFALSE;
    vTaskNotifyGiveFromISR(usb_task_handle, &woke);
    portYIELD_FROM_ISR(woke);
  } else {
    xTaskNotifyGive(usb_task_handle);
  }
}

void tud_mount_cb(void)
{
  // A USB reset can be followed by configuration before tud_task_ext returns.
  ++usb_generation;
  ncm_ready = false;
}

void tud_umount_cb(void)
{
  ncm_ready = false;
}

void tud_network_ncm_link_cb(bool active)
{
  if (ncm_ready && !active) {
    ++usb_generation;
  }
  ncm_ready = active;
}

bool tud_network_recv_cb(const uint8_t *src, uint16_t size)
{
  if (ncm_ready && size >= SIZEOF_ETH_HDR && size <= CFG_TUD_NET_MTU) {
    struct pbuf *p = pbuf_alloc(PBUF_RAW, size, PBUF_POOL);
    if (p && (pbuf_take(p, src, size) != ERR_OK || tcpip_input(p, &usb_netif) != ERR_OK)) {
      pbuf_free(p);
    }
  }
  // Re-arm USB even if lwIP had to drop a packet.
  tud_network_recv_renew();
  return true;
}

uint16_t tud_network_xmit_cb(uint8_t *dst, void *ref, uint16_t arg)
{
  (void)arg;
  const struct tx_frame *frame = ref;
  memcpy(dst, frame->bytes, frame->length);
  return frame->length;
}

static void tcpip_ready(void *arg)
{
  xSemaphoreGive((SemaphoreHandle_t)arg);
}

static void usb_task(void *arg)
{
  SemaphoreHandle_t ready = arg;
  tcpip_init(tcpip_ready, ready);
  xSemaphoreTake(ready, portMAX_DELAY);
  vSemaphoreDelete(ready);

  LOCK_TCPIP_CORE();
  netif_add(&usb_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, NULL, usb_netif_init, tcpip_input);
  netif_set_default(&usb_netif);
  dhcp_set_struct(&usb_netif, &usb_dhcp);
  UNLOCK_TCPIP_CORE();

  if (!tusb_init()) {
    printf("isere: USB initialization failed\n");
    vTaskDelete(NULL);
    return;
  }
  // After a reset through SWD the host may not have noticed that the device was gone, and keeps
  // using an interface nothing answers on. Stay off the bus long enough for it to see that.
  tud_disconnect();
  vTaskDelay(pdMS_TO_TICKS(USB_DETACH_MS));
  tud_connect();
  printf("isere: waiting for USB Ethernet\n");

  bool link_up = false;
  unsigned generation = 0;
  ip4_addr_t last_ip = {0};
  uint64_t clock_deadline = 0;
  const char *ntp = getenv("ISERE_NTP_SERVER");
  if (!ntp || !*ntp) {
    ntp = "pool.ntp.org";
  }

  for (;;) {
    tud_task_ext(0, false);
    bool connected = ncm_ready && tud_mounted();
    if (link_up && (!connected || generation != usb_generation)) {
      LOCK_TCPIP_CORE();
      sntp_stop();
      netif_set_link_down(&usb_netif);
      netif_set_down(&usb_netif);
      dhcp_release_and_stop(&usb_netif);
      UNLOCK_TCPIP_CORE();

      struct tx_frame *frame;
      while (xQueueReceive(tx_queue, &frame, 0) == pdPASS) {
        vPortFree(frame);
      }
      ip4_addr_set_zero(&last_ip);
      clock_deadline = 0;
      link_up = false;
      printf("isere: USB Ethernet disconnected\n");
    }
    if (connected && !link_up) {
      LOCK_TCPIP_CORE();
      netif_set_up(&usb_netif);
      netif_set_link_up(&usb_netif);
      err_t error = dhcp_start(&usb_netif);
      if (error != ERR_OK) {
        netif_set_link_down(&usb_netif);
        netif_set_down(&usb_netif);
      }
      UNLOCK_TCPIP_CORE();
      if (error != ERR_OK) {
        printf("isere: DHCP start failed (%d), retrying\n", error);
        vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }
      link_up = true;
      generation = usb_generation;
      printf("isere: USB Ethernet ready, waiting for DHCP\n");
    }
    if (link_up) {
      struct tx_frame *frame;
      // A pending USB transfer gives the next block time to aggregate frames.
      for (unsigned i = 0; i < USB_TX_QUEUE_LEN && tud_ready() &&
           xQueuePeek(tx_queue, &frame, 0) == pdPASS && tud_network_can_xmit(frame->length); ++i) {
        xQueueReceive(tx_queue, &frame, 0);
        tud_network_xmit(frame, 0);
        vPortFree(frame);
      }

      LOCK_TCPIP_CORE();
      ip4_addr_t ip = *netif_ip4_addr(&usb_netif);
      bool ip_changed = !ip4_addr_cmp(&ip, &last_ip);
      if (ip_changed) {
        sntp_stop();
        if (!ip4_addr_isany_val(ip)) {
          sntp_setoperatingmode(SNTP_OPMODE_POLL);
          sntp_setservername(0, ntp);
          sntp_init();
        }
      }
      UNLOCK_TCPIP_CORE();

      if (ip_changed) {
        last_ip = ip;
        clock_deadline = 0;
        if (!ip4_addr_isany_val(ip)) {
          char address[IP4ADDR_STRLEN_MAX];
          ip4addr_ntoa_r(&ip, address, sizeof(address));
          printf("isere: ip %s\n", address);
          clock_deadline = platform_now_us() + 10000000;
        }
      }
      if (!initialized && clock_deadline && (platform_time_is_set() || platform_now_us() >= clock_deadline)) {
        printf("isere: %s\n", platform_time_is_set() ? "clock set by SNTP" : "no SNTP answer, the clock is time since boot");
        initialized = true; // the listener binds to all addresses and survives DHCP changes
      }
    }
    // USB completions and lwIP output wake this task immediately. The timeout
    // lets it observe address changes and SNTP while the link is idle.
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
  }
}

int isere_tcp_init(isere_tcp_t *tcp)
{
  (void)tcp;
  tx_queue = xQueueCreate(USB_TX_QUEUE_LEN, sizeof(struct tx_frame *));
  SemaphoreHandle_t ready = xSemaphoreCreateBinary();
  if (tx_queue && ready && xTaskCreate(usb_task, "usb", 1536, ready, tskIDLE_PRIORITY + 3, &usb_task_handle) == pdPASS) {
    return 0;
  }
  if (ready) {
    vSemaphoreDelete(ready);
  }
  if (tx_queue) {
    vQueueDelete(tx_queue);
  }
  return -1;
}

int isere_tcp_deinit(isere_tcp_t *tcp)
{
  (void)tcp;
  return 0;
}

int isere_tcp_is_initialized(void)
{
  return initialized;
}

int isere_tcp_is_local(const char *ip_addr)
{
  ip4_addr_t address;
  if (!ip4addr_aton(ip_addr, &address)) {
    return 0;
  }
  LOCK_TCPIP_CORE();
  bool local = ip4_addr_cmp(&address, netif_ip4_addr(&usb_netif));
  UNLOCK_TCPIP_CORE();
  return local;
}
