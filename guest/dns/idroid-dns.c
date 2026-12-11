// SPDX-License-Identifier: GPL-3.0-or-later

// DNS-SD getaddrinfo requests from Network.framework. The Android resolver uses
// the active network's DNS settings, including Private DNS.
//
// Also DNS-SD's local socket, /var/run/mDNSResponder (tiann/iDroid#210): libinfo's
// getaddrinfo, gethostbyname and the like, and DNSServiceGetAddrInfo/QueryRecord callers,
// ask there, not over com.apple.dnssd.service. Without it they answered EAI_NONAME for every
// host while NSURLSession worked. Served: connections shared by several requests, record
// queries and address lookups. A records come from the Android resolver; every other type
// has none. The wire format is DNS-SD's documented IPC (dns_sd.h's client library).
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <unistd.h>
#include <xpc/xpc.h>

static void serve_local_socket(void);

extern xpc_connection_t mach_listener(const char*, dispatch_queue_t, uint64_t)
    __asm__("_xpc_connection_create_mach_service");

static void answer(xpc_connection_t peer, xpc_object_t request);

int main(void) {
  xpc_connection_t listener = mach_listener("com.apple.dnssd.service", NULL, XPC_CONNECTION_MACH_SERVICE_LISTENER);
  xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
    if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
    xpc_connection_set_event_handler(peer, ^(xpc_object_t request) {
      xpc_type_t type = xpc_get_type(request);
      if (type == XPC_TYPE_DICTIONARY) answer(peer, request);
      else if (type == XPC_TYPE_ERROR) xpc_connection_cancel(peer);
    });
    xpc_connection_resume(peer);
  });
  xpc_connection_resume(listener);
  serve_local_socket();
  dispatch_main();
}

static void add_record(xpc_object_t results, const char* name, int type, const void* addr) {
  xpc_object_t rr = xpc_dictionary_create(NULL, NULL, 0);
  xpc_dictionary_set_uint64(rr, "flags", 2);
  xpc_dictionary_set_uint64(rr, "rclass", 1);
  xpc_dictionary_set_uint64(rr, "interface_index", 0);
  xpc_dictionary_set_int64(rr, "error", addr ? 0 : -65554);
  xpc_dictionary_set_data(rr, "rdata", addr ? addr : "", addr ? 4 : 0);
  xpc_dictionary_set_uint64(rr, "rtype", type);
  xpc_dictionary_set_string(rr, "rname", name);
  xpc_dictionary_set_uint64(rr, "rprotocol", 1);
  xpc_array_append_value(results, rr);
  xpc_release(rr);
}

struct LookupQuery {
  char host[256];
  char name[256];
  size_t host_len;
  uint64_t req_id;
  int want_svcb;
};

static void answer(xpc_connection_t peer, xpc_object_t request) {
  const char* command = xpc_dictionary_get_string(request, "command");
  xpc_object_t params = xpc_dictionary_get_value(request, "params");
  const char* host = params && xpc_get_type(params) == XPC_TYPE_DICTIONARY ?
      xpc_dictionary_get_string(params, "hostname") : NULL;
  size_t host_len = host ? strlen(host) : 0;
  int lookup = command && !strcmp(command, "getaddrinfo") && host_len && host_len <= 254;
  xpc_object_t reply = xpc_dictionary_create_reply(request);
  if (reply) {
    xpc_dictionary_set_int64(reply, "error", lookup || (command && !strcmp(command, "stop")) ? 0 : -65544);
    xpc_connection_send_message(peer, reply);
    xpc_release(reply);
  }
  if (!lookup) return;
  // Run the blocking Android resolver query concurrently so one slow lookup does not
  // head-of-line block other DNS requests on the same XPC connection.
  struct LookupQuery q;
  memcpy(q.host, host, host_len + 1);
  snprintf(q.name, sizeof q.name, "%s%s", q.host, q.host[host_len - 1] == '.' ? "" : ".");
  q.host_len = host_len;
  q.req_id = xpc_dictionary_get_uint64(request, "id");
  q.want_svcb = xpc_dictionary_get_value(params, "service_scheme") != NULL;
  xpc_retain(peer);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    uint32_t addresses[16] = {0};
    size_t len = sizeof addresses;
    if (sysctlbyname("net.idroid.resolve4", addresses, &len, (void*)q.host, q.host_len) || len < 4)
      len = 0;
    xpc_object_t results = xpc_array_create(NULL, 0);
    if (q.want_svcb) add_record(results, q.name, 65, NULL);
    add_record(results, q.name, 28, NULL);
    if (!len) add_record(results, q.name, 1, NULL);
    for (size_t i = 0; i < len / 4; ++i) add_record(results, q.name, 1, &addresses[i]);
    xpc_object_t event = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(event, "id", q.req_id);
    xpc_dictionary_set_value(event, "results", results);
    xpc_connection_send_message(peer, event);
    xpc_release(results);
    xpc_release(event);
    xpc_release(peer);
  });
}

