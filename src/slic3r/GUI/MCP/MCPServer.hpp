#ifndef slic3r_MCP_Server_hpp_
#define slic3r_MCP_Server_hpp_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/optional.hpp>
#include <boost/thread.hpp>

#include "nlohmann/json.hpp"

namespace Slic3r {
namespace GUI {

class MCPServer;

// One TCP connection. Requests are authenticated and validated on the io thread,
// then the JSON-RPC message is dispatched on the wx main thread (wxTheApp->CallAfter)
// and the result is posted back to the io thread. The io thread never blocks on the GUI.
class MCPSession : public std::enable_shared_from_this<MCPSession> {
public:
    MCPSession(boost::asio::ip::tcp::socket socket, MCPServer& server);

    void run();
    void close();

    ~MCPSession();

    // Called on the wx main thread once a dispatched request has been handled.
    // Posts the result back to this session's io executor.
    void deliver_http_response(nlohmann::json response);
    void deliver_sse_message(nlohmann::json response);

private:
    using http_status = boost::beast::http::status;

    void do_read();
    void handle_request();
    void handle_health_get();
    void handle_sse_get();
    void handle_legacy_messages_post();
    void handle_streamable_post();

    bool parse_body(nlohmann::json& out);
    void dispatch_on_gui(nlohmann::json request, bool reply_over_sse_session, std::weak_ptr<MCPSession> sse_target,
                         std::shared_ptr<void> dispatch_slot);

    void write_response(http_status status, std::string body, bool close_after = false,
                        const char* content_type = "application/json",
                        const std::vector<std::pair<boost::beast::http::field, std::string>>& extra_headers = {});
    void write_jsonrpc_error(http_status status, int code, const std::string& message, bool close_after = false);

    void enqueue_raw_write(std::string data);
    void write_next_raw();
    void do_listen_for_sse_disconnect();
    void fail_close();

    boost::asio::ip::tcp::socket socket_;
    MCPServer& server_;
    // Closes the connection when a request does not arrive in full in time (also limits idle keep-alive).
    boost::asio::steady_timer read_timer_;
    std::uint64_t             read_generation_ = 0; // io thread only
    std::shared_ptr<std::atomic<std::size_t>> connection_count_;
    boost::beast::flat_buffer buffer_;
    boost::optional<boost::beast::http::request_parser<boost::beast::http::string_body>> parser_;
    boost::beast::http::request<boost::beast::http::string_body> req_;

    // SSE (legacy 2024-11-05 transport) state. Only touched on the io thread.
    std::string session_id_;
    bool is_sse_{ false };
    std::deque<std::string> pending_writes_;
    bool writing_{ false };
    char disconnect_buf_[64];
};

class MCPServer {
public:
    MCPServer() = default;
    ~MCPServer();

    MCPServer(const MCPServer&) = delete;
    MCPServer& operator=(const MCPServer&) = delete;

    // Binds 127.0.0.1:port. Every request must carry "Authorization: Bearer <token>".
    // Returns false (and logs why) if the port is invalid or cannot be bound.
    bool start(int port, const std::string& token);
    void stop();
    bool is_started() const { return running_.load(); }
    int  port() const { return port_; }

    // Constant-time comparison against "Bearer <token>".
    bool is_authorized(boost::beast::string_view authorization_header) const;

    // Returns false when too many SSE streams are open.
    bool register_sse_session(const std::string& session_id, std::shared_ptr<MCPSession> session);
    void unregister_sse_session(const std::string& session_id);
    std::shared_ptr<MCPSession> find_sse_session(const std::string& session_id);

    // Reserves one of max_inflight places for a request handed to the GUI thread, on either
    // transport. Returns null when all are taken; the place is freed when the result is released.
    std::shared_ptr<void> try_reserve_dispatch();

    // Keeps a Streamable HTTP session alive while its request is being handled on the GUI thread.
    void begin_inflight(const std::shared_ptr<MCPSession>& session);
    void end_inflight(const std::shared_ptr<MCPSession>& session);

    const std::shared_ptr<std::atomic<std::size_t>>& connection_count() const { return connection_count_; }

    static constexpr int         default_port       = 27183;
    static constexpr int         min_port           = 1024;
    static constexpr int         max_port           = 65535;
    static constexpr std::size_t max_body_bytes     = 256 * 1024;
    static constexpr std::size_t max_inflight       = 8;
    static constexpr std::size_t max_sse_sessions   = 8;
    // Open connections, SSE streams included; further connections are closed on accept.
    static constexpr std::size_t max_connections    = 64;
    // Time to receive a complete request, and to wait for the next one on a kept-alive connection.
    static constexpr std::chrono::seconds request_read_timeout{ 15 };

private:
    void do_accept();
    void run_io();

    std::atomic_bool running_{ false };
    int              port_{ default_port };
    std::string      token_;

    // Declaration order matters for destruction: sessions held below must be destroyed
    // while io_ is still alive, and session destructors must not call back into the server.
    boost::asio::io_context io_{ 1 };
    std::unique_ptr<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> guard_;
    boost::asio::ip::tcp::acceptor acceptor_{ io_ };
    boost::asio::steady_timer       accept_retry_timer_{ io_ };

    std::shared_ptr<std::atomic<std::size_t>> connection_count_ = std::make_shared<std::atomic<std::size_t>>(0);
    std::shared_ptr<std::atomic<std::size_t>> dispatch_count_   = std::make_shared<std::atomic<std::size_t>>(0);

    std::mutex sessions_mutex_;
    std::unordered_map<std::string, std::shared_ptr<MCPSession>> sse_sessions_;
    std::unordered_set<std::shared_ptr<MCPSession>>              inflight_;

    boost::thread worker_;
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_MCP_Server_hpp_
