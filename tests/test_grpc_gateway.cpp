#include "grpc_gateway.hpp"

#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>

#include <array>
#include <barrier>
#include <chrono>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

class GrpcGateway : public testing::Test {
protected:
    OrderQueue queue;
    OrderBookServiceImpl service{queue};
    std::unique_ptr<grpc::Server> server;
    std::unique_ptr<orderbook::OrderBookService::Stub> stub;

    void SetUp() override {
        grpc::ServerBuilder builder;
        builder.RegisterService(&service);
        server = builder.BuildAndStart();
        ASSERT_NE(server, nullptr);
        stub = orderbook::OrderBookService::NewStub(server->InProcessChannel({}));
    }

    void TearDown() override {
        if (server) server->Shutdown();
    }

    static orderbook::OrderRequest request(uint64_t id) {
        orderbook::OrderRequest req;
        req.set_order_id(id);
        req.set_symbol("A");
        req.set_side("BUY");
        req.set_type("LIMIT");
        req.set_price(500);
        req.set_quantity(10);
        req.set_timestamp(id);
        return req;
    }

    grpc::Status place(const orderbook::OrderRequest& req) {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + 5s);
        orderbook::OrderResponse resp;
        auto status = stub->PlaceOrder(&context, req, &resp);
        if (status.ok()) {
            EXPECT_EQ(resp.order_id(), req.order_id());
            EXPECT_EQ(resp.status(), "ACCEPTED");
        }
        return status;
    }
};

TEST_F(GrpcGateway, ConcurrentUnaryAndStreamingPreserveClientOrder) {
    constexpr size_t clients = 4;
    constexpr size_t per_client = 64;
    std::barrier start(clients);
    std::array<std::thread, clients> workers;
    for (size_t client = 0; client < clients; ++client) {
        workers[client] = std::thread([&, client] {
            start.arrive_and_wait();
            const uint64_t first = client * per_client + 1;
            if (client % 2 == 0) {
                for (size_t i = 0; i < per_client; ++i)
                    ASSERT_TRUE(place(request(first + i)).ok());
                return;
            }

            grpc::ClientContext context;
            context.set_deadline(std::chrono::system_clock::now() + 10s);
            auto stream = stub->StreamOrders(&context);
            for (size_t i = 0; i < per_client; ++i) {
                orderbook::OrderResponse resp;
                ASSERT_TRUE(stream->Write(request(first + i)));
                ASSERT_TRUE(stream->Read(&resp));
                EXPECT_EQ(resp.order_id(), first + i);
                EXPECT_EQ(resp.status(), "ACCEPTED");
            }
            ASSERT_TRUE(stream->WritesDone());
            EXPECT_TRUE(stream->Finish().ok());
        });
    }
    for (auto& worker : workers) worker.join();

    std::array<size_t, clients> seen{};
    for (size_t i = 0; i < clients * per_client; ++i) {
        auto event = queue.pop();
        ASSERT_TRUE(event);
        const size_t client = (event->id - 1) / per_client;
        ASSERT_LT(client, clients);
        EXPECT_EQ(event->id, client * per_client + ++seen[client]);
        EXPECT_EQ(event->timestamp, event->id);
    }
    for (size_t count : seen) EXPECT_EQ(count, per_client);
    EXPECT_TRUE(queue.empty());
}

TEST_F(GrpcGateway, SaturationRejectsWithoutBlockingAndStreamRecovers) {
    OrderEvent event{};
    for (size_t i = 0; i < queue.capacity(); ++i) {
        event.id = i + 1;
        ASSERT_TRUE(queue.try_submit(event));
    }

    const uint64_t next = queue.capacity() + 1;
    ASSERT_EQ(place(request(next)).error_code(), grpc::StatusCode::RESOURCE_EXHAUSTED);

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + 5s);
    auto stream = stub->StreamOrders(&context);
    orderbook::OrderResponse resp;
    ASSERT_TRUE(stream->Write(request(next + 1)));
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_EQ(resp.order_id(), next + 1);
    EXPECT_EQ(resp.status(), "QUEUE_FULL");

    auto first = queue.pop();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->id, 1u);
    ASSERT_TRUE(stream->Write(request(next + 2)));
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_EQ(resp.order_id(), next + 2);
    EXPECT_EQ(resp.status(), "ACCEPTED");
    ASSERT_TRUE(stream->WritesDone());
    EXPECT_TRUE(stream->Finish().ok());

    for (size_t i = 2; i <= queue.capacity(); ++i) {
        auto item = queue.pop();
        ASSERT_TRUE(item);
        ASSERT_EQ(item->id, i);
    }
    auto last = queue.pop();
    ASSERT_TRUE(last);
    EXPECT_EQ(last->id, next + 2);
    EXPECT_TRUE(queue.empty());
    EXPECT_TRUE(place(request(next + 3)).ok());
}

TEST_F(GrpcGateway, SymbolBindingIsSharedAcrossMethods) {
    ASSERT_TRUE(place(request(1)).ok());
    auto wrong = request(2);
    wrong.set_symbol("B");
    EXPECT_EQ(place(wrong).error_code(), grpc::StatusCode::INVALID_ARGUMENT);

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + 5s);
    auto stream = stub->StreamOrders(&context);
    ASSERT_TRUE(stream->Write(wrong));
    stream->WritesDone();
    EXPECT_EQ(stream->Finish().error_code(), grpc::StatusCode::INVALID_ARGUMENT);
    auto only = queue.pop();
    ASSERT_TRUE(only);
    EXPECT_EQ(only->id, 1u);
    EXPECT_TRUE(queue.empty());
}

TEST_F(GrpcGateway, ConcurrentCallsCompeteForLastSlot) {
    for (size_t i = 1; i < queue.capacity(); ++i)
        ASSERT_TRUE(queue.try_submit(OrderEvent{}));

    constexpr size_t clients = 8;
    std::barrier start(clients);
    std::array<std::thread, clients> workers;
    std::array<grpc::StatusCode, clients> results{};
    for (size_t i = 0; i < clients; ++i) {
        workers[i] = std::thread([&, i] {
            start.arrive_and_wait();
            results[i] = place(request(i + 1)).error_code();
        });
    }
    for (auto& worker : workers) worker.join();

    uint64_t winner = 0;
    for (size_t i = 0; i < clients; ++i) {
        if (results[i] == grpc::StatusCode::OK) {
            EXPECT_EQ(winner, 0u);
            winner = i + 1;
        } else {
            EXPECT_EQ(results[i], grpc::StatusCode::RESOURCE_EXHAUSTED);
        }
    }
    ASSERT_NE(winner, 0u);
    for (size_t i = 1; i < queue.capacity(); ++i) {
        auto item = queue.pop();
        ASSERT_TRUE(item);
        ASSERT_EQ(item->id, 0u);
    }
    auto last = queue.pop();
    ASSERT_TRUE(last);
    EXPECT_EQ(last->id, winner);
    EXPECT_TRUE(queue.empty());
}
