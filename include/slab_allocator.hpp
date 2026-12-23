
#pragma once

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <bitset>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <stdexcept>
#include <sys/mman.h>

template<typename T, size_t N>
class SlabAllocator {

    static_assert(
        std::is_trivially_destructible_v<T>,
        "SlabAllocator requires trivially destructible T"
    );

    struct FreeNode {
        FreeNode* next;
    };

    static_assert(sizeof(T) >= sizeof(FreeNode),
        "T must be at least as large as a free-list node");

    // Every slot alternates between a free-list node and a live T.
    struct alignas(std::max(alignof(T), alignof(FreeNode))) Slot {
        std::byte storage[sizeof(T)];
    };

    static constexpr size_t padding = alignof(Slot) - 1;
    static_assert(N > 0 && N <= (std::numeric_limits<size_t>::max() - padding) / sizeof(Slot));
    static constexpr size_t mapping_size = N * sizeof(Slot) + padding;

    void* mem_ = nullptr;
    FreeNode* free_head_ = nullptr;

    uintptr_t base_ = 0;
    std::bitset<N> in_use_;
    size_t allocated_ = 0;

public:

    SlabAllocator() {
        mem_ = mmap(
            nullptr,
            mapping_size,
            PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS

            #ifdef __linux__
            | MAP_POPULATE
            #endif
            ,
            -1,0
        );
        
        if(mem_ == MAP_FAILED) {
            throw std::runtime_error("SlabAllocator: mmap failed");
        }

        void* start = mem_;
        size_t space = mapping_size;
        std::align(alignof(Slot), N * sizeof(Slot), start, space);
        Slot* slots = ::new (start) Slot[N];
        base_ = reinterpret_cast<uintptr_t>(slots);
        for (size_t i = N; i-- > 0;)
            free_head_ = ::new (slots[i].storage) FreeNode{free_head_};
    }

    ~SlabAllocator() {
        if(mem_ != nullptr && mem_ != MAP_FAILED) {
            munmap(mem_, mapping_size);
        }
    }

    SlabAllocator(const SlabAllocator&)            = delete;
    SlabAllocator& operator=(const SlabAllocator&) = delete;

    T* allocate() {
        if(free_head_ == nullptr) {
            return nullptr;
        }

        FreeNode* node = free_head_;
        free_head_ = node->next;
        in_use_[(reinterpret_cast<uintptr_t>(node) - base_) / sizeof(Slot)] = true;
        allocated_++;

        return reinterpret_cast<T*>(node);
    }

    bool deallocate(T* ptr) {
        const uintptr_t offset = reinterpret_cast<uintptr_t>(ptr) - base_;
        if (!ptr || offset >= N * sizeof(Slot) || offset % sizeof(Slot) != 0)
            return false;

        const size_t index = offset / sizeof(Slot);
        if (!in_use_[index]) return false;

        in_use_[index] = false;
        free_head_ = ::new (static_cast<void*>(ptr)) FreeNode{free_head_};
        --allocated_;
        return true;
    }

    template<typename... Args>
    T* make(Args&&... args) {
        T* ptr = allocate();
        if(ptr == nullptr) return nullptr;

        try {
            return ::new (static_cast<void*>(ptr)) T(std::forward<Args>(args)...);
        } catch (...) {
            deallocate(ptr);
            throw;
        }
    }

    bool destroy(T* ptr) {
        // Constructing the free node ends the trivially destructible object's lifetime.
        return deallocate(ptr);
    }

    size_t allocated()  const { return allocated_; }
    size_t available()  const { return N - allocated_; }
    size_t capacity()   const { return N; }
    bool   full()       const { return free_head_ == nullptr; }
    bool   empty()      const { return allocated_ == 0; }
};
