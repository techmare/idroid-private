// SPDX-License-Identifier: GPL-3.0-or-later

#include "wait_status.h"

#include <signal.h>
#include <sys/wait.h>

namespace idroid::proc {
namespace {

const int kSigMap[][2] = {  // Darwin, Linux (those that differ)
    {7, 0} /*SIGEMT*/, {10, SIGBUS}, {12, SIGSYS}, {16, SIGURG}, {17, SIGSTOP}, {18, SIGTSTP},
    {19, SIGCONT}, {20, SIGCHLD}, {23, SIGIO}, {29, 0} /*SIGINFO*/, {30, SIGUSR1}, {31, SIGUSR2},
    {21, SIGTTIN}, {22, SIGTTOU}, {24, SIGXCPU}, {25, SIGXFSZ}, {26, SIGVTALRM}, {27, SIGPROF},
    {28, SIGWINCH}};

}  // namespace

int darwin_signal_to_linux(int sig) {
  for (auto& m : kSigMap)
    if (m[0] == sig) return m[1];
  return sig;
}

int linux_signal_to_darwin(int sig) {
  for (auto& m : kSigMap)
    if (m[1] == sig && m[1]) return m[0];
  return sig;
}

int wait_status_to_darwin(int st) {
  // The host's 0xffff (WIFCONTINUED, which some libcs hide): Darwin reports it as a
  // stop by SIGCONT, W_STOPCODE(SIGCONT), and WIFCONTINUED is what tells that from a
  // real stop. Passing 0xffff on would read as a stop by signal 255 instead.
  if (st == 0xffff) return (linux_signal_to_darwin(SIGCONT) << 8) | 0x7f;
  if (WIFSIGNALED(st)) return (st & ~0x7f) | (linux_signal_to_darwin(WTERMSIG(st)) & 0x7f);
  if (WIFSTOPPED(st)) return (linux_signal_to_darwin(WSTOPSIG(st)) << 8) | 0x7f;
  return st;
}

int wait_options_to_host(int options) {
  // Darwin's WNOHANG and WUNTRACED are the host's. Its WCONTINUED is 0x10, where the
  // host's is 8 - and the host's WSTOPPED is 2, Darwin's WUNTRACED - so the bits are
  // translated one by one, not passed through.
  int host = options & (WNOHANG | WUNTRACED);
  if (options & 0x10) host |= WCONTINUED;
  return host;
}

}  // namespace idroid::proc
