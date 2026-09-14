# 使用类模板和锁实现的线程安全内存池

这是一个独立的 C++17 项目，核心实现在 `include/thread_safe_memory_pool.h`。

```cpp
ThreadSafeMemoryPool<MyType, 128> pool;

MyType* object = pool.allocate(constructorArg1, constructorArg2);
// 使用 object
pool.deallocate(object);
```

- `T`：池中存放的对象类型，`allocate` 返回 `T*`，避免无类型指针误用。
- `ObjectsPerBlock`：每个内存块包含的对象数；空闲链表耗尽时自动扩容。
- `allocate(args...)`：取得槽位并直接调用 `T(args...)`，构造异常时自动归还槽位。
- `deallocate(ptr)`：调用析构函数并归还槽位；非法指针和重复释放返回 `false`。
- `size()`、`capacity()`、`blockCount()`：线程安全的状态查询。

块列表、空闲链表、槽位状态和计数器都由同一个 `std::mutex` 保护，没有使用
`std::atomic`。用户对象的构造和析构在锁外执行，避免它们重入内存池时死锁。

同一个对象仍然不能在缺少外部同步时被多个线程同时读写；内存池保证的是多个
线程并发申请、释放以及查询池状态时，池自身的数据结构不会发生数据竞争。

## 编译与运行

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

`main.cpp` 会启动 8 个线程，共构造并释放 16000 个含 `std::string` 的对象，检查
对象内容和最终存活计数，同时验证过度对齐类型、重复释放检测和构造异常回收。

CMake 中的 `thread_safe_memory_pool` 是一个 header-only `INTERFACE` 库目标；把该
目录作为子目录引入其他工程后，可以直接链接它：

```cmake
add_subdirectory(thread_safe_memory_pool)
target_link_libraries(your_target PRIVATE thread_safe_memory_pool)
```
