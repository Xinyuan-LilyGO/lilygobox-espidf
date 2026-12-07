#pragma once

#include <cstddef>
#include <cstdint>

namespace lilygo_box::hal {
class DeviceInfoProvider;
class WifiProvider;
}

namespace lilygo_box::app {

bool InitializeBleProvisioning(hal::WifiProvider* wifi,
    hal::DeviceInfoProvider* device_info);
void StartAutoBleProvisioning();
void SetAutoBleProvisioningEnabled(bool enabled);
bool IsBleProvisioningClientApproved();
bool IsBleProvisioningActive();
void NotifyBleProvisioningDeviceNameChanged();
void StopBleProvisioningForWifiShutdown();
uint32_t ReadBleProvisioningApprovalRequest(
    char* pin_output = nullptr, size_t pin_capacity = 0);
void SetBleProvisioningApprovalAvailable(bool available);
void ConfirmBleProvisioning(uint32_t request_id, bool allow);

}  // namespace lilygo_box::app
