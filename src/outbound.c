#include "outbound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "crypto.h"
#include "mem.h"
#include "tcp.h"

#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/net_sockets.h"

#ifndef ISERE_CA_FILE_DEFAULT
#define ISERE_CA_FILE_DEFAULT "/etc/ssl/certs/ca-certificates.crt"
#endif

static struct {
  int ready;                  // conns is initialised
  struct uv__queue conns;     // every connection between open and close
  int tls_ready;
  mbedtls_ssl_config conf;
  mbedtls_x509_crt ca;
} __c;

static void __ensure_list(void)
{
  if (!__c.ready) {
    uv__queue_init(&__c.conns);
    __c.ready = 1;
  }
}

// ------------------------------------------------------------------------- TLS

static int __tls_init(void)
{
  if (__c.tls_ready) {
    return 0;
  }
  if (isere_crypto_init() < 0) {
    return -1;
  }
  mbedtls_ssl_config_init(&__c.conf);
  mbedtls_x509_crt_init(&__c.ca);

  // ISERE_CA_FILE, else the bundle the app embedded (CA_FILE), else the system's file
  const char *ca_file = getenv("ISERE_CA_FILE");
  if (ca_file == NULL && isere_app.ca_pem != NULL) {
    // PEM wants the terminating NUL counted; a positive result is certificates skipped
    int ret = mbedtls_x509_crt_parse(&__c.ca, (const unsigned char *)isere_app.ca_pem,
      isere_app.ca_pem_len + 1);
    if (ret < 0 || __c.ca.raw.p == NULL) {
      fprintf(stderr, "[tls] could not load the embedded CA certificates (%d)\n", ret);
    } else if (ret > 0) {
      fprintf(stderr, "[tls] %d embedded CA certificates could not be used\n", ret);
    }
  } else {
    if (ca_file == NULL) {
      ca_file = ISERE_CA_FILE_DEFAULT;
    }
#if defined(MBEDTLS_FS_IO)
    if (mbedtls_x509_crt_parse_file(&__c.ca, ca_file) < 0) {
      fprintf(stderr, "[tls] could not load CA certificates from %s\n", ca_file);
    }
#endif
  }

  if (mbedtls_ssl_config_defaults(&__c.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
      MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
    mbedtls_ssl_config_free(&__c.conf);
    mbedtls_x509_crt_free(&__c.ca);
    return -1;
  }
  mbedtls_ssl_conf_authmode(&__c.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_ca_chain(&__c.conf, &__c.ca, NULL);
  mbedtls_ssl_conf_rng(&__c.conf, mbedtls_ctr_drbg_random, isere_crypto_drbg());
  __c.tls_ready = 1;
  return 0;
}

void isere_outbound_deinit(void)
{
  if (__c.tls_ready) {
    mbedtls_ssl_config_free(&__c.conf);
    mbedtls_x509_crt_free(&__c.ca);
    __c.tls_ready = 0;
  }
}

static int __bio_send(void *ctx, const unsigned char *buf, size_t len)
{
  isere_outbound_t *c = (isere_outbound_t *)ctx;
  ssize_t n = isere_tcp_write(c->fd, (const char *)buf, len);
  if (n == ISERE_TCP_AGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
  if (n < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
  return (int)n;
}

static int __bio_recv(void *ctx, unsigned char *buf, size_t len)
{
  isere_outbound_t *c = (isere_outbound_t *)ctx;
  ssize_t n = isere_tcp_recv(c->fd, (char *)buf, len);
  if (n == ISERE_TCP_AGAIN) return MBEDTLS_ERR_SSL_WANT_READ;
  if (n < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
  return (int)n;
}

// verify-ca: a server certificate that doesn't name the host is still good
static int __verify_any_name(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
  (void)ctx;
  (void)crt;
  if (depth == 0) {
    *flags &= ~(uint32_t)MBEDTLS_X509_BADCERT_CN_MISMATCH;
  }
  return 0;
}

static int __tls_setup(isere_outbound_t *c)
{
  if (__tls_init() < 0) {
    return -1;
  }
  mbedtls_ssl_context *ssl = isere_malloc(sizeof(mbedtls_ssl_context));
  if (ssl == NULL) {
    return -1;
  }
  mbedtls_ssl_init(ssl);
  if (mbedtls_ssl_setup(ssl, &__c.conf) != 0 || mbedtls_ssl_set_hostname(ssl, c->host) != 0) {
    mbedtls_ssl_free(ssl);
    isere_free(ssl);
    return -1;
  }
  if (c->any_name) {
    mbedtls_ssl_set_verify(ssl, __verify_any_name, NULL);
  }
  mbedtls_ssl_set_bio(ssl, c, __bio_send, __bio_recv, NULL);
  c->ssl = ssl;
  return 0;
}

// ---------------------------------------------------------------------- events

// watches for what the handshake, the pending write or a waiting reader needs
static void __arm(isere_outbound_t *c)
{
  if (c->w.fd < 0) {
    return;
  }
  int want = (c->write_wants | c->read_wants) & (UV_POLLIN | UV_POLLOUT);
  uv__io_stop(isere_loop(), &c->w, (UV_POLLIN | UV_POLLOUT) & ~want);
  if (want != 0) {
    uv__io_start(isere_loop(), &c->w, want);
  }
}

// closes it, then tells the caller; returns 1 (the caller may have freed it)
static int __fail(isere_outbound_t *c, const char *error)
{
  isere_outbound_close(c);
  c->cb(c, ISERE_OUTBOUND_ERROR, error);
  return 1;
}

// 1 when the pending write is all out, 0 when it waits (write_wants says for what), -1 on an error
static int __flush(isere_outbound_t *c)
{
  while (c->out_sent < c->out_len) {
    int n;
    if (c->ssl != NULL) {
      n = mbedtls_ssl_write(c->ssl, (const unsigned char *)c->out + c->out_sent, c->out_len - c->out_sent);
      if (n == MBEDTLS_ERR_SSL_WANT_WRITE) { c->write_wants = UV_POLLOUT; return 0; }
      if (n == MBEDTLS_ERR_SSL_WANT_READ) { c->write_wants = UV_POLLIN; return 0; }
    } else {
      n = (int)isere_tcp_write(c->fd, c->out + c->out_sent, c->out_len - c->out_sent);
      if (n == ISERE_TCP_AGAIN) { c->write_wants = UV_POLLOUT; return 0; }
    }
    if (n <= 0) {
      return -1;
    }
    c->out_sent += (size_t)n;
  }
  c->out = NULL;
  c->out_len = c->out_sent = 0;
  c->write_wants = 0;
  return 1;
}

// a step of the handshake: 1 done, 0 waiting (write_wants says for what), or the mbedTLS error
static int __handshake(isere_outbound_t *c)
{
  int r = mbedtls_ssl_handshake(c->ssl);
  if (r == MBEDTLS_ERR_SSL_WANT_READ) { c->write_wants = UV_POLLIN; return 0; }
  if (r == MBEDTLS_ERR_SSL_WANT_WRITE) { c->write_wants = UV_POLLOUT; return 0; }
  if (r != 0) return r;
  c->write_wants = 0;
  return 1;
}

static void __on_io(uv_loop_t *loop, uv__io_t *w, unsigned int events)
{
  (void)loop;
  isere_outbound_t *c = (isere_outbound_t *)w->opaque;

  if (c->state == ISERE_OUTBOUND_CONNECTING) {
    if (isere_tcp_socket_last_error(c->fd) != 0) {
      __fail(c, "connection refused");
      return;
    }
    c->write_wants = 0;
    if (c->ssl == NULL) {
      c->state = ISERE_OUTBOUND_READY;
      __arm(c);
      c->cb(c, ISERE_OUTBOUND_OPEN, NULL);
      return;
    }
    c->state = ISERE_OUTBOUND_HANDSHAKE;
  }

  if (c->state == ISERE_OUTBOUND_HANDSHAKE) {
    int r = __handshake(c);
    if (r < 0) {
      __fail(c, r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ? "certificate verification failed" : "TLS handshake failed");
      return;
    }
    __arm(c);
    if (r == 1) {
      c->state = ISERE_OUTBOUND_READY;
      c->cb(c, ISERE_OUTBOUND_OPEN, NULL);
    }
    return;
  }

  if (c->state != ISERE_OUTBOUND_READY) {
    return;
  }
  if (c->out != NULL && (events & (unsigned int)c->write_wants)) {
    int r = __flush(c);
    if (r < 0) {
      __fail(c, "send failed");
      return;
    }
    if (r == 1) {
      __arm(c);
      if (c->cb(c, ISERE_OUTBOUND_SENT, NULL)) {
        return;
      }
    }
  }
  if (c->read_wants != 0 && (events & (unsigned int)c->read_wants)) {
    c->read_wants = 0;
    __arm(c);
    if (c->cb(c, ISERE_OUTBOUND_READABLE, NULL)) {
      return;
    }
  }
  __arm(c);
}

// ------------------------------------------------------------------------- API

void isere_outbound_init(isere_outbound_t *c)
{
  memset(c, 0, sizeof(*c));
  c->fd = -1;
  c->w.fd = -1;
  uv__queue_init(&c->node);
  uv__queue_init(&c->w.watcher_queue);
}

int isere_outbound_open(isere_outbound_t *c, const char *host, uint16_t port, int tls,
  isere_outbound_cb cb, void *opaque, const char **error)
{
  __ensure_list();
  c->cb = cb;
  c->opaque = opaque;
  size_t host_len = strlen(host);
  if (host_len == 0 || host_len >= sizeof(c->host)) {
    *error = "bad host";
    return -1;
  }
  memcpy(c->host, host, host_len + 1);

  char ip[46];
  if (strcmp(c->host, "localhost") == 0) {
    memcpy(ip, "127.0.0.1", 10);
  } else if (isere_tcp_resolve(c->host, ip, sizeof(ip)) < 0) {
    *error = "could not resolve host";
    return -1;
  }
  if (tls && __tls_setup(c) < 0) {
    *error = "TLS setup failed";
    return -1;
  }

  c->fd = isere_tcp_socket_new();
  if (c->fd < 0) {
    *error = "no socket available";
    isere_outbound_close(c);
    return -1;
  }
  // on the list before connect(): httpd may accept this connection (to itself) before
  // we hear back, and asks isere_outbound_is_own_port()
  uv__queue_insert_tail(&__c.conns, &c->node);
  c->state = ISERE_OUTBOUND_CONNECTING;
  int r = isere_tcp_connect(c->fd, ip, port);
  int lp = isere_tcp_local_port(c->fd);
  c->local_port = lp > 0 ? (uint16_t)lp : 0;
  if (r < 0 && r != ISERE_TCP_AGAIN) {
    *error = "connection refused";
    isere_outbound_close(c);
    return -1;
  }

  c->w.fd = c->fd;
  c->w.cb = __on_io;
  c->w.opaque = c;
  c->write_wants = UV_POLLOUT;
  __arm(c);
  return 0;
}

int isere_outbound_start_tls(isere_outbound_t *c, const char *host, int flags)
{
  size_t host_len = strlen(host);
  if (c->state != ISERE_OUTBOUND_READY || c->ssl != NULL || c->out != NULL ||
      host_len == 0 || host_len >= sizeof(c->host)) {
    return -1;
  }
  memcpy(c->host, host, host_len + 1);
  c->any_name = (flags & ISERE_OUTBOUND_ANY_NAME) != 0;
  if (__tls_setup(c) < 0) {
    return -1;
  }
  // the handshake starts from the loop, once the socket is writable (at once): never
  // from here, where the caller is still on the stack
  c->state = ISERE_OUTBOUND_HANDSHAKE;
  c->read_wants = 0;
  c->write_wants = UV_POLLOUT;
  __arm(c);
  return 0;
}

int isere_outbound_write(isere_outbound_t *c, const char *data, size_t len)
{
  if (c->state != ISERE_OUTBOUND_READY || c->out != NULL) {
    return -1;
  }
  if (len == 0) {
    return 1;
  }
  c->out = data;
  c->out_len = len;
  c->out_sent = 0;
  int r = __flush(c);
  if (r < 0) {
    c->out = NULL;
    c->out_len = c->out_sent = 0;
    c->write_wants = 0;
    return -1;
  }
  __arm(c);
  return r;
}

int isere_outbound_read(isere_outbound_t *c, char *buf, size_t cap)
{
  if (c->state != ISERE_OUTBOUND_READY) {
    return -1;
  }
  int n;
  if (c->ssl != NULL) {
    n = mbedtls_ssl_read(c->ssl, (unsigned char *)buf, cap);
    if (n == MBEDTLS_ERR_SSL_WANT_READ) { c->read_wants = UV_POLLIN; __arm(c); return ISERE_OUTBOUND_AGAIN; }
    if (n == MBEDTLS_ERR_SSL_WANT_WRITE) { c->read_wants = UV_POLLOUT; __arm(c); return ISERE_OUTBOUND_AGAIN; }
    if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
    return n < 0 ? -1 : n;
  }
  n = (int)isere_tcp_recv(c->fd, buf, cap);
  if (n == ISERE_TCP_AGAIN) { c->read_wants = UV_POLLIN; __arm(c); return ISERE_OUTBOUND_AGAIN; }
  return n < 0 ? -1 : n;
}

void isere_outbound_close(isere_outbound_t *c)
{
  if (c->w.fd >= 0) {
    uv__io_stop(isere_loop(), &c->w, UV_POLLIN | UV_POLLOUT);
    c->w.fd = -1;
  }
  if (c->fd >= 0) {
    uv__platform_invalidate_fd(isere_loop(), c->fd);
    isere_tcp_close(c->fd);
    c->fd = -1;
  }
  uv__queue_remove(&c->node);
  uv__queue_init(&c->node);
  if (c->ssl != NULL) {
    mbedtls_ssl_free(c->ssl);
    isere_free(c->ssl);
    c->ssl = NULL;
  }
  c->out = NULL;
  c->out_len = c->out_sent = 0;
  c->write_wants = c->read_wants = 0;
  c->state = ISERE_OUTBOUND_CLOSED;
}

int isere_outbound_is_own_port(uint16_t port)
{
  if (!__c.ready) {
    return 0;
  }
  struct uv__queue *q;
  uv__queue_foreach(q, &__c.conns) {
    isere_outbound_t *c = uv__queue_data(q, isere_outbound_t, node);
    if (c->local_port == port) {
      return 1;
    }
  }
  return 0;
}
