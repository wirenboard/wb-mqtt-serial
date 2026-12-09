#pragma once

#include <wblib/rpc.h>
#include <wblib/wbmqtt.h>

#include "rpc_bus_scan_state.h"
#include "rpc_port_driver_list.h"

class TRPCBusScanHandler
{
public:
    TRPCBusScanHandler(TSerialDriverCore& serialDriverCore,
                       ITaskRunner& taskRunner,
                       WBMQTT::PMqttRpcServer rpcServer,
                       WBMQTT::PMqttClient mqtt);

    //! Clears the state topic
    void Stop();

private:
    void Start(const Json::Value& request,
               WBMQTT::TMqttRpcServer::TResultCallback onResult,
               WBMQTT::TMqttRpcServer::TErrorCallback onError);

    void StopScan(const Json::Value& request,
                  WBMQTT::TMqttRpcServer::TResultCallback onResult,
                  WBMQTT::TMqttRpcServer::TErrorCallback onError);

    //! The port of the request, otherwise the ports of the configuration
    std::vector<TPortSettings> GetPorts(const Json::Value& request);

    TSerialDriverCore& SerialDriverCore;
    ITaskRunner& TaskRunner;
    WBMQTT::PMqttClient Mqtt;
    std::shared_ptr<TBusScanState> State;
};
