#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

// 按类型管理对象的线程安全内存池。共享状态只由互斥锁保护，不使用原子。
template <typename T, std::size_t ObjectsPerBlock = 256>
class ThreadSafeMemoryPool final
{
    static_assert(ObjectsPerBlock > 0, "ObjectsPerBlock 必须大于 0");
    static_assert(!std::is_void_v<T>, "内存池不能管理 void");
    static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>,
                  "内存池不能管理 const/volatile 类型");
    static_assert(std::is_nothrow_destructible_v<T>,
                  "为了安全回收对象，T 的析构函数必须是");

    // 空闲时保存 next，使用时整块区域放置一个 T。
    union alignas(T) Slot
    {
        std::byte storage[sizeof(T)];
        Slot* next;
    };

    enum class SlotState : unsigned char
    {
        free,
        constructing_or_destroying,
        alive
    };

    struct Block
    {
        Block()
            : slots(std::make_unique<Slot[]>(ObjectsPerBlock)),
              states(std::make_unique<SlotState[]>(ObjectsPerBlock))
        {
            for (std::size_t i = 0; i < ObjectsPerBlock; ++i)
            {
                states[i] = SlotState::free;
            }
        }

        Block(Block&&) noexcept = default;
        Block& operator=(Block&&) noexcept = default;
        Block(const Block&) = delete;
        Block& operator=(const Block&) = delete;

        std::unique_ptr<Slot[]> slots;
        std::unique_ptr<SlotState[]> states;
    };

public:
    // initialBlockCount 为 0 时采用懒分配。
    explicit ThreadSafeMemoryPool(std::size_t initialBlockCount = 1)
    {
        m_blocks.reserve(initialBlockCount);
        for (std::size_t i = 0; i < initialBlockCount; ++i)
        {
            addBlockLocked();
        }
    }

    ~ThreadSafeMemoryPool() noexcept
    {
        // 析构开始后，调用方必须保证没有其他线程再访问池。
        for (Block& block : m_blocks)
        {
            for (std::size_t i = 0; i < ObjectsPerBlock; ++i)
            {
                if (block.states[i] == SlotState::alive)
                {
                    objectFromSlot(&block.slots[i])->~T();
                }
            }
        }
    }

    ThreadSafeMemoryPool(const ThreadSafeMemoryPool&) = delete;
    ThreadSafeMemoryPool& operator=(const ThreadSafeMemoryPool&) = delete;
    ThreadSafeMemoryPool(ThreadSafeMemoryPool&&) = delete;
    ThreadSafeMemoryPool& operator=(ThreadSafeMemoryPool&&) = delete;

    // 取得槽位并直接构造 T。用户构造函数在锁外执行，避免重入死锁。
    template <typename... Args>
    T* allocate(Args&&... args)
    {
        Slot* slot = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            slot = reserveSlotLocked();
        }

        T* object = objectFromSlot(slot);
        try
        {
            object = new (static_cast<void*>(object)) T(std::forward<Args>(args)...);
        }
        catch (...)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            releaseSlotLocked(slot, SlotState::constructing_or_destroying);
            throw;
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            SlotState* state = findStateLocked(slot);
            *state = SlotState::alive;
            ++m_size;
        }
        return object;
    }

    // 成功销毁返回 true；非法指针和重复释放返回 false。
    bool deallocate(T* ptr) noexcept
    {
        if (ptr == nullptr)
        {
            return true;
        }

        Slot* slot = reinterpret_cast<Slot*>(ptr);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            SlotState* state = findStateLocked(slot);
            if (state == nullptr || *state != SlotState::alive)
            {
                return false;
            }
            *state = SlotState::constructing_or_destroying;
            --m_size;
        }

        // 用户析构函数也在锁外执行。
        ptr->~T();

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            releaseSlotLocked(slot, SlotState::constructing_or_destroying);
        }
        return true;
    }

    [[nodiscard]] bool owns(const T* ptr) const noexcept
    {
        if (ptr == nullptr)
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        return findStateLocked(reinterpret_cast<const Slot*>(ptr)) != nullptr;
    }

    [[nodiscard]] std::size_t size() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_size;
    }

    [[nodiscard]] std::size_t capacity() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_blocks.size() * ObjectsPerBlock;
    }

    [[nodiscard]] std::size_t blockCount() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_blocks.size();
    }

private:
    static T* objectFromSlot(Slot* slot) noexcept
    {
        return reinterpret_cast<T*>(slot);
    }

    void addBlockLocked()
    {
        m_blocks.emplace_back();
        Block& block = m_blocks.back();

        // emplace 成功后才改链表，申请失败时原有池状态不变。
        for (std::size_t i = 0; i < ObjectsPerBlock; ++i)
        {
            block.slots[i].next = m_freeList;
            m_freeList = &block.slots[i];
        }
    }

    Slot* reserveSlotLocked()
    {
        if (m_freeList == nullptr)
        {
            addBlockLocked();
        }

        Slot* slot = m_freeList;
        m_freeList = slot->next;
        SlotState* state = findStateLocked(slot);
        *state = SlotState::constructing_or_destroying;
        return slot;
    }

    void releaseSlotLocked(Slot* slot, SlotState expectedState) noexcept
    {
        SlotState* state = findStateLocked(slot);
        if (state == nullptr || *state != expectedState)
        {
            return;
        }
        *state = SlotState::free;
        slot->next = m_freeList;
        m_freeList = slot;
    }

    SlotState* findStateLocked(const Slot* slot) noexcept
    {
        return const_cast<SlotState*>(
            static_cast<const ThreadSafeMemoryPool*>(this)->findStateLocked(slot));
    }

    const SlotState* findStateLocked(const Slot* slot) const noexcept
    {
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(slot);
        constexpr std::size_t blockBytes = sizeof(Slot) * ObjectsPerBlock;

        for (const Block& block : m_blocks)
        {
            const std::uintptr_t begin =
                reinterpret_cast<std::uintptr_t>(block.slots.get());
            if (address < begin)
            {
                continue;
            }

            const std::uintptr_t offset = address - begin;
            if (offset < blockBytes && offset % sizeof(Slot) == 0)
            {
                return &block.states[offset / sizeof(Slot)];
            }
        }
        return nullptr;
    }

    mutable std::mutex m_mutex;
    std::vector<Block> m_blocks;
    Slot* m_freeList = nullptr;
    std::size_t m_size = 0;
};
