#pragma once

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace wattdb::testing {

// Exit code of a child process whose work threw an exception.
inline constexpr int kChildThrew = 99;

// Starts `work` in a child process (a copy of this test process made by
// fork()) and returns the child's process id without waiting. The child exits
// with the int that `work` returns, or with kChildThrew if it throws; it never
// returns into the test framework. `work` may also end the child itself, for
// example with SIGKILL.
template <typename Work>
pid_t start_child(Work work) {
  const pid_t pid = ::fork();
  if (pid < 0) {
    throw std::system_error(errno, std::generic_category(), "fork");
  }
  if (pid == 0) {
    int code = kChildThrew;
    try {
      code = work();
    } catch (...) {
      code = kChildThrew;
    }
    // WHY: _exit ends the child at once. A normal exit would run the test
    // framework's shutdown code a second time, in the copy.
    ::_exit(code);
  }
  return pid;
}

// Waits until child `pid` has ended and returns its wait status: check it
// with WIFEXITED/WEXITSTATUS or WIFSIGNALED/WTERMSIG.
inline int wait_for_child(pid_t pid) {
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      throw std::system_error(errno, std::generic_category(), "waitpid");
    }
  }
  return status;
}

// Runs `work` in a child process (see start_child) and waits for it to end.
// Returns the wait status.
template <typename Work>
int run_in_child(Work work) {
  return wait_for_child(start_child(work));
}

}  // namespace wattdb::testing
