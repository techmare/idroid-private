// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the descriptor filters of kqueue (kernel/kevent.cpp), run by
// scripts/test-host.sh: for a pipe and a socket, what kevent(2) reports - the space
// left in the write buffer as EVFILT_WRITE's data (kqueue(2): "data will contain the
// amount of space remaining in the write buffer"), the bytes waiting as
// EVFILT_READ's, and the EOF once the other end is gone.
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "../../kernel/commpage.h"
#include "../../kernel/ipc.h"
#include "../../kernel/kevent.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/signals.h"
#include "../../kernel/vm.h"

#ifndef F_GETPIPE_SZ
#define F_GETPIPE_SZ 1032  // Linux: fcntl(2)'s pipe capacity, not in every libc's headers
#endif

// What kevent.cpp calls of the rest of the kernel: nothing to do in a host test.
namespace idroid {

uint32_t g_log_mask = 0;

void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

namespace commpage {
uint64_t g_timebase_numer = 1, g_timebase_denom = 1;
}

namespace proc {
int32_t self_pid() { return getpid(); }
std::atomic<uint32_t>* events_word() { return nullptr; }
bool event_state(int32_t, uint32_t*, uint32_t*, bool*, int32_t*) { return false; }
bool poll_children() { return false; }
}  // namespace proc

namespace ipc {
bool peek(uint32_t, uint32_t*, uint32_t*) { return false; }
uint64_t receive_into(uint32_t, uint64_t, uint64_t, uint32_t, uint32_t*) { return 0x10004003; }
void set_ready_hook(uint32_t, ReadyHook, uint64_t) {}
void clear_ready_hook(uint32_t) {}
}  // namespace ipc

namespace shm {
bool wait(std::atomic<uint32_t>*, uint32_t, int64_t) { return false; }
}  // namespace shm

namespace threads {
void kevent_request(bool) {}
void workloop_request(uint64_t, int32_t) {}
}  // namespace threads

ThreadHost* current_thread() { return nullptr; }
int create_host_thread(pthread_t* t, const pthread_attr_t* attr, void* (*main)(void*), void* arg) {
  return pthread_create(t, attr, main, arg);
}

}  // namespace idroid

using namespace idroid;

// struct kevent and the filter numbers (sys/event.h on Darwin).
struct Kevent {
  uint64_t ident;
  int16_t filter;
  uint16_t flags;
  uint32_t fflags;
  int64_t data;
  uint64_t udata;
};
enum : int16_t { kRead = -1, kWrite = -2 };
enum : uint16_t { kAdd = 0x1, kReceipt = 0x40, kError = 0x4000, kEof = 0x8000 };

static int g_kq;
static int g_failures;

// The kevent(2) call, its arguments as the guest lays them out.
static int call(int nchanges, Kevent* changes, int nevents, Kevent* events, int timeout_s) {
  struct timespec ts = {timeout_s, 0};
  uint64_t a[6] = {static_cast<uint64_t>(g_kq), reinterpret_cast<uint64_t>(changes),
                   static_cast<uint64_t>(nchanges), reinterpret_cast<uint64_t>(events),
                   static_cast<uint64_t>(nevents), reinterpret_cast<uint64_t>(&ts)};
  trap::Ctx ctx{};
  trap::Sys r = kevent::kevent(ctx, 363, a);
  if (r.err) {
    printf("kevent: errno %d\n", r.err);
    return -1;
  }
  return static_cast<int>(r.v0);
}

// Registers fd forever (no EV_ONESHOT); EV_RECEIPT answers the change itself, so this
// does not wait.
static void add(int fd, int16_t filter) {
  Kevent change = {static_cast<uint64_t>(fd), filter,
                   static_cast<uint16_t>(kAdd | kReceipt), 0, 0, 0};
  Kevent receipt = {};
  int n = call(1, &change, 1, &receipt, 0);
  if (n != 1 || !(receipt.flags & kError) || receipt.data != 0) {
    printf("add fd %d filter %d: %d event(s), flags %#x data %lld\n", fd, filter, n,
           receipt.flags, static_cast<long long>(receipt.data));
    ++g_failures;
  }
}

static Kevent wait_event() {
  Kevent events[2] = {};
  int n = call(0, nullptr, 2, events, 2);
  if (n < 1) {
    printf("no event\n");
    ++g_failures;
    return {};
  }
  return events[0];
}

// A kqueue of its own per case: the knotes of one do not get in the way of another's.
static void new_kq() {
  trap::Sys kq = kevent::kqueue_create();
  if (kq.err) {
    printf("kqueue: errno %d\n", kq.err);
    ++g_failures;
    return;
  }
  g_kq = static_cast<int>(kq.v0);
}

static void check(const char* what, bool ok) {
  printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  g_failures += !ok;
}

int main() {
  // now_abs() reads the timebase offset from the commpage at its fixed address.
  void* cp = mmap(reinterpret_cast<void*>(vm::kCommpage), 0x4000, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (cp == MAP_FAILED) {
    perror("mmap commpage");
    return 1;
  }
  uint64_t offset = 0;
  memcpy(reinterpret_cast<void*>(vm::kCommpage + 0x88), &offset, 8);

  // A pipe: the space left on the write end is its capacity.
  int p[2];
  if (pipe(p) != 0) return 1;
  new_kq();
  add(p[1], kWrite);
  Kevent e = wait_event();
  int cap = fcntl(p[1], F_GETPIPE_SZ);
  printf("pipe write: filter %d data %lld, capacity %d\n", e.filter,
         static_cast<long long>(e.data), cap);
  check("pipe write data is the space left", e.filter == kWrite && e.data > 0 && e.data <= cap);

  // A socket: the send buffer less what is queued.
  int s[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, s) != 0) return 1;
  new_kq();
  add(s[1], kWrite);
  e = wait_event();
  int sndbuf = 0;
  socklen_t len = sizeof sndbuf;
  getsockopt(s[1], SOL_SOCKET, SO_SNDBUF, &sndbuf, &len);
  printf("socket write: filter %d data %lld, send buffer %d\n", e.filter,
         static_cast<long long>(e.data), sndbuf);
  check("socket write data is the space left", e.filter == kWrite && e.data > 0 &&
        e.data <= sndbuf);

  // Reading: the bytes waiting, then EOF with the writer gone.
  int r[2];
  if (pipe(r) != 0) return 1;
  new_kq();
  add(r[0], kRead);
  if (write(r[1], "hello", 5) != 5) return 1;
  e = wait_event();
  printf("pipe read: filter %d data %lld\n", e.filter, static_cast<long long>(e.data));
  check("pipe read data is the bytes waiting", e.filter == kRead && e.data == 5);
  char drain[5];
  if (read(r[0], drain, sizeof drain) != 5) return 1;
  close(r[1]);
  bool eof = false;
  for (int i = 0; i < 4 && !eof; ++i) {
    e = wait_event();
    printf("pipe read after the writer: filter %d flags %#x data %lld\n", e.filter, e.flags,
           static_cast<long long>(e.data));
    if (e.filter == kRead && (e.flags & kEof)) eof = true;
  }
  check("pipe read reports EOF", eof);

  printf(g_failures ? "FAILED\n" : "done\n");
  return g_failures != 0;
}
