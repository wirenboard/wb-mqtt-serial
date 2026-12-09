#include "rpc_bus_scan_handler.h"
#include "rpc_bus_scan_task.h"
#include "rpc_exception.h"
#include "rpc_helpers.h"
#include "rpc_port_settings.h"

#define LOG(logger) ::logger.Log() << "[RPC] "

namespace
{
    const std::string STATE_TOPIC = "/wb-mqtt-serial/bus_scan/state";
    const auto ALREADY_PROCESSING_ERROR_CODE = static_cast<WBMQTT::TMqttRpcErrorCode>(-33100);
    const std::string MODBUS_TCP_PROTOCOL = "modbus-tcp";

    TBusScanType ParseScanType(const Json::Value& request)
    {
        auto type = request.get("scan_type", "").asString();
        if (type == "extended") {
            return TBusScanType::Extended;
        }
        if (type == "standard") {
            return TBusScanType::Standard;
        }
        if (type == "bootloader") {
            return TBusScanType::Bootloader;
        }
        return TBusScanType::ExtendedAndStandard;
    }

    std::vector<uint8_t> ParseOutOfOrderSlaveIds(const Json::Value& request)
    {
        std::vector<uint8_t> res;
        for (const auto& item: request["out_of_order_slave_ids"]) {
            int slaveId = item.isString() ? std::stoi(item.asString()) : item.asInt();
            if (slaveId < 0 || slaveId > 255) {
                throw TRPCException("Wrong slave id in out_of_order_slave_ids", TRPCResultCode::RPC_WRONG_PARAM_VALUE);
            }
            res.push_back(slaveId);
        }
        return res;
    }

    //! {"path": "/dev/ttyRS485-1"} or {"path": "192.168.1.10:23", "protocol": "modbus-tcp"}
    std::vector<TPortSettings> ParseRequestPort(const Json::Value& port)
    {
        auto path = port["path"].asString();
        if (path.empty()) {
            return {};
        }
        auto pos = path.rfind(':');
        if (pos == std::string::npos) {
            return {TSerialPortSettings(path)};
        }
        return {TFramedTcpPortSettings{TTcpPortSettings(path.substr(0, pos), std::stoi(path.substr(pos + 1))),
                                       port["protocol"].asString() == MODBUS_TCP_PROTOCOL}};
    }
}

TRPCBusScanHandler::TRPCBusScanHandler(TSerialDriverCore& serialDriverCore,
                                       ITaskRunner& taskRunner,
                                       WBMQTT::PMqttRpcServer rpcServer,
                                       WBMQTT::PMqttClient mqtt)
    : SerialDriverCore(serialDriverCore),
      TaskRunner(taskRunner),
      Mqtt(mqtt),
      State(std::make_shared<TBusScanState>(
          [mqtt](const std::string& payload) { mqtt->Publish(WBMQTT::TMqttMessage(STATE_TOPIC, payload, 0, true)); }))
{
    State->Publish();
    rpcServer->RegisterAsyncMethod("bus-scan",
                                   "Start",
                                   std::bind(&TRPCBusScanHandler::Start,
                                             this,
                                             std::placeholders::_1,
                                             std::placeholders::_2,
                                             std::placeholders::_3));
    rpcServer->RegisterAsyncMethod("bus-scan",
                                   "Stop",
                                   std::bind(&TRPCBusScanHandler::StopScan,
                                             this,
                                             std::placeholders::_1,
                                             std::placeholders::_2,
                                             std::placeholders::_3));
}

void TRPCBusScanHandler::Stop()
{
    if (!Mqtt->PublishSynced(WBMQTT::TMqttMessage(STATE_TOPIC, "", 1, true)).WaitFor(std::chrono::seconds(1))) {
        LOG(Warn) << "Unable to cleanup topic '" << STATE_TOPIC << "': timed out";
    }
}

void TRPCBusScanHandler::Start(const Json::Value& request,
                               WBMQTT::TMqttRpcServer::TResultCallback onResult,
                               WBMQTT::TMqttRpcServer::TErrorCallback onError)
{
    std::vector<TPortSettings> ports;
    std::vector<uint8_t> outOfOrderSlaveIds;
    try {
        ports = GetPorts(request);
        outOfOrderSlaveIds = ParseOutOfOrderSlaveIds(request);
    } catch (const TRPCException& e) {
        ProcessException(e, onError);
        return;
    } catch (const std::exception& e) {
        ProcessException(TRPCException(e.what(), TRPCResultCode::RPC_WRONG_PARAM_VALUE), onError);
        return;
    }

    auto type = ParseScanType(request);
    std::vector<std::vector<TBusScanItem>> portItems;
    size_t itemsCount = 0;
    for (const auto& port: ports) {
        portItems.push_back(MakeBusScanItems(port, type, outOfOrderSlaveIds));
        itemsCount += portItems.back().size();
    }

    auto scanId = State->Start(request.get("preserve_old_results", false).asBool(), ports.size(), itemsCount);
    if (!scanId) {
        onError(ALREADY_PROCESSING_ERROR_CODE, "Bus scan is already running");
        return;
    }
    LOG(Info) << "Start bus scan: " << request.get("scan_type", "").asString();
    for (size_t i = 0; i < ports.size(); ++i) {
        try {
            TaskRunner.RunTask(ports[i],
                               std::make_shared<TBusScanSerialClientTask>(State, scanId, ports[i], portItems[i]));
        } catch (const std::exception& e) {
            auto description = GetRPCPortDescription(ports[i]);
            LOG(Error) << "Bus scan of " << description << " failed: " << e.what();
            State->AddErrorPort(scanId, description);
            State->PortDone(scanId);
        }
    }
    onResult("Ok");
}

void TRPCBusScanHandler::StopScan(const Json::Value& request,
                                  WBMQTT::TMqttRpcServer::TResultCallback onResult,
                                  WBMQTT::TMqttRpcServer::TErrorCallback onError)
{
    if (!State->Stop()) {
        onError(ALREADY_PROCESSING_ERROR_CODE, "Bus scan is not running");
        return;
    }
    LOG(Info) << "Stop bus scan";
    onResult("Ok");
}

std::vector<TPortSettings> TRPCBusScanHandler::GetPorts(const Json::Value& request)
{
    if (request.isMember("port")) {
        return ParseRequestPort(request["port"]);
    }
    std::vector<TPortSettings> res;
    auto config = SerialDriverCore.GetConfig();
    if (!config) {
        return res;
    }
    for (const auto& port: MakePortConfigsResponse(*config)) {
        res.push_back(ParseRPCPort(port, port["mode"].asString() == MODBUS_TCP_PROTOCOL));
    }
    return res;
}
