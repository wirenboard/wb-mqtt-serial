#include "log.h"
#include "serial_device.h"
#include "serial_driver.h"

#include <wblib/rpc.h>
#include <wblib/signal_handling.h>
#include <wblib/wbmqtt.h>

#include <filesystem>
#include <fstream>
#include <getopt.h>
#include <unistd.h>

#include "confed_json_generator.h"
#include "confed_schema_generator.h"
#include "config_schema_generator.h"

#include "device_template_generator.h"
#include "file_utils.h"
#include "port/serial_port.h"
#include "rpc/rpc_config_change_handler.h"
#include "rpc/rpc_config_handler.h"
#include "rpc/rpc_device_handler.h"
#include "rpc/rpc_fw_update_handler.h"
#include "rpc/rpc_port_handler.h"

#define STR(x) #x
#define XSTR(x) STR(x)

using namespace std;

#define LOG(logger) ::logger.Log() << "[serial] "

const auto driverName = "wb-modbus";

const auto APP_NAME = "wb-mqtt-serial";

const auto LIBWBMQTT_DB_FULL_FILE_PATH = "/var/lib/wb-mqtt-serial/libwbmqtt.db";
const auto CONFIG_FULL_FILE_PATH = "/etc/wb-mqtt-serial.conf";
const auto TEMPLATES_DIR = "/usr/share/wb-mqtt-serial/templates";
const auto USER_TEMPLATES_DIR = "/etc/wb-mqtt-serial.conf.d/templates";
const auto PORTS_JSON_SCHEMA_FULL_FILE_PATH = "/usr/share/wb-mqtt-serial/wb-mqtt-serial-ports.schema.json";
const auto TEMPLATES_JSON_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-device-template.schema.json";
const auto RPC_PORT_LOAD_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-port-load-request.schema.json";
const auto RPC_PORT_SETUP_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-port-setup-request.schema.json";
const auto RPC_PORT_SCAN_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-port-scan-request.schema.json";
const auto RPC_DEVICE_LOAD_CONFIG_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-device-load-config-request.schema.json";
const auto RPC_DEVICE_LOAD_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-device-load-request.schema.json";
const auto RPC_DEVICE_SET_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-device-set-request.schema.json";
const auto RPC_DEVICE_PROBE_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-device-probe-request.schema.json";
const auto RPC_DEVICE_SET_POLL_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-device-set-poll-request.schema.json";
const auto RPC_TEMPLATES_UPLOAD_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-templates-upload-request.schema.json";
const auto RPC_TEMPLATES_DELETE_REQUEST_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-rpc-templates-delete-request.schema.json";
const auto CONFED_COMMON_JSON_SCHEMA_FULL_FILE_PATH =
    "/usr/share/wb-mqtt-serial/wb-mqtt-serial-confed-common.schema.json";
const auto DEVICE_GROUP_NAMES_JSON_FULL_FILE_PATH = "/usr/share/wb-mqtt-serial/groups.json";
const auto PROTOCOL_SCHEMAS_DIR = "/usr/share/wb-mqtt-serial/protocols";

const auto SERIAL_DRIVER_STOP_TIMEOUT_S = chrono::seconds(60);

const int EXIT_INVALIDARGUMENT = 2;

namespace
{
    void PrintStartupInfo()
    {
        string commit(XSTR(WBMQTT_COMMIT));
        cout << APP_NAME << " " << XSTR(WBMQTT_VERSION);
        if (!commit.empty()) {
            cout << " git " << commit;
        }
        cout << endl;
    }

    void PrintUsage()
    {
        cout << "Usage:" << endl
             << " " << APP_NAME << " [options]" << endl
             << "Options:" << endl
             << "  -d       level     enable debugging output:" << endl
             << "                       1 - serial only;" << endl
             << "                       2 - mqtt only;" << endl
             << "                       3 - both;" << endl
             << "                       negative values - silent mode (-1, -2, -3))" << endl
             << "  -c       config    config file" << endl
             << "  -p       port      MQTT broker port (default: 1883)" << endl
             << "  -h, -H   IP        MQTT broker IP (default: localhost)" << endl
             << "  -u       user      MQTT user (optional)" << endl
             << "  -P       password  MQTT user password (optional)" << endl
             << "  -T       prefix    MQTT topic prefix (optional)" << endl
             << "  -G       options   Generate device template. Type \"-G help\" for options description" << endl
             << "  -v                 Print the version" << endl;
    }

