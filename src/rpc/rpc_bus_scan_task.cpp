#include "rpc_bus_scan_task.h"

#include <algorithm>
#include <ctime>
#include <random>

#include "port/port.h"
#include "rpc_fw_update_task.h"
#include "rpc_helpers.h"
#include "rpc_port_scan_serial_client_task.h"
#include "rpc_port_settings.h"
#include "wb_registers.h"

#define LOG(logger) ::logger.Log() << "[RPC] "

namespace
{
    const std::vector<int> BAUD_RATES = {9600, 115200, 57600, 1200, 2400, 4800, 19200, 38400};
    const size_t MOST_FREQUENT_BAUD_RATES_COUNT = 3;
    const std::vector<char> PARITIES = {'N', 'E', 'O'};
    const int MAX_SLAVE_ID = 246;

    const std::string READ_FW_SIGNATURE_ERROR_MESSAGE = "Failed to read FW signature.";

    //! The most frequent baud rates and no parity go first
    std::vector<TSerialPortConnectionSettings> GetSerialSettings(const std::vector<int>& stopBitsList)
    {
        std::vector<TSerialPortConnectionSettings> res;
        for (auto parity: PARITIES) {
            for (auto stopBits: stopBitsList) {
                for (size_t i = 0; i < MOST_FREQUENT_BAUD_RATES_COUNT; ++i) {
                    res.emplace_back(BAUD_RATES[i], parity, 8, stopBits);
                }
            }
            for (auto stopBits: stopBitsList) {
                for (size_t i = MOST_FREQUENT_BAUD_RATES_COUNT; i < BAUD_RATES.size(); ++i) {
                    res.emplace_back(BAUD_RATES[i], parity, 8, stopBits);
                }
            }
        }
        return res;
    }

    std::vector<uint8_t> GetShuffledSlaveIds(const std::vector<uint8_t>& excluded)
    {
        std::vector<uint8_t> res;
        for (int slaveId = 1; slaveId <= MAX_SLAVE_ID; ++slaveId) {
            if (std::find(excluded.begin(), excluded.end(), slaveId) == excluded.end()) {
                res.push_back(slaveId);
            }
        }
        std::shuffle(res.begin(), res.end(), std::mt19937(std::random_device()()));
        return res;
    }

    Json::Value MakeDeviceJson(const std::string& key, const std::string& portPath)
    {
        Json::Value res;
        res["uuid"] = key;
        res["port"]["path"] = portPath;
        res["title"] = Json::Value();
        res["sn"] = Json::Value();
        res["device_signature"] = Json::Value();
        res["fw_signature"] = Json::Value();
        res["configured_device_type"] = Json::Value();
        res["last_seen"] = static_cast<Json::Int64>(std::time(nullptr));
        res["bootloader_mode"] = false;
        res["errors"] = Json::Value(Json::arrayValue);
        res["fw"]["version"] = Json::Value();
        res["fw"]["ext_support"] = false;
        res["fw"]["fast_modbus_command"] = Json::Value();
        return res;
    }

    //! The settings of a serial port or the defaults of a device behind a TCP port, deviceCfg overrides them
    Json::Value MakeCfgJson(const TBusScanItem& item, const Json::Value& deviceCfg, const Json::Value& slaveId)
    {
        auto settings = item.SerialSettings.value_or(TSerialPortConnectionSettings(9600, 'N', 8, 2));
        Json::Value res;
        res["slave_id"] = slaveId;
        res["baud_rate"] = settings.BaudRate;
        res["parity"] = std::string(1, settings.Parity);
        res["data_bits"] = settings.DataBits;
        res["stop_bits"] = settings.StopBits;
        if (deviceCfg.isObject()) {
            for (const auto& name: deviceCfg.getMemberNames()) {
                res[name] = deviceCfg[name];
            }
        }
        return res;
    }

    std::unique_ptr<Modbus::IModbusTraits> MakeTraits(const TFeaturePort& port)
    {
        return MakeModbusTraits(port.IsModbusTcp() ? "modbus-tcp" : "modbus");
    }
}

