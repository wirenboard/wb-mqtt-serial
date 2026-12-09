#include <algorithm>
#include <iterator>

#include <gtest/gtest.h>

#include "fake_serial_port.h"
#include "modbus_expectations_base.h"
#include "port/feature_port.h"
#include "rpc/rpc_bus_scan_state.h"
#include "rpc/rpc_bus_scan_task.h"
#include "rpc/rpc_fw_update_task.h"
#include "test_utils.h"

namespace
{
    const std::string PORT_PATH = "/dev/ttyRS485-1";

    Json::Value MakeDevice(const std::string& sn)
    {
        Json::Value res;
        res["sn"] = sn;
        return res;
    }

    //! "9600 N2"
    std::string Describe(const TBusScanItem& item)
    {
        const auto& settings = *item.SerialSettings;
        return std::to_string(settings.BaudRate) + " " + settings.Parity + std::to_string(settings.StopBits);
    }

    std::vector<std::string> Describe(std::vector<TBusScanItem>::const_iterator begin,
                                      std::vector<TBusScanItem>::const_iterator end)
    {
        std::vector<std::string> res;
        std::transform(begin, end, std::back_inserter(res), [](const auto& item) { return Describe(item); });
        return res;
    }

    //! "42 9600 8N2", the values read from a device are unsigned and are not equal to the parsed ones
    std::string DescribeCfg(const Json::Value& cfg)
    {
        return cfg["slave_id"].asString() + " " + cfg["baud_rate"].asString() + " " + cfg["data_bits"].asString() +
               cfg["parity"].asString() + cfg["stop_bits"].asString();
    }

    std::vector<uint8_t> Sorted(std::vector<uint8_t> slaveIds)
    {
        std::sort(slaveIds.begin(), slaveIds.end());
        return slaveIds;
    }

    std::vector<uint8_t> AllSlaveIdsExcept(uint8_t excluded = 0)
    {
        std::vector<uint8_t> res;
        for (int slaveId = 1; slaveId <= 246; ++slaveId) {
            if (slaveId != excluded) {
                res.push_back(slaveId);
            }
        }
        return res;
    }
}

class TBusScanStateTest: public ::testing::Test
{
protected:
    TBusScanState State{[this](const std::string& payload) { Published.push_back(ParseJson(payload)); }};
    std::vector<Json::Value> Published;
};

TEST_F(TBusScanStateTest, StartClearsOldResults)
{
    auto scanId = State.Start(false, 1, 1);
    State.AddDevice(scanId, "1", MakeDevice("1"));
    State.Stop();

    EXPECT_NE(State.Start(false, 1, 1), 0);
    EXPECT_TRUE(Published.back()["scanning"].asBool());
    EXPECT_EQ(Published.back()["progress"].asInt(), 0);
    EXPECT_EQ(Published.back()["devices"].size(), 0);
    EXPECT_FALSE(State.IsDeviceFound("1"));
}

TEST_F(TBusScanStateTest, StartPreservesOldResults)
{
    auto scanId = State.Start(false, 1, 1);
    State.AddDevice(scanId, "1", MakeDevice("1"));
    State.Stop();

    State.Start(true, 1, 1);
    EXPECT_EQ(Published.back()["devices"].size(), 1);
    EXPECT_TRUE(State.IsDeviceFound("1"));
}

TEST_F(TBusScanStateTest, StartWhileScanIsRunningIsRejected)
{
    EXPECT_NE(State.Start(false, 1, 1), 0);
    EXPECT_EQ(State.Start(false, 1, 1), 0);
}

TEST_F(TBusScanStateTest, StopWithoutScanIsRejected)
{
    EXPECT_FALSE(State.Stop());
}

