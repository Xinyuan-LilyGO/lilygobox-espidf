/*
 * @Description: T-Glasses-P4 振动硬件适配
 */
#include "hal/device/t_glasses_p4/device.h"

namespace lilygo_box::hal {

Aw86224HapticController::Callbacks TGlassesP4Device::CreateHapticCallbacks(
    TGlassesP4Device* self) {
  Aw86224HapticController::Callbacks callbacks;
  callbacks.ensure_ready = [self]() {
    return self->driver_.IsAw86224Ready() || self->driver_.InitAw86224();
  };
  callbacks.get_chip = [self]() { return self->driver_.chip().aw86224.get(); };
  callbacks.set_standby = [self]() { return self->driver_.SetAw86224Standby(); };
  return callbacks;
}

bool TGlassesP4Device::ReadHapticWaveformCount(uint8_t* waveform_count) {
  return haptic_controller_.ReadWaveformCount(waveform_count);
}

bool TGlassesP4Device::PlayHapticWaveform(uint8_t waveform_sequence_number,
                                          uint8_t loop_count, uint8_t gain,
                                          bool auto_brake) {
  return haptic_controller_.PlayWaveform(waveform_sequence_number, loop_count,
                                         gain, auto_brake);
}

}  // namespace lilygo_box::hal