std::vector<TBusScanItem> MakeBusScanItems(const TPortSettings& portSettings,
                                           TBusScanType type,
                                           const std::vector<uint8_t>& outOfOrderSlaveIds)
{
    std::vector<TBusScanItem> res;
    bool serial = std::holds_alternative<TSerialPortSettings>(portSettings);
    if (type == TBusScanType::Extended || type == TBusScanType::ExtendedAndStandard) {
        if (serial) {
            // New firmwares work with any stop bits, old ones only with 2
            for (const auto& settings: GetSerialSettings({2})) {
                res.push_back({TBusScanType::Extended, settings, {}});
            }
        } else {
            res.push_back({TBusScanType::Extended, std::nullopt, {}});
        }
    }
    if (type == TBusScanType::Standard || type == TBusScanType::ExtendedAndStandard) {
        if (serial) {
            for (const auto& settings: GetSerialSettings({2, 1})) {
                res.push_back({TBusScanType::Standard, settings, GetShuffledSlaveIds({})});
            }
        } else {
            res.push_back({TBusScanType::Standard, std::nullopt, GetShuffledSlaveIds({})});
        }
    }
    if (type == TBusScanType::Bootloader) {
        if (serial) {
            auto allSettings = GetSerialSettings({2, 1});
            if (!outOfOrderSlaveIds.empty()) {
                for (const auto& settings: allSettings) {
                    res.push_back({TBusScanType::Bootloader, settings, outOfOrderSlaveIds});
                }
            }
            for (const auto& settings: allSettings) {
                res.push_back({TBusScanType::Bootloader, settings, GetShuffledSlaveIds(outOfOrderSlaveIds)});
            }
        } else {
            auto slaveIds = outOfOrderSlaveIds;
            auto otherSlaveIds = GetShuffledSlaveIds(outOfOrderSlaveIds);
            slaveIds.insert(slaveIds.end(), otherSlaveIds.begin(), otherSlaveIds.end());
            res.push_back({TBusScanType::Bootloader, std::nullopt, slaveIds});
        }
    }
    return res;
}

TBusScanSerialClientTask::TBusScanSerialClientTask(std::shared_ptr<TBusScanState> state,
                                                   uint64_t scanId,
                                                   const TPortSettings& portSettings,
                                                   std::vector<TBusScanItem> items)
    : State(std::move(state)),
      ScanId(scanId),
      PortPath(GetRPCPortDescription(portSettings)),
      Items(std::move(items))
{}

ISerialClientTask::TRunResult TBusScanSerialClientTask::Run(PFeaturePort port,
                                                            TSerialClientDeviceAccessHandler& lastAccessedDevice,
                                                            const std::list<PSerialDevice>& polledDevices)
{
    if (!State->IsActive(ScanId)) {
        return ISerialClientTask::TRunResult::OK;
    }
    if (IsCancelled()) {
        LOG(Warn) << "Bus scan of " << PortPath << " is cancelled";
        State->AddErrorPort(ScanId, PortPath);
        State->PortDone(ScanId);
        return ISerialClientTask::TRunResult::OK;
    }
    if (ItemIndex >= Items.size()) {
        State->PortDone(ScanId);
        return ISerialClientTask::TRunResult::OK;
    }

    const auto& item = Items[ItemIndex];
    auto description = GetItemDescription(item);
    if (!ItemStarted) {
        LOG(Debug) << "Bus scan of " << description
                   << (item.Type == TBusScanType::Extended ? " using Fast Modbus" : "");
        State->AddScanningPort(ScanId, description, item.Type == TBusScanType::Extended);
        ItemStarted = true;
    }

    bool itemDone = false;
    try {
        if (!port->IsOpen()) {
            port->Open();
        }
        lastAccessedDevice.PrepareToAccess(*port, nullptr);
        std::unique_ptr<TSerialPortSettingsGuard> settingsGuard;
        if (item.SerialSettings) {
            settingsGuard = std::make_unique<TSerialPortSettingsGuard>(port, *item.SerialSettings);
        }
        itemDone = RunStep(*port, item, polledDevices);
    } catch (const std::exception& e) {
        LOG(Error) << "Bus scan of " << description << " failed: " << e.what();
        State->AddErrorPort(ScanId, description);
        State->RemoveScanningPort(ScanId, description);
        State->PortDone(ScanId);
        return ISerialClientTask::TRunResult::OK;
    }

    if (!itemDone) {
        return ISerialClientTask::TRunResult::CONTINUE;
    }
    State->RemoveScanningPort(ScanId, description);
    ++ItemIndex;
    SlaveIdIndex = 0;
    ItemStarted = false;
    FastModbusScanStarted = false;
    if (ItemIndex < Items.size()) {
        return ISerialClientTask::TRunResult::CONTINUE;
    }
    State->PortDone(ScanId);
    return ISerialClientTask::TRunResult::OK;
}

std::string TBusScanSerialClientTask::GetItemDescription(const TBusScanItem& item) const
{
    if (!item.SerialSettings) {
        return PortPath;
    }
    const auto& settings = *item.SerialSettings;
    return PortPath + " " + std::to_string(settings.BaudRate) + " " + std::to_string(settings.DataBits) +
           settings.Parity + std::to_string(settings.StopBits);
}

bool TBusScanSerialClientTask::RunStep(TFeaturePort& port,
                                       const TBusScanItem& item,
                                       const std::list<PSerialDevice>& polledDevices)
{
    if (item.Type == TBusScanType::Extended) {
        return FastModbusStep(port, item, polledDevices);
    }
    if (SlaveIdIndex < item.SlaveIds.size()) {
        auto slaveId = item.SlaveIds[SlaveIdIndex++];
        try {
            if (item.Type == TBusScanType::Bootloader) {
                BootloaderStep(port, item, slaveId);
            } else {
                StandardStep(port, item, slaveId, polledDevices);
            }
        } catch (const std::exception& e) {
            LOG(Debug) << "Bus scan of " << GetItemDescription(item) << ", address " << static_cast<int>(slaveId)
                       << ": " << e.what();
        }
    }
    return SlaveIdIndex >= item.SlaveIds.size();
}