//! The tasks of a stopped scan may still run a step, its results are dropped
TEST_F(TBusScanStateTest, CallsOfStoppedScanAreIgnored)
{
    auto stoppedScanId = State.Start(false, 1, 2);
    State.AddScanningPort(stoppedScanId, PORT_PATH, false);
    ASSERT_TRUE(State.Stop());
    EXPECT_FALSE(Published.back()["scanning"].asBool());
    EXPECT_EQ(Published.back()["scanning_ports"].size(), 0);
    auto publishedCount = Published.size();

    State.AddScanningPort(stoppedScanId, PORT_PATH, false);
    State.AddDevice(stoppedScanId, "1", MakeDevice("1"));
    State.RemoveScanningPort(stoppedScanId, PORT_PATH);
    State.AddErrorPort(stoppedScanId, PORT_PATH);
    State.PortDone(stoppedScanId);
    EXPECT_EQ(Published.size(), publishedCount);
    EXPECT_FALSE(State.IsActive(stoppedScanId));
    EXPECT_FALSE(State.IsDeviceFound("1"));

    auto scanId = State.Start(false, 1, 1);
    State.AddDevice(stoppedScanId, "1", MakeDevice("1"));
    EXPECT_EQ(Published.back()["devices"].size(), 0);
    State.AddDevice(scanId, "2", MakeDevice("2"));
    EXPECT_EQ(Published.back()["devices"].size(), 1);
}

//! Three items on two ports. The progress counts the items, the last port completes the scan
TEST_F(TBusScanStateTest, ProgressAndCompletion)
{
    auto scanId = State.Start(false, 2, 3);

    State.AddScanningPort(scanId, PORT_PATH + " 9600 8N2", true);
    EXPECT_EQ(Published.back()["scanning_ports"], ParseJson(R"(["/dev/ttyRS485-1 9600 8N2"])"));
    EXPECT_TRUE(Published.back()["is_ext_scan"].asBool());
    State.RemoveScanningPort(scanId, PORT_PATH + " 9600 8N2");
    EXPECT_EQ(Published.back()["progress"].asInt(), 34);
    EXPECT_EQ(Published.back()["scanning_ports"].size(), 0);

    State.AddScanningPort(scanId, PORT_PATH + " 115200 8N2", true);
    State.RemoveScanningPort(scanId, PORT_PATH + " 115200 8N2");
    EXPECT_EQ(Published.back()["progress"].asInt(), 67);
    State.PortDone(scanId);
    EXPECT_TRUE(State.IsActive(scanId));

    State.AddScanningPort(scanId, "192.168.1.10:23", false);
    EXPECT_FALSE(Published.back()["is_ext_scan"].asBool());
    State.RemoveScanningPort(scanId, "192.168.1.10:23");
    EXPECT_EQ(Published.back()["progress"].asInt(), 100);

    auto publishedCount = Published.size();
    State.PortDone(scanId);
    ASSERT_EQ(Published.size(), publishedCount + 2);
    EXPECT_TRUE(Published[publishedCount]["scanning"].asBool());
    EXPECT_EQ(Published[publishedCount]["progress"].asInt(), 100);
    EXPECT_FALSE(Published.back()["scanning"].asBool());
    EXPECT_EQ(Published.back()["progress"].asInt(), 0);
    EXPECT_FALSE(State.IsActive(scanId));
}

TEST_F(TBusScanStateTest, DeviceIsAddedOnce)
{
    auto scanId = State.Start(false, 1, 1);
    auto device = MakeDevice("1");
    device["title"] = "first";
    State.AddDevice(scanId, "1", device);
    device["title"] = "second";
    State.AddDevice(scanId, "1", device);

    ASSERT_EQ(Published.back()["devices"].size(), 1);
    EXPECT_EQ(Published.back()["devices"][0]["title"].asString(), "first");
    EXPECT_TRUE(State.IsDeviceFound("1"));
}

TEST_F(TBusScanStateTest, FailedPortsAreListed)
{
    auto scanId = State.Start(false, 2, 2);
    State.AddErrorPort(scanId, "/dev/ttyRS485-2 9600 8N2");
    State.AddErrorPort(scanId, PORT_PATH + " 9600 8N2");

    const auto& error = Published.back()["error"];
    EXPECT_EQ(error["id"].asString(), "com.wb.serial_driver.failed_to_scan_error");
    EXPECT_EQ(error["metadata"]["failed_ports"],
              ParseJson(R"(["/dev/ttyRS485-1 9600 8N2", "/dev/ttyRS485-2 9600 8N2"])"));
}

