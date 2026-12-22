// Keyboard and mouse: a window close handled inside SDL's event watcher must
// not deadlock with the guest thread's mouse capture update (FH1 #1079).
//
// SDL holds its watcher list's lock while it calls event watchers, and every
// SDL_PushEvent waits for that lock. The fake app context's wakeup does the
// same with its own lock, which the test (the UI thread) holds while it runs
// the close path's OnLostFocus and OnClosing, as a close handled in a watcher
// does. The guest thread polls the driver, which queues a capture update and
// wakes the UI thread. With state_mutex_ held across that wakeup, OnLostFocus
// waits for the guest and the guest waits for the watcher: the wakeup gives up
// after a timeout here, so a regression fails instead of hanging.
#include <rex/cvar.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

using rex::input::DeviceId;
using rex::input::mnk::MnkInputDriver;
REXCVAR_DECLARE(bool, mnk_mode);
REXCVAR_DECLARE(bool, mnk_passthrough);
REXCVAR_DECLARE(bool, mnk_mouse);

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kWakeupTimeout = std::chrono::seconds(3);
constexpr auto kQuick = std::chrono::milliseconds(1000);
const DeviceId kMnkDevice = static_cast<DeviceId>(0x4D4E4B00);

class WatcherContext final : public rex::ui::WindowedAppContext {
public:
  // Held by the UI thread while it is "inside the watcher".
  std::timed_mutex watcher_lock;
  std::atomic<int> wakeups{0};
  std::atomic<bool> wakeup_timed_out{false};

  // Blocks until a wakeup has started (the guest is inside it).
  bool WaitForWakeup() {
    std::unique_lock lock(entered_mutex_);
    return entered_cv_.wait_for(lock, kWakeupTimeout,
                                [this] { return entered_; });
  }

protected:
  void NotifyUILoopOfPendingFunctions() override {
    {
      std::lock_guard lock(entered_mutex_);
      entered_ = true;
    }
    entered_cv_.notify_all();
    ++wakeups;
    // SDL_PushEvent: SDL_CallEventWatchers locks the watcher list.
    if (!watcher_lock.try_lock_for(kWakeupTimeout)) {
      wakeup_timed_out = true;
      return;
    }
    watcher_lock.unlock();
  }
  void PlatformQuitFromUIThread() override {}

private:
  std::mutex entered_mutex_;
  std::condition_variable entered_cv_;
  bool entered_ = false;
};

class FakeWindow final : public rex::ui::Window {
public:
  explicit FakeWindow(rex::ui::WindowedAppContext &context)
      : Window(context, "test", 640, 480) {}
  ~FakeWindow() override { EnterDestructor(); }

protected:
  bool OpenImpl() override { return true; }
  void RequestCloseImpl() override {}
  std::unique_ptr<rex::ui::Surface>
  CreateSurfaceImpl(rex::ui::Surface::TypeFlags) override {
    return nullptr;
  }
  void RequestPaintImpl() override {}
};

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// One close-path step under the watcher lock while the guest thread is inside
// the wakeup it queued from GetDeviceState.
template <typename Step>
void RunUnderWatcher(const char *name, bool step_detaches, Step step) {
  WatcherContext context;
  FakeWindow window(context);
  auto driver = std::make_unique<MnkInputDriver>(nullptr, 0);
  driver->OnWindowAvailable(&window);

  std::unique_lock watcher(context.watcher_lock);
  std::thread guest([&] {
    rex::input::X_INPUT_STATE state{};
    driver->GetDeviceState(kMnkDevice, &state);
  });
  const bool guest_in_wakeup = context.WaitForWakeup();
  const auto start = Clock::now();
  step(*driver, window);
  const auto took = Clock::now() - start;
  watcher.unlock();
  guest.join();

  std::printf(
      "%s: wakeups %d, step %lld ms, wakeup %s\n", name, context.wakeups.load(),
      static_cast<long long>(
          std::chrono::duration_cast<std::chrono::milliseconds>(took).count()),
      context.wakeup_timed_out ? "timed out (deadlock)" : "went through");
  Check(guest_in_wakeup,
        "the guest thread queued a capture update and woke the UI thread");
  Check(took < kQuick, "the close step did not wait for the guest thread");
  Check(!context.wakeup_timed_out,
        "the guest's wakeup did not wait for the close step");

  // What the UI loop would run next.
  context.ExecutePendingFunctionsFromUIThread();
  auto poll = [&] {
    rex::input::X_INPUT_STATE state{};
    driver->GetDeviceState(kMnkDevice, &state);
  };

  // The update that ran cleared the queued flag: the next poll posts again
  // while attached, and posts nothing once OnClosing has detached the driver.
  poll();
  const int after_run = step_detaches ? 1 : 2;
  Check(context.wakeups == after_run,
        "the update that ran cleared the queued flag");
  context.ExecutePendingFunctionsFromUIThread();

  // Attached again (after OnClosing, or over the window still attached), the
  // next poll posts a new update.
  driver->OnWindowAvailable(&window);
  poll();
  Check(context.wakeups == after_run + 1,
        "a poll after attaching again posts a new update");
  context.ExecutePendingFunctionsFromUIThread();
  driver.reset();
}

} // namespace

int main() {
  REXCVAR_SET(mnk_mode, true);
  REXCVAR_SET(mnk_passthrough, false);
  REXCVAR_SET(mnk_mouse, true);
  rex::input::mnk::SetMouseLookActive(true);

  RunUnderWatcher("OnLostFocus", false,
                  [](MnkInputDriver &driver, FakeWindow &window) {
                    rex::ui::UISetupEvent e(&window);
                    driver.OnLostFocus(e);
                  });
  RunUnderWatcher("OnClosing", true,
                  [](MnkInputDriver &driver, FakeWindow &window) {
                    rex::ui::UIEvent e(&window);
                    driver.OnClosing(e);
                  });

  if (failures) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::puts("mnk close deadlock: OK");
  return 0;
}