bool TBusScanSerialClientTask::FastModbusStep(TFeaturePort& port,
                                              const TBusScanItem& item,
                                              const std::list<PSerialDevice>& polledDevices)
{
    if (!port.SupportsFastModbus()) {
        return true;
    }
    auto request = std::make_shared<TRPCPortScanRequest>();
    // The devices answering only the deprecated command are still in use
    request->ModbusExtCommand = ModbusExt::TModbusExtCommand::DEPRECATED;
    request->Mode = FastModbusScanStarted ? TRPCPortScanRequest::NEXT : TRPCPortScanRequest::START;
    Json::Value reply;
    request->OnResult = [&reply](const Json::Value& result) { reply = result; };
    ExecRPCPortScanRequest(port, request, polledDevices, port.IsModbusTcp());
    FastModbusScanStarted = true;

    for (const auto& device: reply["devices"]) {
        AddDevice(item, device, true);
    }
    if (reply.isMember("error")) {
        LOG(Error) << "Fast Modbus search error " << GetItemDescription(item) << ": " << reply["error"].asString();
        State->AddErrorPort(ScanId, GetItemDescription(item));
        return true;
    }
    return reply["devices"].empty();
}

void TBusScanSerialClientTask::StandardStep(TFeaturePort& port,
                                            const TBusScanItem& item,
                                            uint8_t slaveId,
                                            const std::list<PSerialDevice>& polledDevices)
{
    auto traits = MakeTraits(port);
    RpcPortScan::TRegisterReader reader(port, *traits, slaveId);
    auto device = RpcPortScan::GetDeviceDetails(reader, slaveId, polledDevices);
    auto sn = device.get("sn", "").asString();
    if (!sn.empty() && !State->IsDeviceFound(sn)) {
        AddDevice(item, device, false);
    }
}

void TBusScanSerialClientTask::BootloaderStep(TFeaturePort& port, const TBusScanItem& item, uint8_t slaveId)
{
    auto traits = MakeTraits(port);
    if (!IsInBootloaderMode(*traits, port, slaveId)) {
        return;
    }
    // A bootloader answers whatever the stop bits are, so the connection settings are not in the key
    auto key = "bl" + std::to_string(slaveId) + PortPath;
    if (State->IsDeviceFound(key)) {
        return;
    }
    LOG(Info) << "Got device in bootloader: " << static_cast<int>(slaveId) << " " << GetItemDescription(item);

    auto device = MakeDeviceJson(key, PortPath);
    device["title"] = "Unknown";
    device["bootloader_mode"] = true;
    device["cfg"] = MakeCfgJson(item, Json::Value(), static_cast<int>(slaveId));
    try {
        RpcPortScan::TRegisterReader reader(port, *traits, slaveId);
        auto fwSignature = reader.Read<std::string>(WbRegisters::FW_SIGNATURE_REGISTER_NAME);
        device["title"] = fwSignature;
        device["fw_signature"] = fwSignature;
    } catch (const std::exception& e) {
        LOG(Debug) << "Read fw signature of " << static_cast<int>(slaveId) << " failed: " << e.what();
        Json::Value error;
        error["id"] = READ_FW_SIGNATURE_ERROR_ID;
        error["message"] = READ_FW_SIGNATURE_ERROR_MESSAGE;
        device["errors"].append(error);
    }
    State->AddDevice(ScanId, key, device);
}

void TBusScanSerialClientTask::AddDevice(const TBusScanItem& item, const Json::Value& device, bool fastModbus)
{
    auto sn = device["sn"].asString();
    auto fwSignature = device.get("fw_signature", "").asString();
    auto model = device.get("device_signature", "").asString();
    if (model.empty()) {
        model = fwSignature;
    }
    auto title = model;
    title.erase(std::remove(title.begin(), title.end(), '\x02'), title.end());

    auto res = MakeDeviceJson(sn, PortPath);
    res["title"] = title;
    res["sn"] = sn;
    res["device_signature"] = model;
    res["fw_signature"] = fwSignature;
    res["configured_device_type"] = device["configured_device_type"];
    const auto& deviceCfg = device["cfg"];
    // The settings Fast Modbus reads can be incomplete because of the bus errors, those of a serial port are known
    res["cfg"] =
        MakeCfgJson(item, (fastModbus && item.SerialSettings) ? Json::Value() : deviceCfg, deviceCfg["slave_id"]);
    res["fw"]["version"] = device["fw"]["version"];
    res["fw"]["ext_support"] = fastModbus;
    if (fastModbus) {
        res["fw"]["fast_modbus_command"] = static_cast<int>(ModbusExt::TModbusExtCommand::DEPRECATED);
    }
    if (device.isMember("errors")) {
        res["errors"] = device["errors"];
    }
    State->AddDevice(ScanId, sn, res);
}
