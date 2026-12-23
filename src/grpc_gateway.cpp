
#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include "grpc_gateway.hpp"

#include "order.grpc.pb.h"
#include "order.pb.h"

#include <grpcpp/grpcpp.h>
#include <grpcpp/server_builder.h>

#include <iostream>
#include <memory>
#include <mutex>
#include <thread>    // std::this_thread::yield

// -------------------------------------------------------
// BidiStream type alias — MUST come after proto headers
// so orderbook:: types are already defined
// Written on ONE line to avoid parser confusion
// -------------------------------------------------------
using BidiStream = grpc::ServerReaderWriter<orderbook::OrderResponse, orderbook::OrderRequest>;

// -------------------------------------------------------
// OrderBookServiceImpl
// -------------------------------------------------------
class OrderBookServiceImpl final
    : public orderbook::OrderBookService::Service {

    SlabAllocator<Order, 500'000>* pool_;
    SPSCQueue<Order*, 65536>&      queue_;

    std::once_flag bind_symbol_;
    std::string symbol_;

    bool accepts_symbol(const std::string& symbol) {
        // Both RPCs map the same instrument to internal symbol ID 1.
        std::call_once(bind_symbol_, [&] { symbol_ = symbol; });
        return symbol == symbol_;
    }

public:
    OrderBookServiceImpl(
        SlabAllocator<Order, 500'000>* pool,
        SPSCQueue<Order*, 65536>&      queue)
        : pool_(pool), queue_(queue) {}

    grpc::Status PlaceOrder(
        grpc::ServerContext*           ctx,
        const orderbook::OrderRequest* req,
        orderbook::OrderResponse*      resp) override
    {
        if (!accepts_symbol(req->symbol()))
            return {grpc::StatusCode::INVALID_ARGUMENT, "symbol mismatch"};

        Order* o = pool_->allocate();
        if (!o) {
            return grpc::Status(
                grpc::StatusCode::RESOURCE_EXHAUSTED,
                "pool exhausted");
        }

        new (o) Order{};
        o->id            = req->order_id();
        o->quantity      = req->quantity();
        o->remaining_qty = req->quantity();
        o->price         = req->price();
        o->timestamp     = req->timestamp();
        o->symbol_id     = 1;
        o->side = (req->side() == "BUY") ? Side::BUY  : Side::SELL;
        o->type = (req->type() == "CANCEL") ? OrderType::CANCEL
                : (req->type() == "MARKET")  ? OrderType::MARKET
                :                              OrderType::LIMIT;

        while (!queue_.push(o)) {
            std::this_thread::yield();
        }

        resp->set_order_id(req->order_id());
        resp->set_status("ACCEPTED");
        return grpc::Status::OK;
    }

    grpc::Status StreamOrders(
        grpc::ServerContext* ctx,
        BidiStream*          stream) override
    {
        orderbook::OrderRequest  req;
        orderbook::OrderResponse resp;
        uint64_t count = 0;

        while (stream->Read(&req)) {
            if (!accepts_symbol(req.symbol()))
                return {grpc::StatusCode::INVALID_ARGUMENT, "symbol mismatch"};

            Order* o = pool_->allocate();
            if (!o) break;

            new (o) Order{};
            o->id            = req.order_id();
            o->quantity      = req.quantity();
            o->remaining_qty = req.quantity();
            o->price         = req.price();
            o->timestamp     = req.timestamp();
            o->symbol_id     = 1;
            o->side = (req.side() == "BUY") ? Side::BUY  : Side::SELL;
            o->type = (req.type() == "CANCEL") ? OrderType::CANCEL
                    : (req.type() == "MARKET")  ? OrderType::MARKET
                    :                              OrderType::LIMIT;

            while (!queue_.push(o)) {
                std::this_thread::yield();
            }

            count++;
            resp.set_order_id(req.order_id());
            resp.set_status("ACCEPTED");
            stream->Write(resp);
        }

        std::cout << "[grpc] streamed " << count << " orders\n";
        return grpc::Status::OK;
    }
};

void run_grpc_server(
    SlabAllocator<Order, 500'000>* pool,
    SPSCQueue<Order*, 65536>&      queue)
{
    std::string address("0.0.0.0:50051");

    grpc::reflection::InitProtoReflectionServerBuilderPlugin();

    OrderBookServiceImpl service(pool, queue);
    
    grpc::ServerBuilder builder;
    builder.AddListeningPort(
        address,
        grpc::InsecureServerCredentials());
    builder.RegisterService(&service);

    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    std::cout << "[grpc] listening on " << address << "\n";
    server->Wait();
}