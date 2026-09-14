#include "thread_safe_memory_pool.h"

#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

struct Message
{
    Message(int producer, int sequence)
        : producer(producer), sequence(sequence), text("message-" + std::to_string(sequence))
    {
    }

    int producer;
    int sequence;
    std::string text;
};

struct alignas(64) CacheLineObject
{
    explicit CacheLineObject(int value) : value(value) {}
    int value;
};

struct ThrowingObject
{
    explicit ThrowingObject(bool shouldThrow)
    {
        if (shouldThrow)
        {
            throw std::runtime_error("构造失败");
        }
    }
};

int main()
{
    constexpr int threadCount = 8;
    constexpr int objectsPerThread = 2000;

    ThreadSafeMemoryPool<Message, 128> pool;
    std::mutex startMutex;
    std::condition_variable startCondition;
    bool start = false;

    std::mutex resultMutex;
    bool valuesAreCorrect = true;
    std::vector<std::thread> workers;
    workers.reserve(threadCount);

    for (int threadId = 0; threadId < threadCount; ++threadId)
    {
        workers.emplace_back([&, threadId] {
            {
                std::unique_lock<std::mutex> lock(startMutex);
                startCondition.wait(lock, [&] { return start; });
            }

            std::vector<Message*> messages;
            messages.reserve(objectsPerThread);
            for (int i = 0; i < objectsPerThread; ++i)
            {
                messages.push_back(pool.allocate(threadId, i));
            }

            bool localResult = true;
            for (int i = objectsPerThread - 1; i >= 0; --i)
            {
                Message* message = messages[static_cast<std::size_t>(i)];
                localResult = localResult && message->producer == threadId;
                localResult = localResult && message->sequence == i;
                localResult = localResult && pool.deallocate(message);
            }

            if (!localResult)
            {
                std::lock_guard<std::mutex> lock(resultMutex);
                valuesAreCorrect = false;
            }
        });
    }

    {
        std::lock_guard<std::mutex> lock(startMutex);
        start = true;
    }
    startCondition.notify_all();

    for (std::thread& worker : workers)
    {
        worker.join();
    }

    // 检查过度对齐、重复释放和构造异常时的槽位回收。
    ThreadSafeMemoryPool<CacheLineObject, 2> alignedPool;
    CacheLineObject* aligned = alignedPool.allocate(42);
    const bool alignmentIsCorrect =
        reinterpret_cast<std::uintptr_t>(aligned) % alignof(CacheLineObject) == 0;
    const bool firstFreeSucceeds = alignedPool.deallocate(aligned);
    const bool doubleFreeIsRejected = !alignedPool.deallocate(aligned);

    ThreadSafeMemoryPool<ThrowingObject, 1> throwingPool;
    bool constructorRollbackWorks = false;
    try
    {
        throwingPool.allocate(true);
    }
    catch (const std::runtime_error&)
    {
        constructorRollbackWorks = throwingPool.size() == 0;
        ThrowingObject* object = throwingPool.allocate(false);
        constructorRollbackWorks = constructorRollbackWorks && throwingPool.deallocate(object);
    }

    std::cout << "并发测试: " << (valuesAreCorrect ? "通过" : "失败") << '\n';
    std::cout << "对齐/重复释放测试: "
              << (alignmentIsCorrect && firstFreeSucceeds && doubleFreeIsRejected ? "通过" : "失败")
              << '\n';
    std::cout << "构造异常回收测试: " << (constructorRollbackWorks ? "通过" : "失败") << '\n';
    std::cout << "存活对象: " << pool.size() << '\n';
    std::cout << "容量: " << pool.capacity() << '\n';
    std::cout << "内存块数: " << pool.blockCount() << '\n';

    const bool allPassed = valuesAreCorrect && pool.size() == 0 && alignmentIsCorrect &&
                           firstFreeSucceeds && doubleFreeIsRejected && constructorRollbackWorks;
    return allPassed ? 0 : 1;
}
