#include "grpc_gateway.hpp"
#include "order_book.hpp"

#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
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

    std::vector<OrderEvent> processed;
    std::jthread engine;

    void start_engine() {
        engine = std::jthread([this](std::stop_token stop) {
            SlabAllocator<Order, 256> pool;
            PooledOrderBook<256> book(pool);
            std::vector<Trade> trades;
            while (!stop.stop_requested() || !queue.empty()) {
                auto item = queue.pop();
                if (!item) {
                    std::this_thread::yield();
                    continue;
                }
                processed.push_back(item->event);
                auto outcome = book.process_event(item->event, trades);
                if (item->reply)
                    item->reply->set_value({outcome, std::move(trades)});
            }
            EXPECT_TRUE(book.check_invariants());
        });
    }

    void stop_engine() {
        engine.request_stop();
        engine.join();
    }

    void SetUp() override {
        grpc::ServerBuilder builder;
        builder.RegisterService(&service);
        server = builder.BuildAndStart();
        ASSERT_NE(server, nullptr);
        stub = orderbook::OrderBookService::NewStub(server->InProcessChannel({}));
    }

    void TearDown() override {
        if (server) server->Shutdown();
        if (engine.joinable()) stop_engine();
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

    orderbook::OrderResponse execute(const orderbook::OrderRequest& req) {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + 5s);
        orderbook::OrderResponse resp;
        auto status = stub->PlaceOrder(&context, req, &resp);
        EXPECT_TRUE(status.ok()) << status.error_message();
        EXPECT_EQ(resp.order_id(), req.order_id());
        return resp;
    }

    grpc::Status place(const orderbook::OrderRequest& req) {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + 5s);
        orderbook::OrderResponse resp;
        auto status = stub->PlaceOrder(&context, req, &resp);
        if (status.ok()) {
            EXPECT_EQ(resp.order_id(), req.order_id());
            EXPECT_EQ(resp.status(), "RESTING");
        }
        return status;
    }
};

TEST_F(GrpcGateway, ConcurrentUnaryAndStreamingPreserveClientOrder) {
    start_engine();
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
                EXPECT_EQ(resp.status(), "RESTING");
            }
            ASSERT_TRUE(stream->WritesDone());
            EXPECT_TRUE(stream->Finish().ok());
        });
    }
    for (auto& worker : workers) worker.join();

    stop_engine();
    ASSERT_EQ(processed.size(), clients * per_client);
    std::array<size_t, clients> seen{};
    for (const auto& event : processed) {
        const size_t client = (event.id - 1) / per_client;
        ASSERT_LT(client, clients);
        EXPECT_EQ(event.id, client * per_client + ++seen[client]);
        EXPECT_EQ(event.timestamp, event.id);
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
    EXPECT_EQ(first->event.id, 1u);
    ASSERT_TRUE(stream->Write(request(next + 2)));
    start_engine();
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_EQ(resp.order_id(), next + 2);
    EXPECT_EQ(resp.status(), "RESTING");
    ASSERT_TRUE(stream->WritesDone());
    EXPECT_TRUE(stream->Finish().ok());

    EXPECT_TRUE(place(request(next + 3)).ok());
    stop_engine();
    ASSERT_EQ(processed.size(), queue.capacity() + 1);
    for (size_t i = 2; i <= queue.capacity(); ++i)
        ASSERT_EQ(processed[i - 2].id, i);
    EXPECT_EQ(processed[queue.capacity() - 1].id, next + 2);
    EXPECT_EQ(processed.back().id, next + 3);
    EXPECT_TRUE(queue.empty());
}

TEST_F(GrpcGateway, SymbolBindingIsSharedAcrossMethods) {
    start_engine();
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
    stop_engine();
    ASSERT_EQ(processed.size(), 1u);
    EXPECT_EQ(processed.front().id, 1u);
    EXPECT_TRUE(queue.empty());
}

TEST_F(GrpcGateway, ConcurrentCallsCompeteForLastSlot) {
    for (size_t i = 1; i < queue.capacity(); ++i)
        ASSERT_TRUE(queue.try_submit(OrderEvent{}));

    constexpr size_t clients = 8;
    std::barrier start(clients);
    std::array<std::thread, clients> workers;
    std::array<grpc::StatusCode, clients> results{};
    std::atomic<size_t> finished{0};
    for (size_t i = 0; i < clients; ++i) {
        workers[i] = std::thread([&, i] {
            start.arrive_and_wait();
            results[i] = place(request(i + 1)).error_code();
            ++finished;
        });
    }
    // Leave the consumer stopped until all losing callers have received backpressure.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (finished < clients - 1 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    EXPECT_EQ(finished.load(), clients - 1);
    start_engine();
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
    stop_engine();
    ASSERT_EQ(processed.size(), queue.capacity());
    for (size_t i = 0; i + 1 < queue.capacity(); ++i)
        ASSERT_EQ(processed[i].id, 0u);
    EXPECT_EQ(processed.back().id, winner);
    EXPECT_TRUE(queue.empty());
}

