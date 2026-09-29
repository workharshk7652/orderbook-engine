
#pragma once

#include <cstddef>
#include <cstdint>
#include <cassert>
#include <stdexcept>
#include <sys/mman.h>

template<typename T, size_t N>
class SlabAllocator {

    static_assert(
        __has_trivial_destructor(T) || std::is_trivially_destructible_v<T>,
        "SlabAllocator requires trivially destructible T"
    );

    struct FreeNode {
        FreeNode* next;
    };

    static_assert(sizeof(T) >= sizeof(FreeNode),
        "T must be as large as a pointer (8 bytes)");

    void*   mem_        = nullptr;
    size_t  mem_size_   = 0;

    FreeNode* free_head_ = nullptr;

    size_t  allocated_   = 0;
    size_t  capacity_    = N;

public:

    SlabAllocator() {
        mem_size_ = N * sizeof(T);

        mem_ = mmap(
            nullptr,
            mem_size_,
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

        build_free_list();
    }

    ~SlabAllocator() {
        if(mem_ != nullptr && mem_ != MAP_FAILED) {
            munmap(mem_, mem_size_);
        }
    }

    SlabAllocator(const SlabAllocator&)            = delete;
    SlabAllocator& operator=(const SlabAllocator&) = delete;

    T* allocate() {
        if(free_head_ == nullptr) {
            return nullptr;
        }

        FreeNode* node = free_head_;
        free_head_ = free_head_ -> next;
        allocated_++;

        return reinterpret_cast<T*>(node);
    }

    void deallocate(T* ptr) {
        if(ptr == nullptr) return;

        FreeNode* node = reinterpret_cast<FreeNode*>(ptr);
        node->next = free_head_;
        free_head_ = node;
        allocated_--;
    }

    template<typename... Args>
    T* make(Args&&... args) {
        T* ptr = allocate();
        if(ptr == nullptr) return nullptr;

        new (ptr) T(std::forward<Args>(args)...);
        return ptr;
    }

    void destroy(T* ptr) {
        if(ptr == nullptr) return;
        ptr->~T();
        deallocate(ptr);
    }

    size_t allocated()  const { return allocated_; }
    size_t available()  const { return capacity_ - allocated_; }
    size_t capacity()   const { return capacity_; }
    bool   full()       const { return free_head_ == nullptr; }
    bool   empty()      const { return allocated_ == 0; }

private:

    void build_free_list() {
        char* base = static_cast<char*>(mem_);
        free_head_ = nullptr;

        for(size_t i=N; i-- > 0;) {
            FreeNode* node = reinterpret_cast<FreeNode*>(
                base + i * sizeof(T)
            );
            node->next = free_head_;
            free_head_ = node;
        }
    }
};