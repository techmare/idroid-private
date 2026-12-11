// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of kqueue/kevent (kernel/kevent.cpp): EVFILT_READ and EVFILT_WRITE on a
// regular file are XNU's vnode filter (vfs_vnops.c), which epoll cannot watch: READ is
// ready while the file pointer is not at the end of file, with data the offset to the
// end (negative past it), and WRITE is always ready, with data 1. Registering them used
// to succeed and then never fire.
//   scripts/test-host.sh
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/commpage.h"
#include "../../kernel/darwin.h"
#include "../../kernel/kevent.h"
#include "../../kernel/lock.h"
#include "../../kernel/log.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/threads.h"
#include "../../kernel/trap.h"

// The kernel services kevent.cpp uses that this test does not exercise.
namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  abort();
}

namespace commpage {
// The kernel clock, in nanoseconds: kevent converts to ticks and back with the same
// timebase, so a timer waits the period it was given.
uint64_t absolute_time() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000 + static_cast<uint64_t>(ts.tv_nsec);
}
}  // namespace commpage

namespace ipc {
void set_ready_hook(uint32_t, void (*)(uint64_t), uint64_t) {}
void clear_ready_hook(uint32_t) {}
bool peek(uint32_t, uint32_t*, uint32_t*) { return false; }
uint64_t receive_into(uint32_t, uint64_t, uint64_t, uint32_t, uint32_t*) { return 0; }
}  // namespace ipc

namespace proc {
int32_t self_pid() { return 1; }
std::atomic<uint32_t>* events_word() { return nullptr; }
bool event_state(int32_t, uint32_t*, uint32_t*, bool*, int32_t*) { return false; }
bool poll_children() { return false; }
}  // namespace proc

namespace shm {
bool wait(std::atomic<uint32_t>*, uint32_t, int64_t) { return false; }
}  // namespace shm

namespace threads {
void kevent_request(bool) {}
void workloop_request(uint64_t, int32_t) {}
}  // namespace threads

namespace iokit {
int g_disk_fd = -1;  // the test: this descriptor is a disk image
bool fd_is_disk(int fd, struct stat* st, uint32_t*) {
  if (fd != g_disk_fd) return false;
  return fstat(fd, st) == 0;
}
}  // namespace iokit

struct ThreadHost;
ThreadHost* current_thread() { return nullptr; }
int create_host_thread(pthread_t* t, const pthread_attr_t* attr, void* (*main)(void*), void* arg) {
  return pthread_create(t, attr, main, arg);
}
}  // namespace idroid

using namespace idroid;

// Darwin's struct kevent: ident, filter, flags, fflags, data, udata.
struct Ev {
  uint64_t ident;
  int16_t filter;
  uint16_t flags;
  uint32_t fflags;
  int64_t data;
  uint64_t udata;
};
static_assert(sizeof(Ev) == 32);

enum : int16_t { kRead = -1, kWrite = -2 };
enum : uint16_t { kAdd = 0x1, kDelete = 0x2, kError = 0x4000 };

static int failures;
static int kq;

static void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

// kevent(kq, changes, nchanges, events, nevents, timeout).
static int kev(const Ev* changes, int nchanges, Ev* events, int nevents,
               const struct timespec* timeout) {
  uint64_t a[6] = {static_cast<uint64_t>(kq),
                   static_cast<uint64_t>(reinterpret_cast<uintptr_t>(changes)),
                   static_cast<uint64_t>(nchanges),
                   static_cast<uint64_t>(reinterpret_cast<uintptr_t>(events)),
                   static_cast<uint64_t>(nevents),
                   static_cast<uint64_t>(reinterpret_cast<uintptr_t>(timeout))};
  trap::Ctx c{};
  trap::Sys r = kevent::kevent(c, 363, a);
  if (r.err) {
    errno = r.err;
    return -1;
  }
  return static_cast<int>(r.v0);
}

