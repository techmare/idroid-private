// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the guest process table (kernel/proc.cpp): fork, and what wait4
// answers for an exited and a stopped child, with and without WNOWAIT. Built for
// Android (or, with no NDK, cross-built for arm64 Linux) and run on the host:
//   scripts/test-host.sh
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/darwin.h"
#include "../../kernel/mig.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/trap.h"

namespace idroid {

uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  abort();
}

// The kernel pieces proc.cpp calls that a host test does not bring.
struct ThreadHost;
ThreadHost* current_thread() { return nullptr; }

namespace darwin {
int err(int linux_errno) { return linux_errno; }
}

namespace ipc {
int task_create_for_spawn(int32_t, int) { return 0; }
void become_task(int) {}
void task_destroy(int) {}
uint32_t kobject_port(mig::Kobj, uint64_t) { return 0; }
}

namespace battery {
void before_fork() {}
void after_fork(bool) {}
}

namespace hostlink {
void battery_before_fork() {}
void battery_after_fork(bool) {}
void volume_before_fork() {}
void volume_after_fork(bool) {}
}

namespace threads {
void reset_after_fork() {}
}

namespace kevent {
void reset_after_fork() {}
}

namespace gpu {
void reset_after_fork() {}
}

namespace iosurface {
void reset_after_fork() {}
}

namespace iokit {
void reset_after_fork() {}
}

namespace trap {
void reset_sync_after_fork() {}
}

}  // namespace idroid

using namespace idroid;

// Darwin's wait status: bsd/sys/wait.h (WIFSTOPPED excludes SIGCONT 0x13).
static constexpr int kDarwinSIGCONT = 19;
static bool darwin_wifstopped(int st) { return (st & 0x7f) == 0x7f && ((st >> 8) & 0xff) != kDarwinSIGCONT; }
static int darwin_wtermsig(int st) { return st & 0x7f; }
static int darwin_wexitstatus(int st) { return (st >> 8) & 0xff; }

// Darwin's wait4 option bits.
static constexpr int kDarwinWNOHANG = 0x1, kDarwinWUNTRACED = 0x2, kDarwinWNOWAIT = 0x20;

static int g_failures = 0;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

static trap::Sys wait_child(trap::Ctx& ctx, int32_t pid, int* status, int options) {
  uint64_t a[4] = {static_cast<uint64_t>(static_cast<int64_t>(pid)),
                   reinterpret_cast<uint64_t>(status), static_cast<uint64_t>(options), 0};
  return proc::wait4(ctx, a);
}

int main() {
  shm::init();
  proc::init_first(static_cast<int32_t>(getpid()));
  trap::Ctx ctx{nullptr, nullptr};
  setvbuf(stdout, nullptr, _IONBF, 0);
  struct rlimit no_core = {0, 0};
  setrlimit(RLIMIT_CORE, &no_core);

  // 1. fork: the parent gets (pid, 0), the child (pid, 1) - libsyscall's __fork.s
  // tells them apart by x1, and the child zeroes x0 itself.
  trap::Sys r = proc::fork();
  if (r.err) {
    printf("FAIL fork: errno %d\n", r.err);
    return 1;
  }
  if (r.v1 == 1) _exit(7);
  const int32_t pid = static_cast<int32_t>(r.v0);
  check(pid > 0 && r.v1 == 0, "fork: the parent gets the child pid and x1 0");

  // 2. wait4 of it: its pid, its exit status in Darwin's encoding.
  int st = 0;
  trap::Sys w = wait_child(ctx, pid, &st, 0);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(pid), "wait4: the child's pid");
  check(w.err == 0 && darwin_wexitstatus(st) == 7 && (st & 0x7f) == 0, "wait4: exit 7");
  w = wait_child(ctx, pid, &st, 0);
  check(w.err == darwin::ECHILD_, "wait4 of a reaped child: ECHILD");

  // 3. a child killed by a signal: Darwin's number for it (SIGBUS is 7 on
  // Linux, 10 on Darwin) and WIFSIGNALED.
  r = proc::fork();
  if (r.err) return 1;
  if (r.v1 == 1) {
    raise(SIGBUS);
    _exit(0);
  }
  st = 0;
  w = wait_child(ctx, static_cast<int32_t>(r.v0), &st, 0);
  check(w.err == 0 && darwin_wtermsig(st) == 10 && (st & 0x7f) != 0 && (st & 0x7f) != 0x7f,
        "wait4: a child killed by SIGBUS is signal 10 (Darwin)");

  // 4. WNOWAIT: the child is reported but stays waitable (Darwin 0x20; waitpid
  // has no such option, waitid answers it).
  r = proc::fork();
  if (r.err) return 1;
  if (r.v1 == 1) _exit(5);
  const int32_t npid = static_cast<int32_t>(r.v0);
  st = 0;
  w = wait_child(ctx, npid, &st, kDarwinWNOWAIT);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(npid) && darwin_wexitstatus(st) == 5,
        "wait4 WNOWAIT: the child's exit 5");
  st = 0;
  w = wait_child(ctx, npid, &st, kDarwinWNOWAIT);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(npid) && darwin_wexitstatus(st) == 5,
        "wait4 WNOWAIT: still waitable");
  st = 0;
  w = wait_child(ctx, npid, &st, 0);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(npid) && darwin_wexitstatus(st) == 5,
        "wait4: then reaped");
  w = wait_child(ctx, npid, &st, 0);
  check(w.err == darwin::ECHILD_, "wait4: then ECHILD");

  // 4b. WNOWAIT with WUNTRACED: XNU marks a stopped child waited anyway
  // (P_LWAITED), so the stop is reported once and consumed.
  r = proc::fork();
  if (r.err) return 1;
  if (r.v1 == 1) {
    raise(SIGSTOP);
    pause();
    _exit(0);
  }
  const int32_t cpid = static_cast<int32_t>(r.v0);
  st = 0;
  w = wait_child(ctx, cpid, &st, kDarwinWNOWAIT | kDarwinWUNTRACED);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(cpid) && darwin_wifstopped(st),
        "wait4 WNOWAIT WUNTRACED: the child is stopped");
  w = wait_child(ctx, cpid, &st, kDarwinWUNTRACED | kDarwinWNOHANG);
  check(w.err == 0 && w.v0 == 0, "wait4: the stop was consumed");
  kill(proc::host_pid_of(cpid), SIGKILL);
  st = 0;
  w = wait_child(ctx, cpid, &st, 0);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(cpid), "wait4: the stopped child reaped");

  // 5. -1: any child.
  r = proc::fork();
  if (r.err) return 1;
  if (r.v1 == 1) _exit(3);
  st = 0;
  w = wait_child(ctx, -1, &st, 0);
  check(w.err == 0 && w.v0 == static_cast<uint64_t>(r.v0) && darwin_wexitstatus(st) == 3,
        "wait4(-1): the child's pid and exit 3");

  // 6. no children at all: WNOHANG still ECHILD, as XNU's nfound check comes first.
  w = wait_child(ctx, -1, &st, kDarwinWNOHANG);
  check(w.err == darwin::ECHILD_, "wait4 WNOHANG with no children: ECHILD");

  // 7. a pid that is no child of this process: ECHILD.
  w = wait_child(ctx, static_cast<int32_t>(getpid()) + 100000, &st, 0);
  check(w.err == darwin::ECHILD_, "wait4 of a process that is no child: ECHILD");

  printf(g_failures ? "FAILED (%d)\n" : "proctest: all ok\n", g_failures);
  return g_failures != 0;
}
