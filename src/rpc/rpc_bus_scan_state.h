#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>

#include <wblib/json_utils.h>

/**
 * @brief Thread-safe state of the bus scan, published on every change.
 *        The calls with the id of a scan that is stopped or replaced by a newer one are ignored
 */
class TBusScanState
{
public:
    using TPublishFn = std::function<void(const std::string& payload)>;

    explicit TBusScanState(TPublishFn publishFn);

    //! @return the id of the started scan, 0 if a scan is running
    uint64_t Start(bool preserveOldResults, size_t portsCount, size_t itemsCount);

    //! @return false if no scan is running
    bool Stop();

    bool IsActive(uint64_t scanId) const;

    void AddScanningPort(uint64_t scanId, const std::string& port, bool isExtScan);

    //! Counts the item of the progress
    void RemoveScanningPort(uint64_t scanId, const std::string& port);

    void AddErrorPort(uint64_t scanId, const std::string& port);

    bool IsDeviceFound(const std::string& key) const;

    //! A device with the same key is added once
    void AddDevice(uint64_t scanId, const std::string& key, const Json::Value& device);

    //! The scan is complete when all its ports are done
    void PortDone(uint64_t scanId);

    void Publish();

private:
    bool IsActiveLocked(uint64_t scanId) const;
    void CompleteLocked();
    void PublishLocked();

    TPublishFn PublishFn;

    mutable std::mutex Mutex;
    uint64_t ScanId = 0;
    bool Running = false;
    size_t PortsLeft = 0;
    size_t ItemsCount = 0;
    size_t ItemsDone = 0;
    std::set<std::string> FoundKeys;
    std::set<std::string> ErrorPorts;

    int Progress = 0;
    bool Scanning = false;
    std::set<std::string> ScanningPorts;
    bool IsExtScan = false;
    Json::Value Error;
    Json::Value Devices = Json::Value(Json::arrayValue);
};