TEST_F(TBusScanStateTest, ScanWithoutPortsIsCompleteAtOnce)
{
    auto scanId = State.Start(false, 0, 0);
    EXPECT_NE(scanId, 0);
    EXPECT_FALSE(State.IsActive(scanId));
    ASSERT_EQ(Published.size(), 3);
    EXPECT_FALSE(Published.back()["scanning"].asBool());
}

TEST(TMakeBusScanItemsTest, ExtendedOnSerialPort)
{
    auto items = MakeBusScanItems(TSerialPortSettings(PORT_PATH), TBusScanType::Extended, {});

    ASSERT_EQ(items.size(), 24);
    for (const auto& item: items) {
        EXPECT_EQ(item.Type, TBusScanType::Extended);
        ASSERT_TRUE(item.SerialSettings);
        EXPECT_EQ(item.SerialSettings->DataBits, 8);
        EXPECT_EQ(item.SerialSettings->StopBits, 2);
        EXPECT_TRUE(item.SlaveIds.empty());
    }
    std::vector<std::string> noParity =
        {"9600 N2", "115200 N2", "57600 N2", "1200 N2", "2400 N2", "4800 N2", "19200 N2", "38400 N2"};
    EXPECT_EQ(Describe(items.cbegin(), items.cbegin() + 8), noParity);
    EXPECT_EQ(Describe(items[8]), "9600 E2");
    EXPECT_EQ(Describe(items[16]), "9600 O2");
}

TEST(TMakeBusScanItemsTest, ExtendedOnTcpPort)
{
    auto items = MakeBusScanItems(TFramedTcpPortSettings{TTcpPortSettings("192.168.1.10", 23), false},
                                  TBusScanType::Extended,
                                  {});

    ASSERT_EQ(items.size(), 1);
    EXPECT_EQ(items[0].Type, TBusScanType::Extended);
    EXPECT_FALSE(items[0].SerialSettings);
}

TEST(TMakeBusScanItemsTest, StandardOnSerialPort)
{
    auto items = MakeBusScanItems(TSerialPortSettings(PORT_PATH), TBusScanType::Standard, {});

    ASSERT_EQ(items.size(), 48);
    for (const auto& item: items) {
        EXPECT_EQ(item.Type, TBusScanType::Standard);
        EXPECT_EQ(Sorted(item.SlaveIds), AllSlaveIdsExcept());
    }
    std::vector<std::string> noParity = {"9600 N2",
                                         "115200 N2",
                                         "57600 N2",
                                         "9600 N1",
                                         "115200 N1",
                                         "57600 N1",
                                         "1200 N2",
                                         "2400 N2",
                                         "4800 N2",
                                         "19200 N2",
                                         "38400 N2",
                                         "1200 N1",
                                         "2400 N1",
                                         "4800 N1",
                                         "19200 N1",
                                         "38400 N1"};
    EXPECT_EQ(Describe(items.cbegin(), items.cbegin() + 16), noParity);
}

TEST(TMakeBusScanItemsTest, StandardOnTcpPort)
{
    auto items = MakeBusScanItems(TFramedTcpPortSettings{TTcpPortSettings("192.168.1.10", 502), true},
                                  TBusScanType::Standard,
                                  {});

    ASSERT_EQ(items.size(), 1);
    EXPECT_FALSE(items[0].SerialSettings);
    EXPECT_EQ(Sorted(items[0].SlaveIds), AllSlaveIdsExcept());
}

TEST(TMakeBusScanItemsTest, ExtendedAndStandard)
{
    auto items = MakeBusScanItems(TSerialPortSettings(PORT_PATH), TBusScanType::ExtendedAndStandard, {});

    ASSERT_EQ(items.size(), 72);
    EXPECT_EQ(items[23].Type, TBusScanType::Extended);
    EXPECT_EQ(items[24].Type, TBusScanType::Standard);
}