TEST_F(GrpcGateway, UnaryReportsFillsResidualAndCancellation) {
    start_engine();
    auto ask = request(1);
    ask.set_side("SELL");
    auto resting = execute(ask);
    EXPECT_TRUE(resting.accepted());
    EXPECT_EQ(resting.status(), "RESTING");
    EXPECT_EQ(resting.remaining_quantity(), 10u);
    EXPECT_EQ(resting.trades_size(), 0);

    auto bid = request(2);
    bid.set_price(501);
    bid.set_quantity(15);
    auto partial = execute(bid);
    EXPECT_TRUE(partial.accepted());
    EXPECT_EQ(partial.status(), "PARTIALLY_FILLED");
    EXPECT_EQ(partial.remaining_quantity(), 5u);
    ASSERT_EQ(partial.trades_size(), 1);
    const auto& trade = partial.trades(0);
    EXPECT_EQ(trade.buy_order_id(), 2u);
    EXPECT_EQ(trade.sell_order_id(), 1u);
    EXPECT_EQ(trade.price(), 500);
    EXPECT_EQ(trade.quantity(), 10u);
    EXPECT_EQ(trade.timestamp(), bid.timestamp());

    orderbook::OrderRequest cancel;
    cancel.set_symbol("A");
    cancel.set_type("CANCEL");
    cancel.set_order_id(2);
    auto cancelled = execute(cancel);
    EXPECT_TRUE(cancelled.accepted());
    EXPECT_EQ(cancelled.status(), "CANCELLED");
    EXPECT_EQ(cancelled.remaining_quantity(), 0u);
    EXPECT_EQ(cancelled.trades_size(), 0);
    auto missing = execute(cancel);
    EXPECT_FALSE(missing.accepted());
    EXPECT_EQ(missing.status(), "REJECTED");
    EXPECT_EQ(missing.rejection_reason(), "UNKNOWN_ID");
}

TEST_F(GrpcGateway, StreamReportsOrderedFillsAndMarketExpiry) {
    start_engine();
    auto bid = request(1);
    ASSERT_TRUE(place(bid).ok());
    bid.set_order_id(2);
    bid.set_price(501);
    ASSERT_TRUE(place(bid).ok());

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + 5s);
    auto stream = stub->StreamOrders(&context);
    auto sell = request(3);
    sell.set_side("SELL");
    sell.set_type("MARKET");
    sell.set_quantity(25);
    orderbook::OrderResponse resp;
    ASSERT_TRUE(stream->Write(sell));
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_EQ(resp.order_id(), 3u);
    EXPECT_TRUE(resp.accepted());
    EXPECT_EQ(resp.status(), "EXPIRED");
    EXPECT_EQ(resp.remaining_quantity(), 5u);
    ASSERT_EQ(resp.trades_size(), 2);
    EXPECT_EQ(resp.trades(0).buy_order_id(), 2u);
    EXPECT_EQ(resp.trades(0).price(), 501);
    EXPECT_EQ(resp.trades(1).buy_order_id(), 1u);
    EXPECT_EQ(resp.trades(1).price(), 500);

    sell.set_order_id(4);
    ASSERT_TRUE(stream->Write(sell));
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_EQ(resp.status(), "EXPIRED");
    EXPECT_EQ(resp.remaining_quantity(), 25u);
    EXPECT_EQ(resp.trades_size(), 0);

    sell.set_quantity(0);
    ASSERT_TRUE(stream->Write(sell));
    ASSERT_TRUE(stream->Read(&resp));
    EXPECT_FALSE(resp.accepted());
    EXPECT_EQ(resp.status(), "REJECTED");
    EXPECT_EQ(resp.rejection_reason(), "INVALID_QUANTITY");
    EXPECT_EQ(resp.remaining_quantity(), 0u);
    ASSERT_TRUE(stream->WritesDone());
    EXPECT_TRUE(stream->Finish().ok());
}

TEST_F(GrpcGateway, EngineCapacityRejectionAndFullFillAtCapacity) {
    start_engine();
    for (uint64_t id = 1; id <= 256; ++id)
        ASSERT_TRUE(place(request(id)).ok());

    auto extra = request(257);
    auto rejected = execute(extra);
    EXPECT_FALSE(rejected.accepted());
    EXPECT_EQ(rejected.status(), "REJECTED");
    EXPECT_EQ(rejected.rejection_reason(), "POOL_EXHAUSTED");

    extra.set_side("SELL");
    auto filled = execute(extra);
    EXPECT_TRUE(filled.accepted());
    EXPECT_EQ(filled.status(), "FILLED");
    EXPECT_EQ(filled.remaining_quantity(), 0u);
    ASSERT_EQ(filled.trades_size(), 1);
    EXPECT_EQ(filled.trades(0).buy_order_id(), 1u);
    EXPECT_TRUE(place(request(258)).ok());
}

