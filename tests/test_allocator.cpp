
#include "slab_allocator.hpp"
#include "order.hpp"
#include <gtest/gtest.h>
#include <unordered_set>

// ---- Test 1: basic allocate and deallocate ----
TEST(SlabAllocator, BasicAllocDealloc) {
    SlabAllocator<Order, 16> pool;

    EXPECT_EQ(pool.capacity(),  16u);
    EXPECT_EQ(pool.allocated(), 0u);
    EXPECT_EQ(pool.available(), 16u);

    Order* o = pool.allocate();
    ASSERT_NE(o, nullptr);
    EXPECT_EQ(pool.allocated(), 1u);
    EXPECT_EQ(pool.available(), 15u);

    pool.deallocate(o);
    EXPECT_EQ(pool.allocated(), 0u);
    EXPECT_EQ(pool.available(), 16u);
}

// ---- Test 2: pool exhaustion returns nullptr ----
TEST(SlabAllocator, ExhaustionReturnsNull) {
    SlabAllocator<Order, 4> pool;

    Order* a = pool.allocate();
    Order* b = pool.allocate();
    Order* c = pool.allocate();
    Order* d = pool.allocate();
    Order* e = pool.allocate();   // should be nullptr

    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    ASSERT_NE(c, nullptr);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(e, nullptr);        // pool full

    // free one, then allocate again — should succeed
    pool.deallocate(a);
    Order* f = pool.allocate();
    EXPECT_NE(f, nullptr);
}

// ---- Test 3: all pointers are unique ----
TEST(SlabAllocator, AllPointersUnique) {
    static constexpr size_t SZ = 64;
    SlabAllocator<Order, SZ> pool;

    std::unordered_set<Order*> ptrs;
    for (size_t i = 0; i < SZ; i++) {
        Order* o = pool.allocate();
        ASSERT_NE(o, nullptr);
        // no two allocations should return same pointer
        EXPECT_EQ(ptrs.count(o), 0u);
        ptrs.insert(o);
    }
}

// ---- Test 4: memory is reused after free ----
TEST(SlabAllocator, MemoryReused) {
    SlabAllocator<Order, 4> pool;

    Order* a = pool.allocate();
    void*  addr_a = a;
    pool.deallocate(a);

    // next allocation should reuse a's slot
    Order* b = pool.allocate();
    EXPECT_EQ(static_cast<void*>(b), addr_a);
}

// ---- Test 5: make() constructs object correctly ----
TEST(SlabAllocator, MakeConstructsObject) {
    SlabAllocator<Order, 8> pool;

    Order* o = pool.allocate();
    ASSERT_NE(o, nullptr);

    // use placement new to construct
    new (o) Order{};
    o->id            = 42;
    o->price         = 180050;
    o->quantity      = 100;
    o->remaining_qty = 100;
    o->side          = Side::BUY;
    o->type          = OrderType::LIMIT;

    EXPECT_EQ(o->id,    42u);
    EXPECT_EQ(o->price, 180050);
    EXPECT_EQ(o->side,  Side::BUY);

    pool.deallocate(o);
}

// ---- Test 6: allocate/free cycle many times ----
TEST(SlabAllocator, AllocFreeCycle) {
    SlabAllocator<Order, 8> pool;

    for (int round = 0; round < 1000; round++) {
        Order* o = pool.allocate();
        ASSERT_NE(o, nullptr);
        pool.deallocate(o);
        EXPECT_EQ(pool.allocated(), 0u);
    }
}

// ---- Test 7: pointer alignment ----
TEST(SlabAllocator, PointerAlignment) {
    SlabAllocator<Order, 8> pool;
    for (int i = 0; i < 8; i++) {
        Order* o = pool.allocate();
        ASSERT_NE(o, nullptr);
        // pointer must be aligned to alignof(Order) = 64
        EXPECT_EQ(reinterpret_cast<uintptr_t>(o) % alignof(Order), 0u);
    }
}

TEST(SlabAllocator, MakeAndDestroyReuseSlot) {
    SlabAllocator<Order, 1> pool;
    Order* first = pool.make();
    ASSERT_NE(first, nullptr);
    first->price = 500;
    EXPECT_EQ(pool.make(), nullptr);
    EXPECT_EQ(pool.allocated(), 1u);

    pool.destroy(first);
    EXPECT_TRUE(pool.empty());
    Order* second = pool.make();
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second, first);
    EXPECT_EQ(second->price, 0);
    EXPECT_EQ(second->prev, nullptr);
    EXPECT_EQ(second->next, nullptr);
    pool.destroy(second);
    EXPECT_EQ(pool.available(), 1u);
}

TEST(SlabAllocator, ConstructorFailureRestoresCapacity) {
    struct Item {
        uint64_t value;

        explicit Item(uint64_t n) : value(n) {
            if (n == 0) throw std::invalid_argument("zero");
        }
    };

    SlabAllocator<Item, 1> pool;
    EXPECT_THROW(pool.make(0), std::invalid_argument);
    EXPECT_TRUE(pool.empty());
    EXPECT_EQ(pool.available(), 1u);
    Item* item = pool.make(42);
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->value, 42u);
    pool.destroy(item);
}

TEST(SlabAllocator, OddSizedSlotsAlignFreeNodes) {
    struct Item {
        char data[sizeof(void*) + 1];
    };

    SlabAllocator<Item, 3> pool;
    Item* items[3];
    for (auto& item : items) {
        item = pool.make();
        ASSERT_NE(item, nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(item) % alignof(void*), 0u);
    }
    for (auto* item : items)
        pool.destroy(item);
    EXPECT_TRUE(pool.empty());
}

TEST(SlabAllocator, SupportsOverAlignedObjects) {
    struct alignas(8192) Item {
        uint64_t value;
    };

    SlabAllocator<Item, 2> pool;
    for (int i = 0; i < 2; ++i) {
        Item* item = pool.allocate();
        ASSERT_NE(item, nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(item) % alignof(Item), 0u);
    }
}

TEST(SlabAllocator, RejectForeignAndDuplicateReturns) {
    SlabAllocator<Order, 2> pool;
    SlabAllocator<Order, 1> other;
    Order* a = pool.make();
    Order* b = other.make();
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_FALSE(pool.destroy(b));
    EXPECT_FALSE(pool.deallocate(nullptr));
    EXPECT_EQ(pool.allocated(), 1u);
    ASSERT_TRUE(pool.destroy(a));
    EXPECT_FALSE(pool.destroy(a));
    EXPECT_EQ(pool.available(), 2u);
    EXPECT_TRUE(other.destroy(b));

    Order* first = pool.make();
    Order* second = pool.make();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_NE(first, second);
    EXPECT_TRUE(pool.full());
    EXPECT_TRUE(pool.destroy(first));
    EXPECT_TRUE(pool.destroy(second));
}
