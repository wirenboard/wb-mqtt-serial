#pragma once

#include <optional>
#include <vector>

#include "port/port_settings.h"
#include "rpc_bus_scan_state.h"
#include "serial_client.h"

enum class TBusScanType
{
    //! Fast Modbus
    Extended,
    //! Reads the serial number at every address
    Standard,
    //! Devices in the bootloader
    Bootloader,
    //! Extended and then Standard
    ExtendedAndStandard
};

//! A pass over the port with the same connection settings
struct TBusScanItem
{
    //! Extended, Standard or Bootloader
    TBusScanType Type;

    //! Not set for a TCP port
    std::optional<TSerialPortConnectionSettings> SerialSettings;

    //! The addresses in the order of the scan, empty for Extended
    std::vector<uint8_t> SlaveIds;
};

std::vector<TBusScanItem> MakeBusScanItems(const TPortSettings& portSettings,
                                           TBusScanType type,
                                           const std::vector<uint8_t>& outOfOrderSlaveIds);

//! Scans the port one step per run, so the polling goes on between the steps
class TBusScanSerialClientTask: public ISerialClientTask
{
public:
    TBusScanSerialClientTask(std::shared_ptr<TBusScanState> state,
                             uint64_t scanId,
                             const TPortSettings& portSettings,
                             std::vector<TBusScanItem> items);

    ISerialClientTask::TRunResult Run(PFeaturePort port,
                                      TSerialClientDeviceAccessHandler& lastAccessedDevice,
                                      const std::list<PSerialDevice>& polledDevices) override;

private:
    std::string GetItemDescription(const TBusScanItem& item) const;

    //! @return true if the item is over
    bool RunStep(TFeaturePort& port, const TBusScanItem& item, const std::list<PSerialDevice>& polledDevices);
    bool FastModbusStep(TFeaturePort& port, const TBusScanItem& item, const std::list<PSerialDevice>& polledDevices);
    void StandardStep(TFeaturePort& port,
                      const TBusScanItem& item,
                      uint8_t slaveId,
                      const std::list<PSerialDevice>& polledDevices);
    void BootloaderStep(TFeaturePort& port, const TBusScanItem& item, uint8_t slaveId);
    void AddDevice(const TBusScanItem& item, const Json::Value& device, bool fastModbus);

    std::shared_ptr<TBusScanState> State;
    uint64_t ScanId;
    std::string PortPath;
    std::vector<TBusScanItem> Items;

    size_t ItemIndex = 0;
    size_t SlaveIdIndex = 0;
    bool ItemStarted = false;
    bool FastModbusScanStarted = false;
};