TEST_F(GrpcGateway, InvalidInputsDoNotCreateOrders) {
    start_engine();
    auto invalid = request(1);
    invalid.set_type("INVALID");
    EXPECT_EQ(execute(invalid).rejection_reason(), "INVALID_TYPE");
    invalid.set_type("LIMIT");
    invalid.set_side("INVALID");
    EXPECT_EQ(execute(invalid).rejection_reason(), "INVALID_SIDE");
    invalid.set_side("BUY");
    invalid.set_price(0);
    EXPECT_EQ(execute(invalid).rejection_reason(), "INVALID_PRICE");
    EXPECT_TRUE(place(request(1)).ok());
}

TEST_F(GrpcGateway, DuplicateIDsHaveIndependentReplies) {
    start_engine();
    std::array<orderbook::OrderResponse, 2> replies;
    std::barrier start(2);
    auto send = [&](size_t index) {
        auto req = request(1);
        req.set_quantity(index + 1);
        start.arrive_and_wait();
        replies[index] = execute(req);
    };
    std::thread a(send, 0);
    std::thread b(send, 1);
    a.join();
    b.join();
    ASSERT_NE(replies[0].accepted(), replies[1].accepted());
    size_t winner = replies[0].accepted() ? 0 : 1;
    EXPECT_EQ(replies[winner].status(), "RESTING");
    EXPECT_EQ(replies[winner].remaining_quantity(), winner + 1);
    EXPECT_EQ(replies[1 - winner].rejection_reason(), "DUPLICATE_ID");
}

TEST_F(GrpcGateway, DisconnectAfterAdmissionDoesNotInvalidateOrder) {
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + 5s);
    grpc::Status status;
    std::thread client([&] {
        orderbook::OrderResponse response;
        status = stub->PlaceOrder(&context, request(1), &response);
    });
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (queue.empty() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    EXPECT_FALSE(queue.empty());
    context.TryCancel();
    client.join();
    EXPECT_EQ(status.error_code(), grpc::StatusCode::CANCELLED);

    start_engine();
    auto sell = request(2);
    sell.set_side("SELL");
    auto result = execute(sell);
    ASSERT_EQ(result.trades_size(), 1);
    EXPECT_EQ(result.trades(0).buy_order_id(), 1u);
}

// In-process gRPC closes the transport immediately on Shutdown, even with a deadline.
class GatewayShutdown : public GrpcGateway {
    void SetUp() override {
        grpc::ServerBuilder builder;
        int port = 0;
        builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
        builder.RegisterService(&service);
        server = builder.BuildAndStart();
        ASSERT_NE(server, nullptr);
        stub = orderbook::OrderBookService::NewStub(grpc::CreateChannel(
            "127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
    }
};

TEST_F(GatewayShutdown, ShutdownDrainsBacklogAndRejectsLateCalls) {
    for (uint64_t id = 1; id < OrderQueue::capacity(); ++id)
        ASSERT_TRUE(queue.try_submit(OrderEvent{.id = id, .type = OrderType::CANCEL}));

    grpc::Status result;
    std::thread client([&] { result = place(request(OrderQueue::capacity())); });
    // Wait for the RPC to occupy the final slot before starting the consumer.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (queue.size_approx() < OrderQueue::capacity() &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    service.stop_admission();
    EXPECT_FALSE(queue.drained());
    EXPECT_EQ(place(request(1)).error_code(), grpc::StatusCode::UNAVAILABLE);
    start_engine();
    server->Shutdown(std::chrono::system_clock::now() + 3s);
    server->Wait();
    client.join();
    stop_engine();
    EXPECT_TRUE(result.ok()) << result.error_message();
    EXPECT_TRUE(queue.drained());
    ASSERT_EQ(processed.size(), OrderQueue::capacity());
    for (size_t i = 0; i < processed.size(); ++i)
        EXPECT_EQ(processed[i].id, i + 1);
}

TEST_F(GatewayShutdown, ShutdownCancelsIdleStream) {
    start_engine();
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + 5s);
    auto stream = stub->StreamOrders(&context);
    ASSERT_TRUE(stream->Write(request(1)));
    orderbook::OrderResponse response;
    ASSERT_TRUE(stream->Read(&response));
    service.stop_admission();
    server->Shutdown(std::chrono::system_clock::now() + 100ms);
    server->Wait();
    auto status = stream->Finish();
    EXPECT_FALSE(status.ok());
    EXPECT_NE(status.error_code(), grpc::StatusCode::DEADLINE_EXCEEDED);
    EXPECT_TRUE(queue.drained());
}