//! All the settings are tried with the given addresses first, then with the rest of them
TEST(TMakeBusScanItemsTest, BootloaderOnSerialPort)
{
    auto items = MakeBusScanItems(TSerialPortSettings(PORT_PATH), TBusScanType::Bootloader, {98});

    ASSERT_EQ(items.size(), 96);
    for (size_t i = 0; i < 48; ++i) {
        EXPECT_EQ(items[i].Type, TBusScanType::Bootloader);
        EXPECT_EQ(items[i].SlaveIds, std::vector<uint8_t>{98});
        EXPECT_EQ(Describe(items[i]), Describe(items[i + 48]));
        EXPECT_EQ(Sorted(items[i + 48].SlaveIds), AllSlaveIdsExcept(98));
    }
}

TEST(TMakeBusScanItemsTest, BootloaderOnSerialPortWithoutOutOfOrderAddresses)
{
    auto items = MakeBusScanItems(TSerialPortSettings(PORT_PATH), TBusScanType::Bootloader, {});

    ASSERT_EQ(items.size(), 48);
    EXPECT_EQ(Sorted(items[0].SlaveIds), AllSlaveIdsExcept());
}

TEST(TMakeBusScanItemsTest, BootloaderOnTcpPort)
{
    auto items = MakeBusScanItems(TFramedTcpPortSettings{TTcpPortSettings("192.168.1.10", 23), false},
                                  TBusScanType::Bootloader,
                                  {98});

    ASSERT_EQ(items.size(), 1);
    ASSERT_EQ(items[0].SlaveIds.size(), 246);
    EXPECT_EQ(items[0].SlaveIds[0], 98);
    EXPECT_EQ(Sorted(items[0].SlaveIds), AllSlaveIdsExcept());
}

class TBusScanTaskTest: public TSerialDeviceTest, public TModbusExpectationsBase
{
protected:
    void SetUp() override
    {
        SelectModbusType(MODBUS_RTU);
        TSerialDeviceTest::SetUp();
        SerialPort->LogSerialPortSettings(true);
        State = std::make_shared<TBusScanState>([this](const std::string& payload) { LastState = ParseJson(payload); });
    }

    PExpector Expector() const override
    {
        return SerialPort;
    }

    PFeaturePort MakePort(bool fastModbusDisabled = false)
    {
        return std::make_shared<TFeaturePort>(SerialPort, false, false, fastModbusDisabled);
    }

    std::shared_ptr<TBusScanSerialClientTask> MakeTask(const TPortSettings& portSettings,
                                                       const std::vector<TBusScanItem>& items)
    {
        auto scanId = State->Start(false, 1, items.size());
        return std::make_shared<TBusScanSerialClientTask>(State, scanId, portSettings, items);
    }

    //! Runs the task as a serial client does till it is over
    ISerialClientTask::TRunResult RunTask(ISerialClientTask& task, PFeaturePort port)
    {
        TSerialClientDeviceAccessHandler accessHandler(nullptr);
        for (size_t i = 0; i < 100; ++i) {
            auto res = task.Run(port, accessHandler, {});
            if (res != ISerialClientTask::TRunResult::CONTINUE) {
                return res;
            }
        }
        ADD_FAILURE() << "The task does not end";
        return ISerialClientTask::TRunResult::CONTINUE;
    }

    std::vector<int> StringRegs(const std::string& s, size_t regCount)
    {
        std::vector<int> res;
        for (size_t i = 0; i < regCount; ++i) {
            res.push_back(0x00);
            res.push_back(i < s.size() ? s[i] : 0x00);
        }
        return res;
    }

    std::vector<int> ReadRequest(uint16_t addr, uint16_t count)
    {
        return {0x03, addr >> 8, addr & 0xFF, count >> 8, count & 0xFF};
    }

    void ExpectRead(uint8_t slaveId, uint16_t addr, uint16_t count, const std::vector<int>& data)
    {
        std::vector<int> response = {0x03, count * 2};
        response.insert(response.end(), data.begin(), data.end());
        SerialPort->Expect(WrapPDU(ReadRequest(addr, count), slaveId), WrapPDU(response, slaveId), __func__);
    }

    void ExpectReadNoResponse(uint8_t slaveId, uint16_t addr, uint16_t count)
    {
        SerialPort->ExpectNoResponse(WrapPDU(ReadRequest(addr, count), slaveId), __func__);
    }

