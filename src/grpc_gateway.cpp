#include "grpc_gateway.hpp"

#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/grpcpp.h>

#include <iostream>
#include <memory>

grpc::Status OrderBookServiceImpl::submit(const orderbook::OrderRequest& req) {
    OrderEvent event{
        .id = req.order_id(),
        .price = req.price(),
        .timestamp = req.timestamp(),
        .quantity = req.quantity(),
        .symbol_id = 1,
        .side = req.side() == "BUY" ? Side::BUY : Side::SELL,
        .type = req.type() == "CANCEL" ? OrderType::CANCEL
              : req.type() == "MARKET" ? OrderType::MARKET : OrderType::LIMIT
    };

    // Successful pushes under this lock define FIFO order across RPC handlers.
    std::lock_guard lock(submit_mutex_);
    if (!symbol_) symbol_ = req.symbol();
    if (*symbol_ != req.symbol())
        return {grpc::StatusCode::INVALID_ARGUMENT, "symbol mismatch"};
    if (!queue_.try_submit(event))
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, "order queue full"};
    return grpc::Status::OK;
}

grpc::Status OrderBookServiceImpl::PlaceOrder(
    grpc::ServerContext*, const orderbook::OrderRequest* req, orderbook::OrderResponse* resp) {
    auto status = submit(*req);
    if (!status.ok()) return status;

    resp->set_order_id(req->order_id());
    resp->set_status("ACCEPTED");
    return grpc::Status::OK;
}

grpc::Status OrderBookServiceImpl::StreamOrders(
    grpc::ServerContext* context,
    grpc::ServerReaderWriter<orderbook::OrderResponse, orderbook::OrderRequest>* stream) {
    orderbook::OrderRequest req;
    while (stream->Read(&req)) {
        if (context->IsCancelled())
            return {grpc::StatusCode::CANCELLED, "stream cancelled"};

        auto status = submit(req);
        if (!status.ok() && status.error_code() != grpc::StatusCode::RESOURCE_EXHAUSTED)
            return status;

        orderbook::OrderResponse resp;
        resp.set_order_id(req.order_id());
        resp.set_status(status.ok() ? "ACCEPTED" : "QUEUE_FULL");
        if (!stream->Write(resp))
            return {grpc::StatusCode::CANCELLED, "stream write failed"};
    }
    return grpc::Status::OK;
}

void run_grpc_server(OrderQueue& queue) {
    std::string address("0.0.0.0:50051");

    grpc::reflection::InitProtoReflectionServerBuilderPlugin();

    OrderBookServiceImpl service(queue);
    
    grpc::ServerBuilder builder;
    builder.AddListeningPort(
        address,
        grpc::InsecureServerCredentials());
    builder.RegisterService(&service);

    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    std::cout << "[grpc] listening on " << address << "\n";
    server->Wait();
}