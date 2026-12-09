#include "rpc_bus_scan_state.h"

namespace
{
    const std::string FAILED_TO_SCAN_ERROR_ID = "com.wb.serial_driver.failed_to_scan_error";
    const std::string FAILED_TO_SCAN_ERROR_MESSAGE = "Some ports failed to scan. Check logs for more info";

    Json::Value ToJsonArray(const std::set<std::string>& items)
    {
        Json::Value res(Json::arrayValue);
        for (const auto& item: items) {
            res.append(item);
        }
        return res;
    }
}

TBusScanState::TBusScanState(TPublishFn publishFn): PublishFn(std::move(publishFn))
{}

uint64_t TBusScanState::Start(bool preserveOldResults, size_t portsCount, size_t itemsCount)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (Running) {
        return 0;
    }
    ++ScanId;
    Running = true;
    PortsLeft = portsCount;
    ItemsCount = itemsCount;
    ItemsDone = 0;
    Scanning = true;
    Progress = 0;
    if (!preserveOldResults) {
        FoundKeys.clear();
        Devices = Json::Value(Json::arrayValue);
        Error = Json::Value();
    }
    ScanningPorts.clear();
    ErrorPorts.clear();
    PublishLocked();
    if (PortsLeft == 0) {
        CompleteLocked();
    }
    return ScanId;
}

bool TBusScanState::Stop()
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!Running) {
        return false;
    }
    Running = false;
    Scanning = false;
    Progress = 0;
    ScanningPorts.clear();
    Error = Json::Value();
    PublishLocked();
    return true;
}

bool TBusScanState::IsActive(uint64_t scanId) const
{
    std::lock_guard<std::mutex> lock(Mutex);
    return IsActiveLocked(scanId);
}

void TBusScanState::AddScanningPort(uint64_t scanId, const std::string& port, bool isExtScan)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!IsActiveLocked(scanId)) {
        return;
    }
    ScanningPorts.insert(port);
    IsExtScan = isExtScan;
    PublishLocked();
}

void TBusScanState::RemoveScanningPort(uint64_t scanId, const std::string& port)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!IsActiveLocked(scanId)) {
        return;
    }
    ScanningPorts.erase(port);
    if (ItemsDone < ItemsCount) {
        ++ItemsDone;
    }
    auto progress = ItemsCount ? static_cast<int>((ItemsDone * 100 + ItemsCount - 1) / ItemsCount) : 0;
    if (progress > Progress) {
        Progress = progress;
    }
    PublishLocked();
}

void TBusScanState::AddErrorPort(uint64_t scanId, const std::string& port)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!IsActiveLocked(scanId)) {
        return;
    }
    ErrorPorts.insert(port);
    Error = Json::Value();
    Error["id"] = FAILED_TO_SCAN_ERROR_ID;
    Error["message"] = FAILED_TO_SCAN_ERROR_MESSAGE;
    Error["metadata"]["failed_ports"] = ToJsonArray(ErrorPorts);
    PublishLocked();
}

bool TBusScanState::IsDeviceFound(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(Mutex);
    return FoundKeys.count(key);
}

void TBusScanState::AddDevice(uint64_t scanId, const std::string& key, const Json::Value& device)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!IsActiveLocked(scanId) || !FoundKeys.insert(key).second) {
        return;
    }
    Devices.append(device);
    PublishLocked();
}

void TBusScanState::PortDone(uint64_t scanId)
{
    std::lock_guard<std::mutex> lock(Mutex);
    if (!IsActiveLocked(scanId)) {
        return;
    }
    if (PortsLeft) {
        --PortsLeft;
    }
    if (!PortsLeft) {
        CompleteLocked();
    }
}

void TBusScanState::Publish()
{
    std::lock_guard<std::mutex> lock(Mutex);
    PublishLocked();
}

bool TBusScanState::IsActiveLocked(uint64_t scanId) const
{
    return Running && scanId == ScanId;
}

void TBusScanState::CompleteLocked()
{
    Scanning = true;
    Progress = 100;
    ScanningPorts.clear();
    PublishLocked();
    Running = false;
    Scanning = false;
    Progress = 0;
    PublishLocked();
}

void TBusScanState::PublishLocked()
{
    if (!PublishFn) {
        return;
    }
    Json::Value root;
    root["progress"] = Progress;
    root["scanning"] = Scanning;
    root["scanning_ports"] = ToJsonArray(ScanningPorts);
    root["is_ext_scan"] = IsExtScan;
    root["error"] = Error;
    root["devices"] = Devices;
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    PublishFn(Json::writeString(builder, root));
}
