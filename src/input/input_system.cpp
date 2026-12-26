/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <rex/dbg.h>
#include <rex/input/device_assignment.h>
#include <rex/input/flags.h>
#include <rex/input/input_driver.h>
#include <rex/input/input_system.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/input/nop/nop_input_driver.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/input/wheel/wheel_input_driver.h>
#include <rex/input/state_merge.h>
#include <rex/input/xinput/xinput_input_driver.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/runtime.h>

REXCVAR_DEFINE_STRING(input_backend, "sdl", "Input", "Input backend: sdl, xinput")
    .allowed({"sdl", "xinput"});

REXCVAR_DEFINE_BOOL(guide_button, false, "Input", "Enable guide button pass-through");

REXCVAR_DEFINE_BOOL(vibration, true, "Input", "Enable controller vibration");

REXCVAR_DEFINE_DOUBLE(left_stick_deadzone_percentage, 0.0, "Input",
                      "Deadzone applied to the left stick, as a fraction of its range")
    .range(0.0, 1.0);
REXCVAR_DEFINE_DOUBLE(right_stick_deadzone_percentage, 0.0, "Input",
                      "Deadzone applied to the right stick, as a fraction of its range")
    .range(0.0, 1.0);
namespace rex::input {

namespace {

// Synthetic devices are parked past every physical ordinal so they cannot push
// a real pad off guest user 0. SlotAssignment routes them by their synthetic
// flag and never reads this value.
constexpr uint32_t kSyntheticOrdinal = UINT32_MAX;

// 0399: only loss of the physical device last used by a guest user counts. Keyboard/NOP
// emulation may keep the merged connected-user mask set after that controller is gone.
std::array<std::atomic<uint32_t>, kMaxGuestUsers> physical_disconnects{};

// XN_SYS_INPUTDEVICESCHANGED
constexpr uint32_t kXNotificationSystemInputDevicesChanged = 0x00000012;

// 0425: InputSystem synchronization (#590, #420). The guest main thread polls GetStateForUI
// concurrently with the simulation/physics thread calling SetTriggerRumble. A recursive mutex
// keyed by InputSystem pointer synchronizes all access to device lists, drivers and assignments
// without altering class layout in public headers.
struct InputSystemSync {
  std::recursive_mutex mutex;
};

std::mutex g_input_systems_mutex;
std::unordered_map<const InputSystem*, std::unique_ptr<InputSystemSync>> g_input_systems;

// 1800: the guest timer samples this thread's counter around an SDK read (FH1 #187).
// Count the initial acquisition only. Recursive calls and device I/O stay outside it.
thread_local uint64_t get_state_lock_ns = 0;

std::unique_lock<std::recursive_mutex> LockInputSystem(const InputSystem* system) {
  InputSystemSync* sync = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_input_systems_mutex);
    auto& ptr = g_input_systems[system];
    if (!ptr) {
      ptr = std::make_unique<InputSystemSync>();
    }
    sync = ptr.get();
  }
  return std::unique_lock<std::recursive_mutex>(sync->mutex);
}

void UnregisterInputSystem(const InputSystem* system) {
  std::lock_guard<std::mutex> lock(g_input_systems_mutex);
  g_input_systems.erase(system);
}

}  // namespace

InputSystem::InputSystem(rex::ui::Window* window) : window_(window) {}

InputSystem::~InputSystem() {
  UnregisterInputSystem(this);
}

X_STATUS InputSystem::Setup() {
  return X_STATUS_SUCCESS;
}

void InputSystem::Shutdown() {
  auto lock = LockInputSystem(this);
  // device_owners_ holds raw driver pointers.
  devices_.clear();
  device_owners_.clear();
  drivers_.clear();
}

void InputSystem::AddDriver(std::unique_ptr<InputDriver> driver) {
  auto lock = LockInputSystem(this);
  drivers_.push_back(std::move(driver));
}

void InputSystem::AttachWindow(rex::ui::Window* window) {
  auto lock = LockInputSystem(this);
  window_ = window;
  for (auto& driver : drivers_) {
    driver->OnWindowAvailable(window);
  }
}

void InputSystem::SetActiveCallback(std::function<bool()> callback) {
  auto lock = LockInputSystem(this);
  for (auto& driver : drivers_) {
    driver->set_is_active_callback(callback);
  }
}

