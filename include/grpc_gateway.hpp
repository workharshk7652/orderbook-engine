#pragma once

#include "order_queue.hpp"
#include "order.grpc.pb.h"

#include <grpcpp/server.h>
#include <mutex>
#include <optional>
#include <string>

class OrderBookServiceImpl final : public orderbook::OrderBookService::Service {
    OrderQueue& queue_;
    std::mutex submit_mutex_;
    std::optional<std::string> symbol_;

    grpc::Status process(grpc::ServerContext& context, const orderbook::OrderRequest& request,
                         orderbook::OrderResponse& response);

public:
    explicit OrderBookServiceImpl(OrderQueue& queue) : queue_(queue) {}

    void stop_admission();

    grpc::Status PlaceOrder(grpc::ServerContext* context,
                            const orderbook::OrderRequest* request,
                            orderbook::OrderResponse* response) override;

    grpc::Status StreamOrders(grpc::ServerContext* context,
        grpc::ServerReaderWriter<orderbook::OrderResponse, orderbook::OrderRequest>* stream) override;
};

std::unique_ptr<grpc::Server> start_grpc_server(OrderBookServiceImpl& service);
