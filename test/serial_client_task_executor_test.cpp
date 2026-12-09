#include <future>

#include <gtest/gtest.h>

#include "fake_serial_port.h"
#include "port/feature_port.h"
#include "serial_client_task_executor.h"

namespace
{
    class TSteppedTask: public ISerialClientTask
    {
    public:
        explicit TSteppedTask(size_t stepsCount): StepsCount(stepsCount)
        {}

        ISerialClientTask::TRunResult Run(PFeaturePort port,
                                          TSerialClientDeviceAccessHandler& lastAccessedDevice,
                                          const std::list<PSerialDevice>& polledDevices) override
        {
            if (++Steps < StepsCount) {
                return ISerialClientTask::TRunResult::CONTINUE;
            }
            Done.set_value();
            return ISerialClientTask::TRunResult::OK;
        }

        size_t StepsCount;
        size_t Steps = 0;
        std::promise<void> Done;
    };
}

class TSerialClientTaskExecutorTest: public WBMQTT::Testing::TLoggedFixture
{};

TEST_F(TSerialClientTaskExecutorTest, SteppedTaskRunsTillItEnds)
{
    auto task = std::make_shared<TSteppedTask>(3);
    auto done = task->Done.get_future();
    {
        // The executor closes the port when it has no tasks
        auto port = std::make_shared<TFakeSerialPort>(*this, "<executor>");
        port->Open();
        TSerialClientTaskExecutor executor(std::make_shared<TFeaturePort>(port, false));
        executor.AddTask(task);
        ASSERT_EQ(done.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    }
    EXPECT_EQ(task->Steps, 3);
}