void InputSystem::SetDeviceAssignment(std::unique_ptr<DeviceAssignment> assignment) {
  auto lock = LockInputSystem(this);
  assignment_ = std::move(assignment);
  if (assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
}

void InputSystem::RefreshDevices() {
  auto lock = LockInputSystem(this);
  std::vector<DeviceInfo> seen;
  std::vector<InputDriver*> owners;
  std::vector<DeviceInfo> enumerated;
  for (auto& driver : drivers_) {
    enumerated.clear();
    driver->EnumerateDevices(enumerated);
    for (auto& info : enumerated) {
      seen.push_back(info);
      owners.push_back(driver.get());
    }
  }

  // Carry forward ordinals already handed out, so a device keeps its guest user
  // when another pad is unplugged.
  bool changed = seen.size() != devices_.size();
  std::vector<bool> fresh(seen.size(), false);
  for (size_t i = 0; i < seen.size(); i++) {
    auto existing = std::find_if(devices_.begin(), devices_.end(),
                                 [&](const DeviceInfo& d) { return d.id == seen[i].id; });
    if (existing != devices_.end()) {
      seen[i].ordinal = existing->ordinal;
      continue;
    }
    fresh[i] = true;
    changed = true;
  }

  // Runs after the carry-forward pass so a new device cannot take an ordinal a
  // live one is still holding. Lowest free rather than a growing counter,
  // because a reconnected pad arrives as a new device and would otherwise walk
  // off the end of the guest users.
  for (size_t i = 0; i < seen.size(); i++) {
    if (!fresh[i]) {
      continue;
    }
    // Only physical devices consume an ordinal, so the first pad to connect is
    // guest user 0 however many synthetic devices enumerated ahead of it.
    if (seen[i].synthetic) {
      seen[i].ordinal = kSyntheticOrdinal;
      fresh[i] = false;
      continue;
    }
    auto taken = [&](uint32_t candidate) {
      for (size_t j = 0; j < seen.size(); j++) {
        if (!fresh[j] && !seen[j].synthetic && seen[j].ordinal == candidate) {
          return true;
        }
      }
      return false;
    };
    uint32_t ordinal = 0;
    while (taken(ordinal)) {
      ordinal++;
    }
    seen[i].ordinal = ordinal;
    fresh[i] = false;
  }

  for (const auto& old : devices_) {
    if (std::none_of(seen.begin(), seen.end(),
                     [&](const DeviceInfo& d) { return d.id == old.id; })) {
      if (!old.synthetic) {
        for (uint32_t user = 0; user < kMaxGuestUsers; ++user) {
          if (active_devices_.Active(user) == old.id) {
            physical_disconnects[user].fetch_add(1, std::memory_order_relaxed);
          }
        }
      }
      active_devices_.Forget(old.id);
      changed = true;
    }
  }

  if (!changed) {
    return;
  }

  std::vector<size_t> order(seen.size());
  for (size_t i = 0; i < order.size(); i++) {
    order[i] = i;
  }
  // Stable: synthetic devices share one ordinal, and their relative order
  // decides which answers GetCapabilities when no pad is attached.
  std::stable_sort(order.begin(), order.end(),
                   [&](size_t a, size_t b) { return seen[a].ordinal < seen[b].ordinal; });

  devices_.clear();
  device_owners_.clear();
  for (size_t i : order) {
    devices_.push_back(seen[i]);
    device_owners_.push_back(owners[i]);
  }

  if (changed && assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
}

InputDriver* InputSystem::DriverForDevice(DeviceId id) {
  auto lock = LockInputSystem(this);
  for (size_t i = 0; i < devices_.size(); i++) {
    if (devices_[i].id == id) {
      return device_owners_[i];
    }
  }
  return nullptr;
}

std::optional<DeviceInfo> InputSystem::DeviceInfoFor(DeviceId id) const {
  auto lock = LockInputSystem(this);
  for (const auto& device : devices_) {
    if (device.id == id) {
      return device;
    }
  }
  return std::nullopt;
}

// The caller holds the input system's lock (GetStateForUI, once per device and poll;
// UpdateConnectedUser).
bool InputSystem::IsWheel(DeviceId id) const {
  for (const auto& device : devices_) {
    if (device.id == id) {
      return device.subtype == XINPUT_DEVSUBTYPE_WHEEL;
    }
  }
  return false;
}

uint32_t InputSystem::WheelUsers() const {
  auto lock = LockInputSystem(this);
  uint32_t users = 0;
  if (!assignment_) {
    return users;
  }
  std::vector<DeviceId> ids;
  for (uint32_t user = 0; user < kMaxGuestUsers; ++user) {
    ids.clear();
    assignment_->DevicesForUser(user, ids);
    if (std::any_of(ids.begin(), ids.end(), [this](DeviceId id) { return IsWheel(id); })) {
      users |= 1u << user;
    }
  }
  return users;
}

DeviceId InputSystem::ChooseDeviceForUser(uint32_t user_index) const {
  auto lock = LockInputSystem(this);
  if (!assignment_) {
    return DeviceId::kInvalid;
  }
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);
  if (ids.empty()) {
    return DeviceId::kInvalid;
  }
  // Prefer the pad in hand, so button glyphs follow it rather than whichever
  // device enumerated first.
  DeviceId chosen = active_devices_.Active(user_index);
  if (std::find(ids.begin(), ids.end(), chosen) == ids.end()) {
    chosen = ids.front();
  }
  return chosen;
}

X_RESULT InputSystem::GetCapabilities(uint32_t user_index, uint32_t flags,
                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");
  if (!out_caps) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  auto lock = LockInputSystem(this);
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  DeviceId chosen = ChooseDeviceForUser(user_index);
  auto* driver = DriverForDevice(chosen);
  if (!driver) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return driver->GetDeviceCapabilities(chosen, flags, out_caps);
}

void InputSystem::UpdateConnectedUser(uint32_t user_index, bool connected) {
  auto lock = LockInputSystem(this);
  if (user_index >= kMaxGuestUsers || connected_users_.test(user_index) == connected) {
    return;
  }
  connected_users_.set(user_index, connected);
  if (connected) {
    REXLOG_INFO("New controller connected to slot {}.", user_index);
  } else {
    REXLOG_INFO("Controller disconnected from slot {}.", user_index);
  }

  // Titles poll capabilities off this rather than every frame, so without it
  // a pad plugged in mid-game is never noticed.
  if (auto* kernel_state = REX_KERNEL_STATE()) {
    kernel_state->BroadcastNotification(kXNotificationSystemInputDevicesChanged, 0);
  }

  if (!connected) {
    user_max_joystick_value_[user_index] = {};
    consumed_buttons_[user_index] = 0;
    return;
  }

  // Deadzone percentages scale against the device's own range: a pad's, as the deadzones are
  // only for pads (a wheel's capabilities report its shifter's gears, not a stick range).
  DeviceId chosen = ChooseDeviceForUser(user_index);
  if (IsWheel(chosen)) {
    std::vector<DeviceId> ids;
    assignment_->DevicesForUser(user_index, ids);
    for (DeviceId id : ids) {
      if (!IsWheel(id)) {
        chosen = id;
        break;
      }
    }
  }
  auto* driver = DriverForDevice(chosen);
  if (!driver) {
    return;
  }
  X_INPUT_CAPABILITIES caps = {};
  if (driver->GetDeviceCapabilities(chosen, 0, &caps) != X_ERROR_SUCCESS) {
    return;
  }
  user_max_joystick_value_[user_index] = {{caps.gamepad.thumb_lx, caps.gamepad.thumb_ly},
                                          {caps.gamepad.thumb_rx, caps.gamepad.thumb_ry}};
}

X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  const auto start = std::chrono::steady_clock::now();
  auto lock = LockInputSystem(this);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  get_state_lock_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();

  // A dialog owns the controller.
  if (ui_input_blockers_.load() > 0) {
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
    }
    return X_ERROR_SUCCESS;
  }

  X_RESULT result = GetStateForUI(user_index, out_state);

  if (result == X_ERROR_SUCCESS && out_state && user_index < kMaxGuestUsers &&
      consumed_buttons_[user_index] != 0) {
    const uint16_t buttons = out_state->gamepad.buttons;
    // Each button leaves the mask once the player lets go of it.
    consumed_buttons_[user_index] &= buttons;
    out_state->gamepad.buttons = static_cast<uint16_t>(buttons & ~consumed_buttons_[user_index]);
  }

  return result;
}

