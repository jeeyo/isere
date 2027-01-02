#include "tcp.h"

#include <string.h>

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"

#include "FreeRTOS.h"
#include "semphr.h"

#include "watchdog.h"

// longer than lwIP tries: 7 s for each of two DNS servers
#define LOOKUP_MAX_S 30

int isere_tcp_socket_new()
{
  int fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (fd >= 0 && isere_tcp_socket_set_nonblock(fd) < 0) {
    lwip_close(fd);
    return -1;
  }
  // requests and responses are written whole: Nagle would only hold them for an ACK
  int yes = 1;
  lwip_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
  return fd;
}

int isere_tcp_socket_set_reuse(int fd)
{
  return 0;
}

int isere_tcp_socket_set_nonblock(int fd)
{
  if (lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0) {
    return -1;
  }

  return 0;
}

int isere_tcp_socket_last_error(int fd)
{
  int myerrno = 0;
  socklen_t size = sizeof(myerrno);
  if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &myerrno, &size) != 0) {
    return errno;
  }
  return myerrno;
}

void isere_tcp_close(int fd)
{
  lwip_close(fd);
}

int isere_tcp_connect(int fd, const char *ipaddr, uint16_t port)
{
  struct sockaddr_in dest_addr;
  memset(&dest_addr, 0, sizeof(dest_addr));
  dest_addr.sin_len = sizeof(dest_addr);
  dest_addr.sin_family = AF_INET;
  dest_addr.sin_port = PP_HTONS(port);
  dest_addr.sin_addr.s_addr = inet_addr(ipaddr);

  int err = lwip_connect(fd, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
  if (err != 0) {
    if (errno == EAGAIN || errno == EINPROGRESS) {
      return ISERE_TCP_AGAIN;
    }

    return -1;
  }

  return 0;
}

int isere_tcp_listen(int fd, uint16_t port)
{
  struct sockaddr_in dest_addr;
  bzero(&dest_addr, sizeof(dest_addr));
  dest_addr.sin_family = AF_INET;
  dest_addr.sin_addr.s_addr = htonl(INADDR_ANY);
  dest_addr.sin_port = htons(port);

  int err = lwip_bind(fd, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
  if (err != 0) {
    return -1;
  }

  err = lwip_listen(fd, ISERE_TCP_MAX_CONNECTIONS);
  if (err != 0) {
    return -1;
  }

  return 0;
}


int isere_tcp_accept(int fd, char *ip_addr, uint16_t *port)
{
  struct sockaddr_in source_addr;
  socklen_t addr_len = sizeof(source_addr);

  int newfd = lwip_accept(fd, (struct sockaddr *)&source_addr, &addr_len);
  if (newfd < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return ISERE_TCP_AGAIN;
    }
    return -1;
  }

  if (isere_tcp_socket_set_nonblock(newfd) < 0) {
    lwip_close(newfd);
    return -1;
  }

  // disable tcp keepalive
  int keep_alive = 0;
  lwip_setsockopt(newfd, SOL_SOCKET, SO_KEEPALIVE, &keep_alive, sizeof(int));

  // a response is written whole; with Nagle it would wait for the client's delayed ACK
  // of the previous one on a keep-alive connection
  int nodelay = 1;
  lwip_setsockopt(newfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

  // copy ip address string
  inet_ntoa_r(source_addr.sin_addr, ip_addr, INET_ADDRSTRLEN);
  *port = lwip_ntohs(source_addr.sin_port);

  return newfd;
}

ssize_t isere_tcp_recv(int fd, char *buf, size_t len)
{
  int recvd = lwip_recv(fd, buf, len, 0);
  if (recvd < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return ISERE_TCP_AGAIN;
    }

    return -1;
  }

  return recvd;
}

ssize_t isere_tcp_write(int fd, const char *buf, size_t len)
{
  ssize_t sent = lwip_write(fd, buf, len);
  if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
    return ISERE_TCP_AGAIN;
  }
  return sent;
}

int isere_tcp_local_port(int fd)
{
  struct sockaddr_in addr;
  socklen_t len = sizeof(addr);
  if (lwip_getsockname(fd, (struct sockaddr *)&addr, &len) != 0) {
    return -1;
  }
  return lwip_ntohs(addr.sin_port);
}

typedef struct {
  SemaphoreHandle_t done;
  ip_addr_t address;
  int found;
} lookup_t;

// on lwIP's task
static void __on_lookup(const char *name, const ip_addr_t *address, void *arg)
{
  (void)name;
  lookup_t *lookup = (lookup_t *)arg;
  if (address != NULL) {
    lookup->address = *address;
    lookup->found = 1;
  }
  xSemaphoreGive(lookup->done);
}

int isere_tcp_resolve(const char *host, char *ip_addr, size_t ip_addr_len)
{
  lookup_t lookup = { .done = xSemaphoreCreateBinary() };
  if (lookup.done == NULL) {
    return -1;
  }
  LOCK_TCPIP_CORE();
  err_t err = dns_gethostbyname_addrtype(host, &lookup.address, __on_lookup, &lookup, LWIP_DNS_ADDRTYPE_IPV4);
  UNLOCK_TCPIP_CORE();
  if (err == ERR_OK) {
    lookup.found = 1;
  } else if (err == ERR_INPROGRESS) {
    // lwIP always answers in the end, and writes to `lookup` then, so there is no giving up.
    // If it doesn't, its task is stuck: let the watchdog act.
    for (int s = 0; xSemaphoreTake(lookup.done, pdMS_TO_TICKS(1000)) != pdTRUE; s++) {
      if (s < LOOKUP_MAX_S) {
        isere_watchdog_feed();
      }
    }
  }
  vSemaphoreDelete(lookup.done);
  return lookup.found && ipaddr_ntoa_r(&lookup.address, ip_addr, (int)ip_addr_len) != NULL ? 0 : -1;
}

int isere_tcp_poll(struct pollfd *fds, unsigned int nfds, int timeout)
{
  return lwip_poll(fds, nfds, timeout);
}