    int ParseIntOption(char option, const char* value, int min, int max)
    {
        try {
            size_t pos = 0;
            auto res = stoi(value, &pos);
            if (value[pos] == '\0' && res >= min && res <= max) {
                return res;
            }
        } catch (const std::exception&) {
        }
        cout << "Invalid -" << option << " parameter value " << value << endl;
        PrintUsage();
        exit(EXIT_INVALIDARGUMENT);
    }

    void SetDebugLevel(const char* optarg)
    {
        switch (ParseIntOption('d', optarg, -3, 3)) {
            case -1:
                Info.SetEnabled(false);
                break;

            case -2:
                WBMQTT::Info.SetEnabled(false);
                break;

            case -3:
                WBMQTT::Info.SetEnabled(false);
                Info.SetEnabled(false);
                break;

            case 1:
                Debug.SetEnabled(true);
                break;

            case 2:
                WBMQTT::Debug.SetEnabled(true);
                break;

            case 3:
                WBMQTT::Debug.SetEnabled(true);
                Debug.SetEnabled(true);
                break;
        }
    }

    void ParseCommadLine(int argc, char* argv[], WBMQTT::TMosquittoMqttConfig& mqttConfig, string& customConfig)
    {
        int c;

        while ((c = getopt(argc, argv, "d:c:h:H:p:u:P:T:G:v")) != -1) {
            switch (c) {
                case 'd':
                    SetDebugLevel(optarg);
                    break;
                case 'c':
                    customConfig = optarg;
                    break;
                case 'p':
                    mqttConfig.Port = ParseIntOption('p', optarg, 0, 65535);
                    break;
                case 'h':
                case 'H': // backward compatibility
                    mqttConfig.Host = optarg;
                    break;
                case 'T':
                    mqttConfig.Prefix = optarg;
                    break;
                case 'u':
                    mqttConfig.User = optarg;
                    break;
                case 'P':
                    mqttConfig.Password = optarg;
                    break;
                    exit(EXIT_SUCCESS);
                case 'G':
                    GenerateDeviceTemplate(APP_NAME, USER_TEMPLATES_DIR, optarg);
                    exit(EXIT_SUCCESS);
                case 'v':
                    PrintStartupInfo();
                    exit(EXIT_SUCCESS);
                case '?':
                default:
                    PrintStartupInfo();
                    PrintUsage();
                    exit(EXIT_INVALIDARGUMENT);
            }
        }

        if (optind < argc) {
            for (int index = optind; index < argc; ++index) {
                cout << "Skipping unknown argument " << argv[index] << endl;
            }
        }
    }
}