// --- DNS-SD's local socket ---

enum {
  kIpcVersion = 1,
  kOpConnection = 1,
  kOpQuery = 8,
  kOpAddrInfo = 15,
  kOpCancel = 63,
  kReplyQuery = 68,
  kReplyAddrInfo = 72,
  kErrNoError = 0,
  kErrNoSuchRecord = -65554,
  kErrUnsupported = -65544,
  kFlagAdd = 0x2,
  kTtl = 60,
};

// The 28-byte header: version, length of what follows, IPC flags and operation in network
// order; the client's context (echoed in replies) and a record index as they come.
struct Header {
  uint32_t version, datalen, ipc_flags, op;
  uint8_t context[8];
  uint32_t reg_index;
};
_Static_assert(sizeof(struct Header) == 28, "DNS-SD IPC header");

struct Conn {
  int fd;
  pthread_mutex_t write_lock;
  atomic_int refs;
};

static void conn_release(struct Conn* c) {
  if (atomic_fetch_sub(&c->refs, 1) != 1) return;
  close(c->fd);
  pthread_mutex_destroy(&c->write_lock);
  free(c);
}

// Reads n bytes; a descriptor passed with them (a request's error socket) goes to *passed.
static int read_with_rights(int fd, void* buf, size_t n, int* passed) {
  size_t got = 0;
  while (got < n) {
    struct iovec v = {(char*)buf + got, n - got};
    union { struct cmsghdr h; char b[CMSG_SPACE(4 * sizeof(int))]; } cb;
    struct msghdr m = {0};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = cb.b;
    m.msg_controllen = sizeof cb.b;
    ssize_t r = recvmsg(fd, &m, 0);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) return -1;
    got += (size_t)r;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
      if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
      int* fds = (int*)CMSG_DATA(c);
      size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (size_t i = 0; i < k; ++i) {
        if (*passed < 0) *passed = fds[i];
        else close(fds[i]);
      }
    }
  }
  return 0;
}

static int write_all(int fd, const void* buf, size_t n) {
  size_t put = 0;
  while (put < n) {
    ssize_t w = write(fd, (const char*)buf + put, n - put);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) return -1;
    put += (size_t)w;
  }
  return 0;
}

// The request's result code, on its error socket.
static void send_status(int errsd, int32_t err) {
  uint32_t v = htonl((uint32_t)err);
  write_all(errsd, &v, sizeof v);
}

struct Writer { uint8_t buf[8192]; size_t len; };  // 18 answers of at most 310 bytes
static void put32(struct Writer* w, uint32_t v) { v = htonl(v); memcpy(w->buf + w->len, &v, 4); w->len += 4; }
static void put16(struct Writer* w, uint16_t v) { v = htons(v); memcpy(w->buf + w->len, &v, 2); w->len += 2; }
static void putstr(struct Writer* w, const char* s) { size_t n = strlen(s) + 1; memcpy(w->buf + w->len, s, n); w->len += n; }
static void putbytes(struct Writer* w, const void* p, size_t n) { if (n) memcpy(w->buf + w->len, p, n); w->len += n; }

