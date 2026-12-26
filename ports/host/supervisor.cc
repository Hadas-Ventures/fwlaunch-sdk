#include <execinfo.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>

#include "fwlaunch/crash.h"
#include "internal.h"
#include "pw_tokenizer/tokenize.h"

namespace fwlaunch::host {

SharedMemory* shared = nullptr;

namespace {

constexpr int kRestartCode = 75;
volatile pid_t child = 0;

void OnFault(int number) {
  uint32_t reason = PW_TOKENIZE_STRING_EXPR("Fault");
  if (number == SIGSEGV) reason = PW_TOKENIZE_STRING_EXPR("Invalid memory access");
  if (number == SIGABRT) reason = PW_TOKENIZE_STRING_EXPR("Aborted");
  uint64_t frames[crash::kMaxFrames];
  crash::Record(reason, pw::span<const uint64_t>(frames, port().Backtrace(frames)));
  signal(number, SIG_DFL);
  raise(number);
}

}  // namespace

void Fail(const std::string& message) {
  std::fprintf(stderr, "%s\n", message.c_str());
  std::_Exit(2);
}

void HostPort::Restart(bool crashed) {
  std::fflush(stdout);  // Not every stream: one waiting for input would block here.
  if (crashed) std::abort();
  std::_Exit(kRestartCode);
}

std::string ImageValue(const std::string& name) {
  return port().slots().Header(port().slots().active, name);
}

bool ColdStart() { return shared->reason == StartReason::kPowerOn; }

int RunDevice(const Config& config, const std::function<int()>& firmware) {
  void* memory = mmap(nullptr, sizeof(SharedMemory), PROT_READ | PROT_WRITE,
                      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED) Fail("Out of memory");
  shared = new (memory) SharedMemory;
  // Stopping the supervisor stops the device.
  for (int number : {SIGTERM, SIGINT}) {
    signal(number, [](int stop) {
      if (child > 0) kill(child, SIGKILL);
      std::_Exit(128 + stop);
    });
  }
  while (true) {
    const pid_t parent = getpid();
    child = fork();
    if (child < 0) Fail("Cannot start a process");
    if (child == 0) {
      signal(SIGTERM, SIG_DFL);
      signal(SIGINT, SIG_DFL);
      prctl(PR_SET_PDEATHSIG, SIGKILL);
      if (getppid() != parent) std::_Exit(1);
      port().Init(config);
      void* warm_up[1];
      backtrace(warm_up, 1);  // Its first call allocates, which a fault handler may not.
      for (int number : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) signal(number, OnFault);
      std::exit(firmware());
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == kRestartCode) {
      shared->reason = StartReason::kRequested;
    } else if (WIFSIGNALED(status)) {
      std::fprintf(stderr, "[host] crashed with signal %d\n", WTERMSIG(status));
      shared->reason = StartReason::kCrash;
    } else {
      return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    }
    usleep(200'000);
  }
}

}  // namespace fwlaunch::host