    void ExpectReadException(uint8_t slaveId, uint16_t addr, uint16_t count, int exceptionCode)
    {
        SerialPort->Expect(WrapPDU(ReadRequest(addr, count), slaveId),
                           WrapPDU({0x83, exceptionCode}, slaveId),
                           __func__);
    }

    //! A bootloader gives its version only as a whole and does not answer a partial read
    void ExpectBootloaderMode(uint8_t slaveId)
    {
        ExpectRead(slaveId,
                   FwRegisters::BOOTLOADER_VERSION_ADDR,
                   FwRegisters::BOOTLOADER_VERSION_FULL_COUNT,
                   StringRegs("1.5.0", FwRegisters::BOOTLOADER_VERSION_FULL_COUNT));
        ExpectReadNoResponse(slaveId, FwRegisters::BOOTLOADER_VERSION_ADDR, FwRegisters::BOOTLOADER_VERSION_COUNT);
    }

    //! The reads of port/Scan and device/Probe in their order
    void ExpectDeviceDetails(std::function<void(uint16_t, uint16_t, const std::vector<int>&)> expectRead)
    {
        expectRead(200, 20, StringRegs("WBMR6C", 20));
        expectRead(290, 12, StringRegs("mr6cG", 12));
        expectRead(110, 1, {0x00, 0x60});
        expectRead(112, 1, {0x00, 0x01});
        expectRead(111, 1, {0x00, 0x00});
        expectRead(250, 16, StringRegs("1.2.3", 16));
    }

    std::vector<int> FastModbusHeader(int subCommand, uint32_t sn)
    {
        return {0x60,
                subCommand,
                static_cast<int>((sn >> 24) & 0xFF),
                static_cast<int>((sn >> 16) & 0xFF),
                static_cast<int>((sn >> 8) & 0xFF),
                static_cast<int>(sn & 0xFF)};
    }

    void ExpectFastModbusRead(uint32_t sn, uint16_t addr, uint16_t count, const std::vector<int>& data)
    {
        auto request = FastModbusHeader(0x08, sn);
        auto readRequest = ReadRequest(addr, count);
        request.insert(request.end(), readRequest.begin(), readRequest.end());
        auto response = FastModbusHeader(0x09, sn);
        response.push_back(0x03);
        response.push_back(count * 2);
        response.insert(response.end(), data.begin(), data.end());
        SerialPort->Expect(WrapPDU(request, FAST_MODBUS_ADDRESS), WrapPDU(response, FAST_MODBUS_ADDRESS), __func__);
    }

    static constexpr uint8_t SLAVE_ID = 42;
    static constexpr uint8_t FAST_MODBUS_ADDRESS = 0xFD;
    static constexpr uint32_t SN = 1234567;

    std::shared_ptr<TBusScanState> State;
    Json::Value LastState;
};

//! SOFT-7958: a bootloader answers whatever the stop bits are, the device is listed once
TEST_F(TBusScanTaskTest, BootloaderDeviceIsFoundOnceWithAnyStopBits)
{
    ExpectBootloaderMode(SLAVE_ID);
    ExpectRead(SLAVE_ID, 290, 12, StringRegs("map12h", 12));
    ExpectBootloaderMode(SLAVE_ID);

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Bootloader, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID}},
                          {TBusScanType::Bootloader, TSerialPortConnectionSettings(9600, 'N', 8, 1), {SLAVE_ID}}});
    EXPECT_EQ(RunTask(*task, MakePort()), ISerialClientTask::TRunResult::OK);

    EXPECT_FALSE(LastState["scanning"].asBool());
    ASSERT_EQ(LastState["devices"].size(), 1);
    const auto& device = LastState["devices"][0];
    EXPECT_EQ(device["uuid"].asString(), "bl42/dev/ttyRS485-1");
    EXPECT_TRUE(device["bootloader_mode"].asBool());
    EXPECT_EQ(device["title"].asString(), "map12h");
    EXPECT_EQ(device["fw_signature"].asString(), "map12h");
    EXPECT_TRUE(device["sn"].isNull());
    EXPECT_EQ(device["port"]["path"].asString(), PORT_PATH);
    EXPECT_EQ(DescribeCfg(device["cfg"]), "42 9600 8N2");
    EXPECT_EQ(device["errors"].size(), 0);
}

