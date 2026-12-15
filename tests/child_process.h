#pragma once

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace wattdb::testing {

// Exit code of a child process whose work threw an exception.
inline constexpr int kChildThrew = 99;

// Runs `work` in a child process (a copy of this test process made by
// fork()) and waits for it to end. The child exits with the int that `work`
// returns, or with kChildThrew if it throws; it never returns into the test
// framework. `work` may also end the child itself, for example with SIGKILL.
// Returns the wait status: check it with WIFEXITED/WEXITSTATUS or
// WIFSIGNALED/WTERMSIG.
template <typename Work>
int run_in_child(Work work) {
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
  int status = 0;
  ::waitpid(pid, &status, 0);
  return status;
}

}  // namespace wattdb::testing