X_RESULT InputSystem::GetStateForUI(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  auto lock = LockInputSystem(this);
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);

  // The stick deadzones are for thumbsticks, so they apply to the pads' merged state and not to
  // a wheel's. A wheel's sticks are its steering, handbrake, H-pattern gear (right X: -1 reverse,
  // 1 to 7) and clutch (right Y): the radial right stick deadzone zeroed a forward gear whenever
  // the clutch was up, so the car fell to neutral the moment the clutch came out (FH1 #952).
  X_INPUT_STATE pads = {}, wheels = {};
  bool any_pad = false, any_wheel = false;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver) {
      continue;
    }
    X_INPUT_STATE state = {};
    if (driver->GetDeviceState(id, &state) != X_ERROR_SUCCESS) {
      continue;
    }
    active_devices_.Observe(user_index, id, state.gamepad);
    const bool wheel = IsWheel(id);
    X_INPUT_STATE& into = wheel ? wheels : pads;
    bool& seen = wheel ? any_wheel : any_pad;
    if (!seen) {
      into = state;
      seen = true;
    } else {
      MergeInto(into, state);
    }
  }

  if (!any_pad && !any_wheel) {
    UpdateConnectedUser(user_index, false);
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  UpdateConnectedUser(user_index, true);
  if (any_pad) {
    AdjustDeadzoneLevels(user_index, &pads.gamepad);
  }
  X_INPUT_STATE merged = any_pad ? pads : wheels;
  if (any_pad && any_wheel) {
    MergeInto(merged, wheels);
  }
  if (static_cast<uint16_t>(merged.gamepad.buttons) != 0 && user_index < kMaxGuestUsers) {
    last_used_user_ = user_index;
  }
  if (out_state) {
    *out_state = merged;
  }
  return X_ERROR_SUCCESS;
}