TEST_F(TBusScanTaskTest, BootloaderScanSkipsDeviceInFirmware)
{
    ExpectRead(SLAVE_ID,
               FwRegisters::BOOTLOADER_VERSION_ADDR,
               FwRegisters::BOOTLOADER_VERSION_FULL_COUNT,
               StringRegs("1.5.0", FwRegisters::BOOTLOADER_VERSION_FULL_COUNT));
    ExpectRead(SLAVE_ID,
               FwRegisters::BOOTLOADER_VERSION_ADDR,
               FwRegisters::BOOTLOADER_VERSION_COUNT,
               StringRegs("1.5.0", FwRegisters::BOOTLOADER_VERSION_COUNT));

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Bootloader, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID}}});
    RunTask(*task, MakePort());

    EXPECT_EQ(LastState["devices"].size(), 0);
}

//! A device in the bootloader behind a gateway gets the default connection settings
TEST_F(TBusScanTaskTest, BootloaderScanOnTcpPort)
{
    ExpectBootloaderMode(SLAVE_ID);
    ExpectReadNoResponse(SLAVE_ID, 290, 12);

    auto task = MakeTask(TFramedTcpPortSettings{TTcpPortSettings("192.168.1.10", 23), false},
                         {{TBusScanType::Bootloader, std::nullopt, {SLAVE_ID}}});
    RunTask(*task, std::make_shared<TFeaturePort>(SerialPort, false, false, false, true));

    ASSERT_EQ(LastState["devices"].size(), 1);
    const auto& device = LastState["devices"][0];
    EXPECT_EQ(device["uuid"].asString(), "bl42192.168.1.10:23");
    EXPECT_EQ(device["port"]["path"].asString(), "192.168.1.10:23");
    EXPECT_EQ(device["title"].asString(), "Unknown");
    EXPECT_EQ(DescribeCfg(device["cfg"]), "42 9600 8N2");
    ASSERT_EQ(device["errors"].size(), 1);
    EXPECT_EQ(device["errors"][0]["id"].asString(), "com.wb.serial_driver.device.read_fw_signature_error");
}

//! The connection settings of the device are read from it
TEST_F(TBusScanTaskTest, StandardScanReadsFoundDevice)
{
    ExpectReadNoResponse(43, 270, 2);
    ExpectRead(SLAVE_ID, 270, 2, {0x00, 0x12, 0xD6, 0x87});
    ExpectDeviceDetails([this](uint16_t addr, uint16_t count, const std::vector<int>& data) {
        ExpectRead(SLAVE_ID, addr, count, data);
    });

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Standard, TSerialPortConnectionSettings(9600, 'N', 8, 2), {43, SLAVE_ID}}});
    EXPECT_EQ(RunTask(*task, MakePort()), ISerialClientTask::TRunResult::OK);

    ASSERT_EQ(LastState["devices"].size(), 1);
    const auto& device = LastState["devices"][0];
    EXPECT_EQ(device["uuid"].asString(), "1234567");
    EXPECT_EQ(device["sn"].asString(), "1234567");
    EXPECT_EQ(device["title"].asString(), "WBMR6C");
    EXPECT_EQ(device["device_signature"].asString(), "WBMR6C");
    EXPECT_EQ(device["fw_signature"].asString(), "mr6cG");
    EXPECT_FALSE(device["bootloader_mode"].asBool());
    EXPECT_EQ(DescribeCfg(device["cfg"]), "42 9600 8N1");
    EXPECT_EQ(device["fw"], ParseJson(R"({"version": "1.2.3", "ext_support": false, "fast_modbus_command": null})"));
}

