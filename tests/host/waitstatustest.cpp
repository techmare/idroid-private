// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of wait_status_to_darwin and wait_options_to_host (kernel/wait_status.cpp):
// Darwin's wait4 encodes an exited child as its code in the high byte, a signaled one
// as the signal in the low seven bits (0x80: core dumped), a stopped one as the stop
// signal in the high byte and 0x7f, and a continued one as W_STOPCODE(SIGCONT), which
// WIFCONTINUED tells apart from a stop. The host reports a continued child as 0xffff,
// which passed through decoded as a stop by signal 255, and Darwin's WCONTINUED (0x10)
// was dropped from wait4's options because the host's is 8 (its WSTOPPED is 2).
//   scripts/test-host.sh
#include <signal.h>
#include <sys/wait.h>

#include <cstdio>

#include "../../kernel/wait_status.h"

using namespace idroid::proc;

// Darwin's encoding, as XNU's sys/wait.h defines it (the host's macros of the same
// names cannot be redefined, so these are the same tests under their own names).
namespace darwin {
constexpr int nohang = 0x1, untraced = 0x2, continued = 0x10;
constexpr int status(int x) { return x & 0177; }
constexpr int stopsig(int x) { return x >> 8; }
constexpr int ifexited(int x) { return status(x) == 0; }
constexpr int ifsignaled(int x) { return status(x) != 0177 && status(x) != 0; }
constexpr int ifstopped(int x) { return status(x) == 0177 && stopsig(x) != 0x13; }
constexpr int ifcontinued(int x) { return status(x) == 0177 && stopsig(x) == 0x13; }
constexpr int termsig(int x) { return status(x); }
constexpr int exitstatus(int x) { return (x >> 8) & 0xff; }
constexpr int stopcode(int sig) { return (sig << 8) | 0177; }
}  // namespace darwin

static int failures;

static void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  }
}

static void eq(int got, int want, const char* what) {
  if (got != want) {
    fprintf(stderr, "FAIL %s: got %#x, want %#x\n", what, got, want);
    ++failures;
  }
}

int main() {
  // Exited: the code is kept, and reads back as WIFEXITED.
  eq(wait_status_to_darwin(0), 0, "exit 0");
  eq(wait_status_to_darwin(7 << 8), 7 << 8, "exit 7");
  check(darwin::ifexited(wait_status_to_darwin(7 << 8)), "exit is WIFEXITED");
  eq(darwin::exitstatus(wait_status_to_darwin(7 << 8)), 7, "exit code");

  // Signaled: the signal is renumbered for Darwin, and the core dump bit is kept.
  eq(wait_status_to_darwin(SIGKILL), SIGKILL, "killed");
  check(darwin::ifsignaled(wait_status_to_darwin(SIGKILL)), "killed is WIFSIGNALED");
  eq(darwin::termsig(wait_status_to_darwin(SIGKILL)), SIGKILL, "killed signal");
  eq(wait_status_to_darwin(SIGBUS), 10, "SIGBUS is Darwin 10");
  eq(wait_status_to_darwin(SIGSEGV | 0x80), SIGSEGV | 0x80, "core dumped");

  // Stopped: the stop signal is renumbered too (Linux SIGTSTP 20 is Darwin 18), and it
  // is not WIFCONTINUED.
  int stopped = wait_status_to_darwin((SIGTSTP << 8) | 0x7f);
  eq(stopped, (18 << 8) | 0x7f, "stopped SIGTSTP");
  check(darwin::ifstopped(stopped), "stopped is WIFSTOPPED");
  check(!darwin::ifcontinued(stopped), "stopped is not continued");
  eq(darwin::stopsig(stopped), 18, "stop signal");

  // Continued: the host's 0xffff is Darwin's W_STOPCODE(SIGCONT), not a raw 0xffff.
  int cont = wait_status_to_darwin(0xffff);
  eq(cont, darwin::stopcode(19), "continued is W_STOPCODE(SIGCONT)");
  check(darwin::ifcontinued(cont), "continued is WIFCONTINUED");
  check(!darwin::ifstopped(cont), "continued is not a stop");
  check(!darwin::ifsignaled(cont), "continued is not signaled");

  // Options: Darwin's WCONTINUED reaches the host as its WCONTINUED, not its WSTOPPED.
  eq(wait_options_to_host(0), 0, "no options");
  eq(wait_options_to_host(darwin::nohang | darwin::untraced), WNOHANG | WUNTRACED,
     "nohang|untraced");
  eq(wait_options_to_host(darwin::continued), WCONTINUED, "continued option");
  eq(wait_options_to_host(darwin::continued) & WSTOPPED, 0, "continued is not a stop option");
  eq(wait_options_to_host(darwin::nohang | darwin::untraced | darwin::continued),
     WNOHANG | WUNTRACED | WCONTINUED, "all wait4 options");

  if (failures) {
    fprintf(stderr, "waitstatustest: %d failure(s)\n", failures);
    return 1;
  }
  printf("waitstatustest: ok\n");
  return 0;
}