int main() {
  trap::Sys q = kevent::kqueue_create();
  if (q.err) {
    fprintf(stderr, "kqueue: errno %d\n", q.err);
    return 1;
  }
  kq = static_cast<int>(q.v0);

  const char* tmp = getenv("TMPDIR");
  if (!tmp || !*tmp) tmp = access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp";
  char path[256];
  snprintf(path, sizeof path, "%s/keventtest.XXXXXX", tmp);
  int fd = mkstemp(path);
  if (fd < 0) {
    perror("mkstemp");
    return 1;
  }
  unlink(path);
  if (write(fd, "hello world", 11) != 11) {
    perror("write");
    return 1;
  }
  lseek(fd, 0, SEEK_SET);

  struct timespec now = {0, 0};
  Ev ch{}, ev[4];
  int n;

  // A disk image (/dev/disk0s1 is a host regular file) is a block device to the guest,
  // which the vnode filter does not serve: no readiness event for it.
  char dpath[256];
  snprintf(dpath, sizeof dpath, "%s/keventdisk.XXXXXX", tmp);
  int disk = mkstemp(dpath);
  if (disk < 0) {
    perror("mkstemp disk");
    return 1;
  }
  unlink(dpath);
  check(write(disk, "disk", 4) == 4, "write the disk image");
  lseek(disk, 0, SEEK_SET);
  iokit::g_disk_fd = disk;
  ch = {};
  ch.ident = static_cast<uint64_t>(disk);
  ch.filter = kRead;
  ch.flags = kAdd;
  n = kev(&ch, 1, ev, 4, &now);
  check(n == 0, "EVFILT_READ on a disk image: no vnode event");
  close(disk);
  ch = {};

  // A file with data at the offset: EVFILT_READ is ready, data is the offset to the end.
  ch.ident = static_cast<uint64_t>(fd);
  ch.filter = kRead;
  ch.flags = kAdd;
  n = kev(&ch, 1, ev, 4, &now);
  check(n == 1 && ev[0].filter == kRead && ev[0].data == 11,
        "EVFILT_READ at offset 0: one event, data 11");

  // Reading moves the pointer: the filter is run again when the event is retrieved.
  char buf[8];
  check(read(fd, buf, 5) == 5, "read 5");
  n = kev(nullptr, 0, ev, 4, &now);
  check(n == 1 && ev[0].data == 6, "EVFILT_READ at offset 5: data 6");

  // Past the end the offset to it is negative and the filter is still ready (data != 0).
  lseek(fd, 20, SEEK_SET);
  n = kev(nullptr, 0, ev, 4, &now);
  check(n == 1 && ev[0].data == -9, "EVFILT_READ past the end: data -9");

  // At the end nothing is ready.
  lseek(fd, 11, SEEK_SET);
  n = kev(nullptr, 0, ev, 4, &now);
  check(n == 0, "EVFILT_READ at the end: no event");

  // The file grows: the filter is run on retrieval and the event comes back.
  check(write(fd, "more", 4) == 4, "append 4");
  lseek(fd, 11, SEEK_SET);  // the write moved the pointer to the new end
  n = kev(nullptr, 0, ev, 4, &now);
  check(n == 1 && ev[0].data == 4, "EVFILT_READ after the append: data 4");

  // Exactly 4 GiB to the end: FIONREAD's 32-bit int answered 0 there, losing the event.
  check(ftruncate(fd, 4ll << 30) == 0, "make a 4 GiB sparse file");
  lseek(fd, 0, SEEK_SET);
  n = kev(nullptr, 0, ev, 4, &now);
  check(n == 1 && ev[0].data == (4ll << 30), "EVFILT_READ with 4 GiB to the end: data 4 GiB");

  // EVFILT_WRITE on a regular file is always ready, with data 1: the man page says the
  // filter is not supported for vnodes, but XNU's vn_kqfilter takes a regular vnode and
  // vnode_writable_space_count answers 1 for it.
  ch = {};
  ch.ident = static_cast<uint64_t>(fd);
  ch.filter = kWrite;
  ch.flags = kAdd;
  n = kev(&ch, 1, ev, 4, &now);
  bool wrote = false;
  for (int i = 0; i < n; ++i) wrote = wrote || (ev[i].filter == kWrite && ev[i].data == 1);
  check(wrote, "EVFILT_WRITE: an event, data 1");

  // EV_DELETE of the read knote: no error. A pending write event may come back with it.
  ch = {};
  ch.ident = static_cast<uint64_t>(fd);
  ch.filter = kRead;
  ch.flags = kDelete;
  n = kev(&ch, 1, ev, 4, &now);
  check(n >= 0 && !(n > 0 && (ev[0].flags & kError)), "EV_DELETE");
  n = kev(&ch, 1, ev, 4, &now);
  check(n == 1 && (ev[0].flags & kError) && ev[0].data == darwin::ENOENT_,
        "EV_DELETE again: EV_ERROR ENOENT");

  close(fd);
  if (failures) {
    fprintf(stderr, "keventtest: %d failed\n", failures);
    return 1;
  }
  printf("keventtest: all ok\n");
  return 0;
}