//! The settings Fast Modbus reads are replaced with those of the port, except the address
TEST_F(TBusScanTaskTest, FastModbusScanReadsFoundDevice)
{
    SerialPort->Expect(WrapPDU({0x60, 0x01}, FAST_MODBUS_ADDRESS),
                       WrapPDU({0x60, 0x03, 0x00, 0x12, 0xD6, 0x87, SLAVE_ID}, FAST_MODBUS_ADDRESS),
                       "ScanStart");
    ExpectDeviceDetails([this](uint16_t addr, uint16_t count, const std::vector<int>& data) {
        ExpectFastModbusRead(SN, addr, count, data);
    });
    SerialPort->Expect(WrapPDU({0x60, 0x02}, FAST_MODBUS_ADDRESS),
                       WrapPDU({0x60, 0x04}, FAST_MODBUS_ADDRESS),
                       "ScanNext");

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Extended, TSerialPortConnectionSettings(9600, 'N', 8, 2), {}}});
    EXPECT_EQ(RunTask(*task, MakePort()), ISerialClientTask::TRunResult::OK);

    ASSERT_EQ(LastState["devices"].size(), 1);
    const auto& device = LastState["devices"][0];
    EXPECT_EQ(device["sn"].asString(), "1234567");
    EXPECT_EQ(device["title"].asString(), "WBMR6C");
    EXPECT_EQ(DescribeCfg(device["cfg"]), "42 9600 8N2");
    EXPECT_EQ(device["fw"], ParseJson(R"({"version": "1.2.3", "ext_support": true, "fast_modbus_command": 96})"));
}

TEST_F(TBusScanTaskTest, FastModbusScanIsSkippedOnPortWithoutIt)
{
    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Extended, TSerialPortConnectionSettings(9600, 'N', 8, 2), {}}});
    EXPECT_EQ(RunTask(*task, MakePort(true)), ISerialClientTask::TRunResult::OK);

    EXPECT_FALSE(LastState["scanning"].asBool());
    EXPECT_EQ(LastState["devices"].size(), 0);
}

//! The error of an address does not stop the scan of the port
TEST_F(TBusScanTaskTest, AddressErrorIsSkipped)
{
    ExpectReadException(SLAVE_ID, FwRegisters::BOOTLOADER_VERSION_ADDR, FwRegisters::BOOTLOADER_VERSION_FULL_COUNT, 2);
    ExpectBootloaderMode(43);
    ExpectRead(43, 290, 12, StringRegs("map12h", 12));

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Bootloader, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID, 43}}});
    RunTask(*task, MakePort());

    ASSERT_EQ(LastState["devices"].size(), 1);
    EXPECT_EQ(LastState["devices"][0]["cfg"]["slave_id"].asInt(), 43);
    EXPECT_TRUE(LastState["error"].isNull());
}

//! The rest of the items are not scanned
TEST_F(TBusScanTaskTest, PortOpenErrorFailsPort)
{
    SerialPort->SetAllowOpen(false);

    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Standard, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID}},
                          {TBusScanType::Standard, TSerialPortConnectionSettings(115200, 'N', 8, 2), {SLAVE_ID}}});
    EXPECT_EQ(RunTask(*task, MakePort()), ISerialClientTask::TRunResult::OK);

    EXPECT_FALSE(LastState["scanning"].asBool());
    EXPECT_EQ(LastState["error"]["metadata"]["failed_ports"], ParseJson(R"(["/dev/ttyRS485-1 9600 8N2"])"));
}

TEST_F(TBusScanTaskTest, StoppedScanTaskDoesNothing)
{
    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Standard, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID}}});
    State->Stop();

    TSerialClientDeviceAccessHandler accessHandler(nullptr);
    EXPECT_EQ(task->Run(MakePort(), accessHandler, {}), ISerialClientTask::TRunResult::OK);
}

//! A task is cancelled when the configuration is changed or the service is stopped
TEST_F(TBusScanTaskTest, CancelledTaskFailsPort)
{
    auto task = MakeTask(TSerialPortSettings(PORT_PATH),
                         {{TBusScanType::Standard, TSerialPortConnectionSettings(9600, 'N', 8, 2), {SLAVE_ID}}});
    task->Cancel();

    TSerialClientDeviceAccessHandler accessHandler(nullptr);
    EXPECT_EQ(task->Run(MakePort(), accessHandler, {}), ISerialClientTask::TRunResult::OK);
    EXPECT_FALSE(LastState["scanning"].asBool());
    EXPECT_EQ(LastState["error"]["metadata"]["failed_ports"], ParseJson(R"(["/dev/ttyRS485-1"])"));
}
