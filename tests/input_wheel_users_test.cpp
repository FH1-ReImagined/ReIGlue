// InputSystem::WheelUsers (1370, FH1 #878): the users that have a wheel, also while another device
// of the same user was used last and GetCapabilities answers for that one.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <unordered_map>
#include <vector>

#include <rex/input/input_system.h>

extern "C" uint32_t ForzaInputWheelUsers();

using namespace rex::input;
using rex::X_RESULT;
using rex::X_STATUS;

namespace {

constexpr DeviceId kKeyboard = DeviceId(1), kWheel = DeviceId(2), kPad = DeviceId(3);

struct FakeDriver final : InputDriver {
  FakeDriver() : InputDriver(nullptr, 0) {}
  std::vector<DeviceInfo> devices;
  std::unordered_map<DeviceId, uint16_t> buttons;

  X_STATUS Setup() override { return X_STATUS_SUCCESS; }
  void EnumerateDevices(std::vector<DeviceInfo>& out) override { out = devices; }
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* state) override {
    *state = {};
    state->gamepad.buttons = buttons[id];
    return X_ERROR_SUCCESS;
  }
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t, X_INPUT_CAPABILITIES* caps) override {
    *caps = {};
    caps->sub_type = id == kWheel ? XINPUT_DEVSUBTYPE_WHEEL : XINPUT_DEVSUBTYPE_GAMEPAD;
    return X_ERROR_SUCCESS;
  }
  X_RESULT SetDeviceVibration(DeviceId, X_INPUT_VIBRATION*) override { return X_ERROR_SUCCESS; }
  X_RESULT GetDeviceKeystroke(DeviceId, uint32_t, X_INPUT_KEYSTROKE*) override {
    return X_ERROR_EMPTY;
  }
};

DeviceInfo Device(DeviceId id, bool synthetic = false) {
  DeviceInfo info;
  info.id = id;
  info.synthetic = synthetic;
  info.subtype = id == kWheel ? XINPUT_DEVSUBTYPE_WHEEL : XINPUT_DEVSUBTYPE_GAMEPAD;
  return info;
}

}  // namespace

int main() {
  assert(ForzaInputWheelUsers() == 0);  // no kernel state

  InputSystem input(nullptr);
  assert(input.WheelUsers() == 0);  // no assignment
  auto driver = std::make_unique<FakeDriver>();
  auto* raw = driver.get();
  input.AddDriver(std::move(driver));
  input.SetDeviceAssignment(std::make_unique<SlotAssignment>());
  X_INPUT_STATE state{};
  X_INPUT_CAPABILITIES caps{};
  const auto read = [&] { assert(input.GetState(0, &state) == X_ERROR_SUCCESS); };

  // The wheel is user 0's device together with the keyboard, the pad is user 1.
  raw->devices = {Device(kKeyboard, true), Device(kWheel), Device(kPad)};
  read();
  assert(input.WheelUsers() == 0b0001);

  // A key was pressed last: the capabilities are the keyboard's, the user still has the wheel.
  raw->buttons[kKeyboard] = X_INPUT_GAMEPAD_A;
  read();
  assert(input.GetCapabilities(0, 0, &caps) == X_ERROR_SUCCESS);
  assert(caps.sub_type == XINPUT_DEVSUBTYPE_GAMEPAD);
  assert(input.WheelUsers() == 0b0001);

  // Unplugged: user 0 stays connected through the keyboard, without a wheel.
  raw->devices = {Device(kKeyboard, true), Device(kPad)};
  read();
  assert(input.WheelUsers() == 0);

  // Plugged in after the pad took the first slot (a new input system hands them out afresh).
  InputSystem second(nullptr);
  auto other = std::make_unique<FakeDriver>();
  other->devices = {Device(kKeyboard, true), Device(kPad), Device(kWheel)};
  second.AddDriver(std::move(other));
  second.SetDeviceAssignment(std::make_unique<SlotAssignment>());
  assert(second.GetState(0, &state) == X_ERROR_SUCCESS);
  assert(second.WheelUsers() == 0b0010);

  std::puts("input wheel users: all checks passed");
  return 0;
}