void InputSystem::AddUIInputBlocker() {
  auto lock = LockInputSystem(this);
  ui_input_blockers_.fetch_add(1);
}

void InputSystem::RemoveUIInputBlocker() {
  auto lock = LockInputSystem(this);
  // Whatever is held right now stays masked until released, so the press that
  // dismissed the dialog is not also read as a press in the game.
  X_INPUT_STATE state = {};
  for (uint32_t user_index = 0; user_index < kMaxGuestUsers; user_index++) {
    if (GetStateForUI(user_index, &state) == X_ERROR_SUCCESS) {
      consumed_buttons_[user_index] |= static_cast<uint16_t>(state.gamepad.buttons);
    }
  }

  ui_input_blockers_.fetch_sub(1);
}

bool InputSystem::GetVibrationEnabled() const {
  return REXCVAR_GET(vibration);
}

void InputSystem::ToggleVibration() {
  auto lock = LockInputSystem(this);
  REXCVAR_SET(vibration, !REXCVAR_GET(vibration));
  // The guest's next SetState may never come while a motor is running.
  X_INPUT_VIBRATION silence = {};
  for (uint32_t user_index = 0; user_index < kMaxGuestUsers; user_index++) {
    SetState(user_index, &silence);
  }
}

void InputSystem::AdjustDeadzoneLevels(uint32_t user_index, X_INPUT_GAMEPAD* gamepad) const {
  if (user_index >= kMaxGuestUsers || !gamepad) {
    return;
  }

  // Radial: the cutoff follows the stick's angle, so a diagonal is not held to
  // a larger displacement than a cardinal push. The cutoffs are the angle's cosine and sine
  // unsigned: signed, they were negative for a stick left or down and no value fell inside them.
  auto apply = [](double percentage, const JoystickValue& max, int16_t& axis_x, int16_t& axis_y) {
    if (percentage <= 0.0 || percentage >= 1.0) {
      return;
    }
    const double deadzone_x = max.first * percentage;
    const double deadzone_y = max.second * percentage;
    const double theta = std::atan2(static_cast<double>(axis_y), static_cast<double>(axis_x));
    const double cutoff_x = std::abs(std::cos(theta)) * deadzone_x;
    const double cutoff_y = std::abs(std::sin(theta)) * deadzone_y;
    if (axis_x > -cutoff_x && axis_x < cutoff_x) {
      axis_x = 0;
    }
    if (axis_y > -cutoff_y && axis_y < cutoff_y) {
      axis_y = 0;
    }
  };

  const auto& maxima = user_max_joystick_value_[user_index];
  int16_t lx = gamepad->thumb_lx;
  int16_t ly = gamepad->thumb_ly;
  apply(REXCVAR_GET(left_stick_deadzone_percentage), maxima.first, lx, ly);
  gamepad->thumb_lx = lx;
  gamepad->thumb_ly = ly;

  int16_t rx = gamepad->thumb_rx;
  int16_t ry = gamepad->thumb_ry;
  apply(REXCVAR_GET(right_stick_deadzone_percentage), maxima.second, rx, ry);
  gamepad->thumb_rx = rx;
  gamepad->thumb_ry = ry;
}

