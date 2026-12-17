#pragma once

#include "pulsenet/net/Server.h"

class EchoServer {
private:
    pulsenet::TcpServer _server;

private:
    void OnConnected(const pulsenet::ConnectionPtr &conn) {
        PULSENET_DBG_LOG("NEW CONNECTION:%p", conn.get());
    }
    void OnClosed(const pulsenet::ConnectionPtr &conn) {
        PULSENET_DBG_LOG("CLOSE CONNECTION:%p", conn.get());
    }
    void OnMessage(const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
        conn->Shutdown();
    }

public:
    explicit EchoServer(int port) : _server(port) {
        _server.SetThreadCount(2);
        _server.EnableInactiveRelease(10);
        _server.SetClosedCallback(
            std::bind(&EchoServer::OnClosed, this, std::placeholders::_1));
        _server.SetConnectedCallback(
            std::bind(&EchoServer::OnConnected, this, std::placeholders::_1));
        _server.SetMessageCallback(
            std::bind(&EchoServer::OnMessage, this, std::placeholders::_1, std::placeholders::_2));
    }
    void Start() { _server.Start(); }
};