int main(int argc, char* argv[])
{
    signal(SIGPIPE, SIG_IGN);

    WBMQTT::TMosquittoMqttConfig mqttConfig;
    string configFilename(CONFIG_FULL_FILE_PATH);

    WBMQTT::SignalHandling::Handle({SIGINT, SIGTERM});
    WBMQTT::SignalHandling::OnSignals({SIGINT, SIGTERM}, [&] { WBMQTT::SignalHandling::Stop(); });
    WBMQTT::SetThreadName(APP_NAME);

    ParseCommadLine(argc, argv, mqttConfig, configFilename);

    try {
        if (mqttConfig.Id.empty())
            mqttConfig.Id = driverName;

        auto mqtt = WBMQTT::NewMosquittoMqttClient(mqttConfig);

        auto rpcServer(WBMQTT::NewMqttRpcServer(mqtt, APP_NAME));
        auto configChangeRpcServer(WBMQTT::NewMqttRpcServer(mqtt, APP_NAME));

        auto groupTranslations = WBMQTT::JSON::Parse(DEVICE_GROUP_NAMES_JSON_FULL_FILE_PATH);

        auto debugFromCommandLine = Debug.IsEnabled();

        // The driver is needed without a configuration too: config/Save can set one later
        auto backend = WBMQTT::NewDriverBackend(mqtt);
        auto driver = WBMQTT::NewDriver(WBMQTT::TDriverArgs{}
                                            .SetId(driverName)
                                            .SetBackend(backend)
                                            .SetUseStorage(true)
                                            .SetReownUnknownDevices(true)
                                            .SetStoragePath(LIBWBMQTT_DB_FULL_FILE_PATH));

        driver->StartLoop();
        WBMQTT::SignalHandling::OnSignals({SIGINT, SIGTERM}, [=] {
            driver->StopLoop();
            driver->Close();
        });

        driver->WaitForReady();
        TSerialDriverCore serialDriverCore(driver,
                                           TSerialDriverCoreFiles{configFilename,
                                                                  TEMPLATES_DIR,
                                                                  USER_TEMPLATES_DIR,
                                                                  TEMPLATES_JSON_SCHEMA_FULL_FILE_PATH,
                                                                  CONFED_COMMON_JSON_SCHEMA_FULL_FILE_PATH,
                                                                  PORTS_JSON_SCHEMA_FULL_FILE_PATH,
                                                                  PROTOCOL_SCHEMAS_DIR},
                                           debugFromCommandLine);
        TSerialClientTaskRunner serialClientTaskRunner(serialDriverCore);

        TRPCConfigHandler rpcConfigHandler(groupTranslations, serialDriverCore, rpcServer);
        TRPCConfigChangeHandler rpcConfigChangeHandler(groupTranslations,
                                                       RPC_TEMPLATES_UPLOAD_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                       RPC_TEMPLATES_DELETE_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                       serialDriverCore);
        RegisterConfigChangeRpcHandlers(rpcConfigChangeHandler, configChangeRpcServer);

        auto rpcPortHandler = std::make_shared<TRPCPortHandler>(RPC_PORT_LOAD_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                                RPC_PORT_SETUP_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                                RPC_PORT_SCAN_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                                serialDriverCore,
                                                                serialClientTaskRunner,
                                                                rpcServer);
        auto rpcDeviceHandler =
            std::make_shared<TRPCDeviceHandler>(configFilename,
                                                RPC_DEVICE_LOAD_CONFIG_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                RPC_DEVICE_LOAD_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                RPC_DEVICE_SET_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                RPC_DEVICE_PROBE_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                RPC_DEVICE_SET_POLL_REQUEST_SCHEMA_FULL_FILE_PATH,
                                                serialDriverCore.GetDeviceFactory(),
                                                serialDriverCore.GetTemplates(),
                                                serialClientTaskRunner,
                                                rpcServer);

        // Register separate RPC server for non-blocking firmware update tasks
        auto fwUpdateRpcServer(WBMQTT::NewMqttRpcServer(mqtt, APP_NAME));
        auto rpcFwUpdateHandler =
            std::make_shared<TRPCFwUpdateHandler>(serialClientTaskRunner, fwUpdateRpcServer, mqtt);

        serialDriverCore.Start();
        rpcServer->Start();
        configChangeRpcServer->Start();

        WBMQTT::SignalHandling::OnSignals({SIGINT, SIGTERM}, [&] {
            rpcServer->Stop();
            fwUpdateRpcServer->Stop();
            serialDriverCore.Stop();
            configChangeRpcServer->Stop();
            rpcFwUpdateHandler->Stop();
        });
        WBMQTT::SignalHandling::SetOnTimeout(SERIAL_DRIVER_STOP_TIMEOUT_S, [&] {
            LOG(Error) << "Driver takes too long to stop. Exiting.";
            exit(EXIT_FAILURE);
        });
        WBMQTT::SignalHandling::Start();
        WBMQTT::SignalHandling::Wait();
    } catch (const WBMQTT::TMqttAuthException& e) {
        LOG(Error) << "FATAL: " << e.what();
        return EXIT_INVALIDARGUMENT;
    } catch (const exception& e) {
        LOG(Error) << "FATAL: " << e.what();
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