// One answer (a record, or err with none): flags, interface, error, name, type, class,
// data, TTL, after the header. Several go in one write, so that the client sees that more
// are coming.
static void add_answer(struct Writer* w, uint32_t op, const uint8_t context[8], int32_t err,
                       const char* name, uint16_t type, const void* rdata, uint16_t rdlen) {
  size_t at = w->len;
  w->len += sizeof(struct Header);
  put32(w, err ? 0 : kFlagAdd);
  put32(w, 0);
  put32(w, (uint32_t)err);
  putstr(w, name);
  put16(w, type);
  put16(w, 1);  // IN
  put16(w, rdlen);
  putbytes(w, rdata, rdlen);
  put32(w, kTtl);
  struct Header h = {htonl(kIpcVersion), htonl((uint32_t)(w->len - at - sizeof h)), 0, htonl(op), {0}, 0};
  memcpy(h.context, context, 8);
  memcpy(w->buf + at, &h, sizeof h);
}

struct Lookup {
  struct Conn* conn;
  uint32_t op;
  uint8_t context[8];
  char name[256];  // with its final dot
  size_t host_len;
  uint16_t type;  // a query's record type; 0 for an address lookup
  uint32_t protocols;  // an address lookup's: 1 IPv4, 2 IPv6, 0 both
};

static void* run_lookup(void* arg) {
  struct Lookup* q = arg;
  struct Writer* w = calloc(1, sizeof *w);
  if (!w) {
    conn_release(q->conn);
    free(q);
    return NULL;
  }
  uint32_t addresses[16] = {0};
  size_t len = 0;
  int want_a = q->op == kOpQuery ? q->type == 1 : q->protocols != 2;
  int want_aaaa = q->op == kOpQuery ? q->type == 28 : q->protocols != 1;
  if (want_a) {
    len = sizeof addresses;
    char host[256];
    memcpy(host, q->name, q->host_len);
    host[q->host_len] = 0;
    if (sysctlbyname("net.idroid.resolve4", addresses, &len, host, q->host_len) || len < 4 || !addresses[0]) len = 0;
  }
  uint32_t reply = q->op == kOpQuery ? kReplyQuery : kReplyAddrInfo;
  size_t n = len / 4;
  for (size_t i = 0; i < n; ++i)
    add_answer(w, reply, q->context, kErrNoError, q->name, 1, &addresses[i], 4);
  if (want_a && !n) add_answer(w, reply, q->context, kErrNoSuchRecord, q->name, 1, NULL, 0);
  if (want_aaaa) add_answer(w, reply, q->context, kErrNoSuchRecord, q->name, 28, NULL, 0);
  if (!want_a && !want_aaaa) add_answer(w, reply, q->context, kErrNoSuchRecord, q->name, q->type, NULL, 0);
  pthread_mutex_lock(&q->conn->write_lock);
  write_all(q->conn->fd, w->buf, w->len);
  pthread_mutex_unlock(&q->conn->write_lock);
  free(w);
  conn_release(q->conn);
  free(q);
  return NULL;
}

static uint32_t get32(const uint8_t** p, const uint8_t* end, int* bad) {
  if (end - *p < 4) { *bad = 1; return 0; }
  uint32_t v;
  memcpy(&v, *p, 4);
  *p += 4;
  return ntohl(v);
}
static uint16_t get16(const uint8_t** p, const uint8_t* end, int* bad) {
  if (end - *p < 2) { *bad = 1; return 0; }
  uint16_t v;
  memcpy(&v, *p, 2);
  *p += 2;
  return ntohs(v);
}
static const char* getstr(const uint8_t** p, const uint8_t* end, int* bad) {
  const uint8_t* z = memchr(*p, 0, (size_t)(end - *p));
  if (!z) { *bad = 1; return ""; }
  const char* s = (const char*)*p;
  *p = z + 1;
  return s;
}