X_INPUT_VIBRATION InputSystem::ModifyVibrationLevel(const X_INPUT_VIBRATION* vibration) const {
  X_INPUT_VIBRATION modified = *vibration;
  if (!REXCVAR_GET(vibration)) {
    modified.left_motor_speed = 0;
    modified.right_motor_speed = 0;
  }
  return modified;
}

X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  SCOPE_profile_cpu_f("hid");
  if (!vibration) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  struct RumbleTarget {
    InputDriver* driver = nullptr;
    DeviceId id = DeviceId::kInvalid;
    bool synthetic = false;
  };
  std::vector<RumbleTarget> targets;
  const X_INPUT_VIBRATION modified = ModifyVibrationLevel(vibration);

  {
    auto lock = LockInputSystem(this);
    if (!assignment_) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }

    std::vector<DeviceId> ids;
    assignment_->DevicesForUser(user_index, ids);

    for (DeviceId id : ids) {
      auto* driver = DriverForDevice(id);
      auto info = DeviceInfoFor(id);
      if (!driver || !info) {
        continue;
      }
      targets.push_back({driver, id, info->synthetic});
    }
  }

  if (targets.empty()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Every pad on this user belongs to the same player, so all of them buzz.
  // Only pads decide the result: synthetic devices accept any vibration and
  // would otherwise report success for a pad that never rumbled.
  bool any_pad = false;
  bool any_synthetic = false;
  bool pad_rumbled = false;
  X_RESULT pad_error = X_ERROR_DEVICE_NOT_CONNECTED;
  for (const auto& target : targets) {
    X_INPUT_VIBRATION per_device = modified;
    X_RESULT result = target.driver->SetDeviceVibration(target.id, &per_device);
    if (target.synthetic) {
      any_synthetic = true;
      continue;
    }
    any_pad = true;
    if (result == X_ERROR_SUCCESS) {
      pad_rumbled = true;
    } else {
      pad_error = result;
    }
  }
  if (any_pad) {
    return pad_rumbled ? X_ERROR_SUCCESS : pad_error;
  }
  return any_synthetic ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

int InputSystem::SetTriggerRumble(uint32_t user_mask, uint16_t left, uint16_t right,
                                  uint32_t duration) {
  if (!GetVibrationEnabled() || ui_input_blockers_.load() > 0) {
    left = right = 0;
  }

  std::vector<std::pair<sdl::SDLInputDriver*, DeviceId>> targets;
  {
    auto lock = LockInputSystem(this);
    if (!assignment_) return 0;

    for (uint32_t user = 0; user < kMaxGuestUsers; ++user) {
      if (!(user_mask & (1u << user))) continue;
      std::vector<DeviceId> ids;
      assignment_->DevicesForUser(user, ids);
      for (DeviceId id : ids) {
        auto* driver = dynamic_cast<sdl::SDLInputDriver*>(DriverForDevice(id));
        if (driver) {
          targets.emplace_back(driver, id);
        }
      }
    }
  }

  if (targets.empty()) {
    return 0;
  }

  int count = 0;
  bool failed = false;
  for (const auto& target : targets) {
    const int result = target.first->SetDeviceTriggerRumble(target.second, left, right, duration);
    if (result > 0) ++count;
    if (result < 0) failed = true;
  }
  return failed ? -1 : count;
}

X_RESULT InputSystem::GetKeystroke(uint32_t user_index, uint32_t flags,
                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");
  auto lock = LockInputSystem(this);
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);

  bool any_connected = false;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver) {
      continue;
    }
    X_RESULT result = driver->GetDeviceKeystroke(id, flags, out_keystroke);
    if (result == X_ERROR_SUCCESS) {
      out_keystroke->user_index = static_cast<uint8_t>(user_index);
      return result;
    }
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode) {
  auto input = std::make_unique<InputSystem>(nullptr);

  if (!tool_mode) {
#if REX_PLATFORM_WIN32
    if (REXCVAR_GET(input_backend) == "xinput") {
      auto xinput_driver = std::make_unique<xinput::XinputInputDriver>(nullptr, 0);
      if (xinput_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(xinput_driver));
      }
    }
#endif

    if (REXCVAR_GET(input_backend) == "sdl") {
      auto sdl_driver = std::make_unique<sdl::SDLInputDriver>(nullptr, 0);
      if (sdl_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(sdl_driver));
      }
    }

    // Racing wheels: SDL joysticks that are not gamepads, presented as the 360 wheel.
    if (REXCVAR_GET(wheel_mode) != "off") {
      auto wheel_driver = std::make_unique<wheel::WheelInputDriver>(nullptr, 0);
      if (wheel_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(wheel_driver));
      }
    }

    // MnK driver (keyboard/mouse -> controller emulation)
    auto mnk_driver = std::make_unique<mnk::MnkInputDriver>(nullptr, 0);
    if (mnk_driver->Setup() == X_STATUS_SUCCESS) {
      input->AddDriver(std::move(mnk_driver));
    }
  }

  // NOP driver (primary in tool mode, fallback otherwise)
  uint8_t nop_index = tool_mode ? 0 : 1;
  input->AddDriver(std::make_unique<nop::NopInputDriver>(nullptr, nop_index));
  input->SetDeviceAssignment(std::make_unique<SlotAssignment>());
  return input;
}

