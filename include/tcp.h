#ifndef ISERE_TCP_H_
#define ISERE_TCP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "isere_config.h"

#include <stdlib.h>
#include <stdint.h>

// poll() and its types: the system's, or one of the port's (portable/<platform>/include)
#include <poll.h>

#define ISERE_TCP_LOG_TAG "tcp"

typedef void * isere_tcp_t;

int isere_tcp_init(isere_tcp_t *tcp);
int isere_tcp_deinit(isere_tcp_t *tcp);

#ifndef ISERE_TCP_MAX_CONNECTIONS
#define ISERE_TCP_MAX_CONNECTIONS 12
#endif /* ISERE_TCP_MAX_CONNECTIONS */

// Sockets are non-blocking. Calls that would block return ISERE_TCP_AGAIN.
#define ISERE_TCP_AGAIN (-2)

int isere_tcp_socket_new();
int isere_tcp_socket_set_reuse(int fd);
int isere_tcp_socket_set_nonblock(int fd);
int isere_tcp_socket_last_error(int fd);
void isere_tcp_close(int fd);
// returns 0, ISERE_TCP_AGAIN while connecting (wait for POLLOUT, then check last_error), or -1
int isere_tcp_connect(int fd, const char *ipaddr, uint16_t port);
int isere_tcp_listen(int fd, uint16_t port);
// returns the new non-blocking socket, ISERE_TCP_AGAIN, or -1; ip_addr holds at least 16 bytes
int isere_tcp_accept(int fd, char *ip_addr, uint16_t *port);
ssize_t isere_tcp_recv(int fd, char *buf, size_t len);
ssize_t isere_tcp_write(int fd, const char *buf, size_t len);
int isere_tcp_local_port(int fd);
// whether this device has that IPv4 address
int isere_tcp_is_local(const char *ip_addr);
// resolves a host name to a dotted IPv4 address (blocking); returns 0 or -1
int isere_tcp_resolve(const char *host, char *ip_addr, size_t ip_addr_len);
int isere_tcp_poll(struct pollfd *fds, unsigned int nfds, int timeout);
int isere_tcp_is_initialized();

#ifdef __cplusplus
}
#endif

#endif /* ISERE_TCP_H_ */
