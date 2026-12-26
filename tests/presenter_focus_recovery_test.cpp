// FH1 #480. A restore can find no area yet or fail to connect. Focus may be
// the only later event: no resize, second restore or expose. No GPU or display.
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>
#include <rex/ui/windowed_app_context.h>

#include <cstdio>
#include <cstdlib>
#include <memory>

#define CHECK(x)                                                                 \
  do {                                                                           \
    if (!(x)) {                                                                  \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

namespace {
using namespace rex::ui;

class Context final : public WindowedAppContext {
  void NotifyUILoopOfPendingFunctions() override {}
  void PlatformQuitFromUIThread() override {}
};

class FakeSurface final : public Surface {
 public:
  explicit FakeSurface(const bool& ready) : ready_(ready) {}
  TypeIndex GetType() const override { return kTypeIndex_XcbWindow; }
  bool GetSizeImpl(uint32_t& w, uint32_t& h) const override {
    w = ready_ ? 1280 : 0;
    h = ready_ ? 720 : 0;
    return true;
  }

 private:
  const bool& ready_;
};

class FakeWindow final : public Window {
 public:
  explicit FakeWindow(Context& context) : Window(context, "focus", 1280, 720) {}
  ~FakeWindow() override { EnterDestructor(); }
  void Focus(bool focused) {
    WindowDestructionReceiver receiver(this);
    OnFocusUpdate(focused, receiver);
  }
  void Restore() {
    WindowDestructionReceiver receiver(this);
    OnRestored(receiver);
  }
  void Pump() {
    for (int i = 0; pending && i < 5; ++i) {
      pending = false;
      OnPaint();
    }
    CHECK(!pending);
  }
  bool ready = true;
  bool pending = false;

 private:
  bool OpenImpl() override { return true; }
  void RequestCloseImpl() override {}
  std::unique_ptr<Surface> CreateSurfaceImpl(Surface::TypeFlags) override {
    return std::make_unique<FakeSurface>(ready);
  }
  void RequestPaintImpl() override { pending = true; }
};

class FakePresenter final : public Presenter {
 public:
  explicit FakePresenter(bool fifo) : Presenter(HostGpuLossCallback()), fifo_(fifo) {}
  Surface::TypeFlags GetSupportedSurfaceTypes() const override { return Surface::kTypeFlag_XcbWindow; }
  bool CaptureGuestOutput(RawImage&) override { return false; }
  void Frame() {
    RefreshGuestOutput(1280, 720, 16, 9, [](GuestOutputRefreshContext&) { return true; });
  }
  int attempts = 0, paints = 0;
  bool outdated = false;
  using Result = SurfacePaintConnectResult;
  Result result = Result::kSuccess;

 private:
  SurfacePaintConnectResult ConnectOrReconnectPaintingToSurfaceFromUIThread(
      Surface&, uint32_t, uint32_t, bool, bool& implicit) override {
    ++attempts;
    implicit = fifo_;
    return result;
  }
  void DisconnectPaintingFromSurfaceFromUIThreadImpl() override {}
  bool RefreshGuestOutputImpl(uint32_t, uint32_t, uint32_t,
                              std::function<bool(GuestOutputRefreshContext&)>, bool&) override {
    return true;
  }
  PaintResult PaintAndPresentImpl(bool) override {
    if (outdated) {
      return PaintResult::kNotPresentedConnectionOutdated;
    }
    ++paints;
    return PaintResult::kPresented;
  }
  bool fifo_;
};

void CheckRecovery(bool fifo, bool fail_restore) {
  Context context;
  FakePresenter presenter(fifo);
  FakeWindow window(context);
  window.SetPresenter(&presenter);
  CHECK(window.Open());
  window.Pump();
  const int before = presenter.paints;
  window.Focus(true);
  window.Focus(false);
  CHECK(presenter.attempts == 1 && presenter.paints == before && !window.pending);

  window.ready = false;
  presenter.outdated = true;
  presenter.Frame();
  window.Pump();
  presenter.outdated = false;
  window.ready = fail_restore;
  if (fail_restore) {
    presenter.result = FakePresenter::Result::kFailure;
  }
  window.Restore();
  window.Pump();
  CHECK(presenter.attempts == (fail_restore ? 2 : 1));
  presenter.result = FakePresenter::Result::kSuccess;
  window.ready = true;
  presenter.Frame();
  CHECK(!window.pending && presenter.paints == before);
  const int attempts = presenter.attempts;
  window.Focus(true);
  window.Pump();
  CHECK(presenter.attempts == attempts + 1 && presenter.paints == before + 1);
  window.Focus(false);
  window.Focus(true);
  CHECK(presenter.attempts == attempts + 1 && !window.pending);
  presenter.Frame();
  window.Pump();
  CHECK(presenter.paints == before + 2);
}

void CheckFailedFocus(bool unusable) {
  Context context;
  FakePresenter presenter(false);
  presenter.result = unusable ? FakePresenter::Result::kFailureSurfaceUnusable
                              : FakePresenter::Result::kFailure;
  FakeWindow window(context);
  window.SetPresenter(&presenter);
  CHECK(window.Open());
  CHECK(presenter.attempts == 1);
  window.Focus(true);
  window.Focus(true);  // duplicate focus, still unavailable
  presenter.Frame();
  CHECK(presenter.attempts == (unusable ? 1 : 2));
  CHECK(!window.pending && presenter.paints == 0);
}

void CheckMoveOnFocus(bool fifo) {
  Context context;
  FakePresenter presenter(fifo);
  FakeWindow source(context), target(context);
  presenter.result = FakePresenter::Result::kFailure;
  source.SetPresenter(&presenter);
  CHECK(source.Open() && target.Open());

  // Focus retries the connection before notifying listeners. A paint queued
  // for the source can't satisfy a request for the target.
  struct MoveOnFocus final : WindowListener {
    MoveOnFocus(Window& target, Presenter& presenter) : target_(target), presenter_(presenter) {}
    void OnGotFocus(UISetupEvent&) override { target_.SetPresenter(&presenter_); }
    Window& target_;
    Presenter& presenter_;
  } move(target, presenter);
  source.AddListener(&move);
  presenter.result = FakePresenter::Result::kSuccess;
  source.Focus(true);
  source.RemoveListener(&move);
  CHECK(source.pending && target.pending);
  source.Pump();
  CHECK(presenter.paints == 0);
  target.Pump();
  CHECK(presenter.paints == 1);
  presenter.Frame();
  target.Pump();
  CHECK(presenter.paints == 2);
}
}  // namespace

int main() {
  for (bool fifo : {false, true}) {
    CheckRecovery(fifo, false);
    CheckRecovery(fifo, true);
    CheckMoveOnFocus(fifo);
  }
  CheckFailedFocus(false);
  CheckFailedFocus(true);
  std::puts("presenter focus recovery: ok");
}