// One client connection: requests in turn, answers from threads of their own.
static void* serve_conn(void* arg) {
  struct Conn* c = arg;
  int shared = 0;  // a connection request came: later requests carry their own error sockets
  uint8_t* data = malloc(65536);
  for (; data;) {
    struct Header h;
    int passed = -1;
    if (read_with_rights(c->fd, &h, sizeof h, &passed)) break;
    uint32_t version = ntohl(h.version), datalen = ntohl(h.datalen), op = ntohl(h.op);
    if (version != kIpcVersion || datalen > 65536 ||
        (datalen && read_with_rights(c->fd, data, datalen, &passed))) {
      if (passed >= 0) close(passed);
      break;
    }
    const uint8_t* p = data, *end = data + datalen;
    int bad = 0;
    int errsd = passed >= 0 ? passed : c->fd;
    if (op == kOpCancel) {  // answers are sent at once: nothing is left to stop
      if (passed >= 0) close(passed);
      continue;
    }
    if (op == kOpConnection) {
      shared = 1;
      send_status(errsd, kErrNoError);
      if (passed >= 0) close(passed);
      continue;
    }
    if (shared) getstr(&p, end, &bad);  // the error socket's old path: empty
    struct Lookup q = {0};
    q.op = op;
    memcpy(q.context, h.context, 8);
    int32_t status = kErrNoError;
    const char* name = "";
    if (op == kOpQuery) {
      get32(&p, end, &bad);  // flags
      get32(&p, end, &bad);  // interface
      name = getstr(&p, end, &bad);
      q.type = get16(&p, end, &bad);
      get16(&p, end, &bad);  // class
    } else if (op == kOpAddrInfo) {
      get32(&p, end, &bad);  // flags
      get32(&p, end, &bad);  // interface
      q.protocols = get32(&p, end, &bad) & 3;
      name = getstr(&p, end, &bad);
    } else {
      status = kErrUnsupported;
    }
    q.host_len = strlen(name);
    while (q.host_len && name[q.host_len - 1] == '.') q.host_len--;
    if (!status && (bad || !q.host_len || q.host_len > 253)) status = -65540;  // BadParam
    send_status(errsd, status);
    if (passed >= 0) close(passed);
    if (status) continue;
    snprintf(q.name, sizeof q.name, "%.*s.", (int)q.host_len, name);
    struct Lookup* job = malloc(sizeof *job);
    if (!job) continue;
    *job = q;
    job->conn = c;
    atomic_fetch_add(&c->refs, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, run_lookup, job) == 0) {
      pthread_detach(t);
    } else {
      conn_release(c);
      free(job);
    }
  }
  free(data);
  shutdown(c->fd, SHUT_RD);
  conn_release(c);
  return NULL;
}

static void* accept_loop(void* arg) {
  int listener = (int)(intptr_t)arg;
  for (;;) {
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) {
      if (errno == EINTR || errno == ECONNABORTED) continue;
      fprintf(stderr, "idroid-dns: accept: %s\n", strerror(errno));
      sleep(1);
      continue;
    }
    struct Conn* c = calloc(1, sizeof *c);
    if (!c) { close(fd); continue; }
    c->fd = fd;
    pthread_mutex_init(&c->write_lock, NULL);
    atomic_init(&c->refs, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, serve_conn, c) == 0) pthread_detach(t);
    else conn_release(c);
  }
  return NULL;
}

static void serve_local_socket(void) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  struct sockaddr_un a = {0};
  a.sun_len = sizeof a;
  a.sun_family = AF_UNIX;
  strlcpy(a.sun_path, "/var/run/mDNSResponder", sizeof a.sun_path);
  if (fd < 0 || bind(fd, (struct sockaddr*)&a, sizeof a) || listen(fd, 64)) {
    fprintf(stderr, "idroid-dns: no local socket: %s\n", strerror(errno));
    if (fd >= 0) close(fd);
    return;
  }
  pthread_t t;
  if (pthread_create(&t, NULL, accept_loop, (void*)(intptr_t)fd) == 0) pthread_detach(t);
}
