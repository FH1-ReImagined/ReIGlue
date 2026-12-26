// The guest poll's lock counter is already updated at dispatch (1800, FH1 #187).
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <cstdint>
#include <latch>
#include <memory>
#include <thread>
#include <vector>

#include <rex/input/input_system.h>

extern "C" uint64_t ForzaInputGetStateLockNs();

using namespace rex::input;
using namespace std::chrono_literals;
using rex::X_RESULT;

namespace {

struct EmptyAssignment final : DeviceAssignment {
  mutable std::latch ui_has_lock{1}, guest_ready{1};
  mutable uint64_t at_dispatch = 0;
  void OnDevicesChanged(const std::vector<DeviceInfo>&) override {}
  void DevicesForUser(uint32_t user, std::vector<DeviceId>&) const override {
    if (user == 1) {
      ui_has_lock.count_down();
      guest_ready.wait();
      std::this_thread::sleep_for(100ms);
      return;
    }
    at_dispatch = ForzaInputGetStateLockNs();
  }
};

}  // namespace

int main() {
  InputSystem input(nullptr);
  auto assignment = std::make_unique<EmptyAssignment>();
  const auto* probe = assignment.get();
  input.SetDeviceAssignment(std::move(assignment));

  const auto before = ForzaInputGetStateLockNs();
  std::thread guest([&] {
    X_INPUT_STATE state{};
    assert(ForzaInputGetStateLockNs() == 0);
    probe->ui_has_lock.wait();
    probe->guest_ready.count_down();
    assert(input.GetState(0, &state) == X_ERROR_DEVICE_NOT_CONNECTED);
    // Allow ample scheduling slack. The wait must already count at the first dispatch.
    assert(probe->at_dispatch >= 10'000'000);
    assert(ForzaInputGetStateLockNs() == probe->at_dispatch);

    const auto last = ForzaInputGetStateLockNs();
    assert(input.GetState(0, &state) == X_ERROR_DEVICE_NOT_CONNECTED);
    assert(ForzaInputGetStateLockNs() >= last);
  });
  X_INPUT_STATE state{};
  assert(input.GetStateForUI(1, &state) == X_ERROR_DEVICE_NOT_CONNECTED);
  guest.join();
  assert(ForzaInputGetStateLockNs() == before);
}