namespace {
std::atomic<bool> pads_without_focus{false};
}  // namespace

void SetPadsWithoutFocus(bool on) {
  // SDL drops joystick presses while no window has keyboard focus unless this hint is set (the
  // wheel driver sets it too). The focus check of the active callback still applies when off.
  if (on) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  if (pads_without_focus.exchange(on) != on)
    REXLOG_INFO("Input: pads and wheels {}", on ? "work while the window has no focus"
                                                : "need the window's focus again");
}

bool PadsWithoutFocus() { return pads_without_focus.load(std::memory_order_relaxed); }

}  // namespace rex::input

// Dynamically discovered by the opt-in FH1 bridge, so older runtimes remain
// loadable. No class layout or virtual table changes are required.
#if defined(_WIN32)
#define FORZA_TRIGGER_EXPORT __declspec(dllexport)
#else
#define FORZA_TRIGGER_EXPORT __attribute__((visibility("default")))
#endif
extern "C" FORZA_TRIGGER_EXPORT int ForzaInputTriggerRumble(
    uint32_t user_mask, uint16_t left, uint16_t right, uint32_t duration) {
  auto* kernel = rex::system::kernel_state();
  if (!kernel || !kernel->emulator()) return 0;
  auto* input = dynamic_cast<rex::input::InputSystem*>(kernel->emulator()->input_system());
  return input ? input->SetTriggerRumble(user_mask & 15u, left, right, duration) : 0;
}

// Patch 0392: found at run time by the game (its OpenXR session), so the game still starts on a
// runtime without it.
extern "C" FORZA_TRIGGER_EXPORT void rexinput_SetPadsWithoutFocus(int on) {
  rex::input::SetPadsWithoutFocus(on != 0);
}

// 1370: the guest users that have a racing wheel, one bit each (FH1 #878). Optional and read-only
// like ForzaInputDisconnectSequence below; 0 before the input system exists.
extern "C" FORZA_TRIGGER_EXPORT uint32_t ForzaInputWheelUsers() {
  auto* kernel = rex::system::kernel_state();
  if (!kernel || !kernel->emulator()) {
    return 0;
  }
  auto* input = dynamic_cast<rex::input::InputSystem*>(kernel->emulator()->input_system());
  return input ? input->WheelUsers() : 0;
}

// Cumulative wall time in GetState's initial LockInputSystem, including lookup and scheduling.
extern "C" FORZA_TRIGGER_EXPORT uint64_t ForzaInputGetStateLockNs() {
  return rex::input::get_state_lock_ns;
}

// Optional, read-only bridge: no class layout/vtable change and no enumeration on its caller.
extern "C" FORZA_TRIGGER_EXPORT uint32_t ForzaInputDisconnectSequence(uint32_t user_mask) {
  uint32_t sequence = 0;
  for (uint32_t user = 0; user < rex::input::kMaxGuestUsers; ++user) {
    if (user_mask & (1u << user)) {
      sequence += rex::input::physical_disconnects[user].load(std::memory_order_relaxed);
    }
  }
  return sequence;
}
