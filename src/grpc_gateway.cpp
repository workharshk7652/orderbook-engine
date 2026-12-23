#include "grpc_gateway.hpp"

#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <iostream>
#include <memory>

static const char* status_name(OrderStatus status) {
    switch (status) {
        case OrderStatus::RESTING: return "RESTING";
        case OrderStatus::PARTIALLY_FILLED: return "PARTIALLY_FILLED";
        case OrderStatus::FILLED: return "FILLED";
        case OrderStatus::CANCELLED: return "CANCELLED";
        case OrderStatus::EXPIRED: return "EXPIRED";
        case OrderStatus::REJECTED: return "REJECTED";
    }
    return "UNKNOWN";
}

static const char* reason_name(RejectReason reason) {
    switch (reason) {
        case RejectReason::NONE: return "";
        case RejectReason::INVALID_ORDER: return "INVALID_ORDER";
        case RejectReason::SYMBOL_MISMATCH: return "SYMBOL_MISMATCH";
        case RejectReason::UNKNOWN_ID: return "UNKNOWN_ID";
        case RejectReason::INVALID_TYPE: return "INVALID_TYPE";
        case RejectReason::INVALID_SIDE: return "INVALID_SIDE";
        case RejectReason::INVALID_PRICE: return "INVALID_PRICE";
        case RejectReason::INVALID_QUANTITY: return "INVALID_QUANTITY";
        case RejectReason::DUPLICATE_ID: return "DUPLICATE_ID";
        case RejectReason::POOL_EXHAUSTED: return "POOL_EXHAUSTED";
    }
    return "UNKNOWN";
}

grpc::Status OrderBookServiceImpl::process(
    grpc::ServerContext& context, const orderbook::OrderRequest& req,
    orderbook::OrderResponse& resp) {
    resp.set_order_id(req.order_id());
    if (req.type() != "LIMIT" && req.type() != "MARKET" && req.type() != "CANCEL") {
        resp.set_status("REJECTED");
        resp.set_rejection_reason("INVALID_TYPE");
        return grpc::Status::OK;
    }
    if (req.type() != "CANCEL" && req.side() != "BUY" && req.side() != "SELL") {
        resp.set_status("REJECTED");
        resp.set_rejection_reason("INVALID_SIDE");
        return grpc::Status::OK;
    }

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

    // The completion belongs to this submission, even when clients reuse an ID.
    auto reply = std::make_unique<std::promise<ExecutionReport>>();
    auto result = reply->get_future();
    {
        std::lock_guard lock(submit_mutex_);
        if (context.IsCancelled())
            return {grpc::StatusCode::CANCELLED, "request cancelled"};
        if (queue_.closed())
            return {grpc::StatusCode::UNAVAILABLE, "engine shutting down"};
        if (!symbol_) symbol_ = req.symbol();
        if (*symbol_ != req.symbol())
            return {grpc::StatusCode::INVALID_ARGUMENT, "symbol mismatch"};
        if (!queue_.try_submit(event, std::move(reply)))
            return {grpc::StatusCode::RESOURCE_EXHAUSTED, "order queue full"};
    }

    // Disconnecting stops the wait. An admitted order remains in the engine queue.
    while (result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        if (context.IsCancelled())
            return {grpc::StatusCode::CANCELLED, "request cancelled after submission"};
    }

    ExecutionReport report;
    try {
        report = result.get();
    } catch (const std::future_error&) {
        return {grpc::StatusCode::UNAVAILABLE, "engine result unavailable"};
    }
    resp.set_accepted(report.outcome.status != OrderStatus::REJECTED);
    resp.set_status(status_name(report.outcome.status));
    resp.set_remaining_quantity(report.outcome.remaining_qty);
    resp.set_rejection_reason(reason_name(report.outcome.reason));
    for (const auto& trade : report.trades) {
        auto* fill = resp.add_trades();
        fill->set_buy_order_id(trade.buy_order_id);
        fill->set_sell_order_id(trade.sell_order_id);
        fill->set_price(trade.price);
        fill->set_quantity(trade.quantity);
        fill->set_timestamp(trade.timestamp);
    }
    return grpc::Status::OK;
}

grpc::Status OrderBookServiceImpl::PlaceOrder(
    grpc::ServerContext* context, const orderbook::OrderRequest* req,
    orderbook::OrderResponse* resp) {
    return process(*context, *req, *resp);
}

grpc::Status OrderBookServiceImpl::StreamOrders(
    grpc::ServerContext* context,
    grpc::ServerReaderWriter<orderbook::OrderResponse, orderbook::OrderRequest>* stream) {
    orderbook::OrderRequest req;
    while (stream->Read(&req)) {
        orderbook::OrderResponse resp;
        auto status = process(*context, req, resp);
        if (status.error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED)
            resp.set_status("QUEUE_FULL");
        else if (!status.ok())
            return status;

        if (!stream->Write(resp))
            return {grpc::StatusCode::CANCELLED, "stream write failed"};
    }
    return grpc::Status::OK;
}

void OrderBookServiceImpl::stop_admission() {
    std::lock_guard lock(submit_mutex_);
    queue_.close();
}

std::unique_ptr<grpc::Server> start_grpc_server(OrderBookServiceImpl& service) {
    std::string address("0.0.0.0:50051");

    grpc::reflection::InitProtoReflectionServerBuilderPlugin();

    grpc::ServerBuilder builder;
    builder.AddListeningPort(
        address,
        grpc::InsecureServerCredentials());
    builder.RegisterService(&service);

    auto server = builder.BuildAndStart();
    if (server) std::cout << "[grpc] listening on " << address << std::endl;
    return server;
}
