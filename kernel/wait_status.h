// SPDX-License-Identifier: GPL-3.0-or-later

// Wait statuses and option bits between the host (Linux) and Darwin. XNU's sys/wait.h
// encodes an exited child as its code in the high byte, a signaled one as the signal in
// the low seven bits (0x80: core dumped), a stopped one as the stop signal in the high
// byte and 0x7f, and a continued one as W_STOPCODE(SIGCONT) - the same shape as a stop,
// with SIGCONT, which WIFCONTINUED tells apart from a real stop. The host's macros for
// exit and signal are the same, but it reports a continued child as 0xffff and numbers
// its signals differently, so wait4 translates both.
#pragma once

namespace idroid::proc {

int darwin_signal_to_linux(int sig);
int linux_signal_to_darwin(int sig);
// A host wait status as the status Darwin's wait4 returns.
int wait_status_to_darwin(int st);
// Darwin's wait4 option bits (WNOHANG 1, WUNTRACED 2, WCONTINUED 0x10) as the host's.
int wait_options_to_host(int options);

}  // namespace idroid::proc
