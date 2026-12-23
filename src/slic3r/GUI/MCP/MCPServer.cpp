#include "MCPServer.hpp"
#include "MCPDispatcher.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>

#include <boost/algorithm/string.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/app.h>

#include "libslic3r/libslic3r.h"

namespace Slic3r {
namespace GUI {

namespace {

namespace http = boost::beast::http;
using tcp      = boost::asio::ip::tcp;

std::string dump_json(const nlohmann::json& j)
{
    // Never throw on invalid UTF-8 coming from object names, paths or exception messages.
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string strip_query(boost::beast::string_view target)
{
    std::string s(target);
    const size_t q = s.find('?');
    return q == std::string::npos ? s : s.substr(0, q);
}

std::string query_param(boost::beast::string_view target, const std::string& name)
{
    std::string s(target);
    const size_t q = s.find('?');
    if (q == std::string::npos)
        return {};
    const std::string query = s.substr(q + 1);
    size_t pos = 0;
    while (pos <= query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string kv = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == name)
            return kv.substr(eq + 1);
        if (amp == std::string::npos)
            break;
        pos = amp + 1;
    }
    return {};
}

// DNS-rebinding protection: the Host header must name the loopback interface,
// and if it carries a port, it must be ours.
bool is_loopback_host(boost::beast::string_view host_header, int port)
{
    std::string host(host_header);
    boost::algorithm::trim(host);
    if (host.empty())
        return false;

    std::string name = host;
    std::string port_str;
    if (host.front() == '[') {
        const size_t close = host.find(']');
        if (close == std::string::npos)
            return false;
        name = host.substr(0, close + 1);
        if (close + 1 < host.size()) {
            if (host[close + 1] != ':')
                return false;
            port_str = host.substr(close + 2);
        }
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string::npos) {
            name     = host.substr(0, colon);
            port_str = host.substr(colon + 1);
        }
    }

    boost::algorithm::to_lower(name);
    if (name != "127.0.0.1" && name != "localhost" && name != "[::1]")
        return false;

    if (!port_str.empty()) {
        if (port_str.size() > 5 || !std::all_of(port_str.begin(), port_str.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
            return false;
        return std::stoi(port_str) == port;
    }
    return true;
}

bool is_json_content_type(boost::beast::string_view content_type)
{
    std::string ct(content_type);
    boost::algorithm::trim(ct);
    boost::algorithm::to_lower(ct);
    return boost::algorithm::starts_with(ct, "application/json");
}

nlohmann::json parse_json_limited(const std::string& body)
{
    // nlohmann parses iteratively but copies and serializes recursively, so cap the nesting depth.
    return nlohmann::json::parse(body, [](int depth, nlohmann::json::parse_event_t, nlohmann::json&) {
        if (depth > 64)
            throw std::runtime_error("JSON nesting too deep");
        return true;
    });
}

// A JSON-RPC message that expects a response: it has both "method" and "id".
// Notifications and client responses are acknowledged with 202 and never answered.
bool expects_response(const nlohmann::json& msg)
{
    return msg.contains("method") && msg.contains("id");
}

constexpr std::size_t max_pending_sse_writes = 256;

} // namespace

// ---------------------------------------------------------------------------------------------
// MCPSession
// ---------------------------------------------------------------------------------------------

MCPSession::MCPSession(tcp::socket socket, MCPServer& server)
    : socket_(std::move(socket)), server_(server), read_timer_(socket_.get_executor()), connection_count_(server.connection_count())
{
    ++*connection_count_;
}

MCPSession::~MCPSession()
{
    --*connection_count_;
}

void MCPSession::run()
{
    do_read();
}

void MCPSession::close()
{
    try {
        read_timer_.cancel();
    } catch (...) {
    }
    boost::system::error_code ec;
    socket_.shutdown(tcp::socket::shutdown_both, ec);
    socket_.close(ec);
}

void MCPSession::fail_close()
{
    if (is_sse_ && !session_id_.empty()) {
        server_.unregister_sse_session(session_id_);
        session_id_.clear();
    }
    is_sse_ = false;
    close();
}

void MCPSession::do_read()
{
    parser_.emplace();
    parser_->header_limit(16 * 1024);
    parser_->body_limit(MCPServer::max_body_bytes);

    // Silent or slow connections would otherwise stay open forever, before any authentication.
    // The generation keeps a timeout that was already queued when its read finished from closing
    // the connection later.
    const std::uint64_t generation = ++read_generation_;
    read_timer_.expires_after(MCPServer::request_read_timeout);
    read_timer_.async_wait([weak = std::weak_ptr<MCPSession>(shared_from_this()), generation](boost::system::error_code ec) {
        if (ec)
            return; // cancelled: the request arrived or the session was closed
        auto self = weak.lock();
        if (self && self->read_generation_ == generation)
            self->close(); // the pending read completes with an error and calls fail_close()
    });

    auto self = shared_from_this();
    http::async_read(socket_, buffer_, *parser_, [self](boost::beast::error_code ec, std::size_t) {
        ++self->read_generation_; // the read is over; its timeout no longer applies
        self->read_timer_.cancel();
        if (ec) {
            // Includes body_limit / header_limit violations and normal client disconnects.
            self->fail_close();
            return;
        }
        self->req_ = self->parser_->release();
        try {
            self->handle_request();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "[MCP] Failed to handle request: " << e.what();
            self->fail_close();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "[MCP] Failed to handle request (unknown exception)";
            self->fail_close();
        }
    });
}

void MCPSession::handle_request()
{
    // 1. Browsers attach Origin to cross-origin requests; MCP clients do not. Rejecting it blocks
    //    web pages from driving the server (MCP transport spec: servers MUST validate Origin).
    if (req_.find(http::field::origin) != req_.end()) {
        write_response(http_status::forbidden, R"({"error":"Cross-origin requests are not allowed"})", true);
        return;
    }
    // 2. DNS rebinding protection.
    if (!is_loopback_host(req_[http::field::host], server_.port())) {
        write_response(http_status::forbidden, R"({"error":"Invalid Host header"})", true);
        return;
    }
    // 3. Authentication: loopback is reachable by every local user and process.
    if (!server_.is_authorized(req_[http::field::authorization])) {
        write_response(http_status::unauthorized, R"({"error":"Missing or invalid bearer token"})", true, "application/json",
                       {{http::field::www_authenticate, "Bearer"}});
        return;
    }

    const std::string path   = strip_query(req_.target());
    const http::verb  method = req_.method();

    if (path == "/mcp") {
        if (method == http::verb::post) {
            handle_streamable_post();
        } else {
            // This server does not offer a server-initiated SSE stream on the Streamable HTTP endpoint.
            write_response(http_status::method_not_allowed, R"({"error":"Method Not Allowed"})", false, "application/json",
                           {{http::field::allow, "POST"}});
        }
    } else if (path == "/sse") {
        if (method == http::verb::get)
            handle_sse_get();
        else
            write_response(http_status::method_not_allowed, R"({"error":"Method Not Allowed"})", false, "application/json",
                           {{http::field::allow, "GET"}});
    } else if (path == "/messages") {
        if (method == http::verb::post)
            handle_legacy_messages_post();
        else
            write_response(http_status::method_not_allowed, R"({"error":"Method Not Allowed"})", false, "application/json",
                           {{http::field::allow, "POST"}});
    } else if (path == "/health" || path == "/") {
        if (method == http::verb::get)
            handle_health_get();
        else
            write_response(http_status::method_not_allowed, R"({"error":"Method Not Allowed"})", false, "application/json",
                           {{http::field::allow, "GET"}});
    } else {
        write_response(http_status::not_found, R"({"error":"Not Found"})");
    }
}

void MCPSession::handle_health_get()
{
    const nlohmann::json health = {
        {"status", "ok"},
        {"server", "bambu-studio-mcp"},
        {"version", SLIC3R_VERSION},
        {"endpoints", {
            {"streamable_http", "/mcp"},
            {"sse", "/sse"},
            {"messages", "/messages"}
        }}
    };
    write_response(http_status::ok, dump_json(health));
}

bool MCPSession::parse_body(nlohmann::json& out)
{
    if (!is_json_content_type(req_[http::field::content_type])) {
        write_response(http_status::unsupported_media_type, R"({"error":"Content-Type must be application/json"})");
        return false;
    }
    try {
        out = parse_json_limited(req_.body());
    } catch (const std::exception&) {
        write_jsonrpc_error(http_status::bad_request, -32700, "Parse error");
        return false;
    }
    if (!out.is_object()) {
        write_jsonrpc_error(http_status::bad_request, -32600,
                            out.is_array() ? "Batch requests are not supported" : "Invalid Request: expected a JSON object");
        return false;
    }
    return true;
}

// Streamable HTTP transport (MCP 2025-03-26 / 2025-06-18), JSON response mode.
void MCPSession::handle_streamable_post()
{
    // MCP 2025-06-18: an invalid or unsupported MCP-Protocol-Version header gets 400. Without the
    // header the server goes by the version negotiated in initialize.
    const boost::beast::string_view protocol_version = req_["MCP-Protocol-Version"];
    if (!protocol_version.empty() && !MCPDispatcher::is_supported_protocol_version(std::string(protocol_version))) {
        write_jsonrpc_error(http_status::bad_request, -32600, "Unsupported MCP-Protocol-Version");
        return;
    }

    nlohmann::json msg;
    if (!parse_body(msg))
        return;

    if (!expects_response(msg)) {
        write_response(http_status::accepted, std::string());
        return;
    }

    std::shared_ptr<void> slot = server_.try_reserve_dispatch();
    if (!slot) {
        write_jsonrpc_error(http_status::service_unavailable, -32000, "Too many concurrent MCP requests");
        return;
    }
    server_.begin_inflight(shared_from_this());
    // The response is written by deliver_http_response(); no read is pending meanwhile.
    dispatch_on_gui(std::move(msg), false, {}, std::move(slot));
}

// HTTP+SSE transport (MCP 2024-11-05): the result is delivered on the client's SSE stream.
void MCPSession::handle_legacy_messages_post()
{
    const std::string session_id = query_param(req_.target(), "sessionId");
    std::shared_ptr<MCPSession> target = session_id.empty() ? nullptr : server_.find_sse_session(session_id);
    if (!target) {
        write_response(http_status::not_found, R"({"error":"Unknown or missing sessionId"})");
        return;
    }

    nlohmann::json msg;
    if (!parse_body(msg))
        return;

    if (!expects_response(msg)) {
        write_response(http_status::accepted, std::string());
        return;
    }
    // Same limit as on /mcp: the results come back over the SSE stream, but the requests queue up
    // on the GUI thread all the same.
    std::shared_ptr<void> slot = server_.try_reserve_dispatch();
    if (!slot) {
        write_jsonrpc_error(http_status::service_unavailable, -32000, "Too many concurrent MCP requests");
        return;
    }
    write_response(http_status::accepted, std::string());
    dispatch_on_gui(std::move(msg), true, target, std::move(slot));
}

void MCPSession::dispatch_on_gui(nlohmann::json request, bool reply_over_sse_session, std::weak_ptr<MCPSession> sse_target,
                                 std::shared_ptr<void> dispatch_slot)
{
    std::weak_ptr<MCPSession> http_target;
    if (!reply_over_sse_session)
        http_target = shared_from_this();

    if (!wxTheApp) {
        nlohmann::json err = MCPDispatcher::make_error(request.value("id", nlohmann::json(nullptr)), -32000, "Bambu Studio is not running");
        if (auto s = reply_over_sse_session ? sse_target.lock() : http_target.lock()) {
            if (reply_over_sse_session)
                s->deliver_sse_message(std::move(err));
            else
                s->deliver_http_response(std::move(err));
        }
        return;
    }

    // Only weak references cross into the GUI queue: if the server is torn down before the
    // callback runs (or the callback is discarded), nothing dangles.
    // dispatch_slot is released with the callback, after it ran or when it is discarded.
    wxTheApp->CallAfter([request = std::move(request), reply_over_sse_session, http_target, sse_target, dispatch_slot]() {
        nlohmann::json response = MCPDispatcher::dispatch_on_main_thread(request);
        if (reply_over_sse_session) {
            if (auto s = sse_target.lock())
                s->deliver_sse_message(std::move(response));
        } else if (auto s = http_target.lock()) {
            s->deliver_http_response(std::move(response));
        }
    });
}

void MCPSession::deliver_http_response(nlohmann::json response)
{
    std::string body = response.is_null() ? std::string() : dump_json(response);
    auto self = shared_from_this();
    boost::asio::post(socket_.get_executor(), [self, body = std::move(body)]() mutable {
        self->server_.end_inflight(self);
        if (body.empty())
            self->write_response(http_status::accepted, std::string());
        else
            self->write_response(http_status::ok, std::move(body));
    });
}

void MCPSession::deliver_sse_message(nlohmann::json response)
{
    if (response.is_null())
        return;
    // Compact JSON never contains a raw newline, so a single "data:" line is enough.
    std::string event = "event: message\ndata: " + dump_json(response) + "\n\n";
    auto self = shared_from_this();
    boost::asio::post(socket_.get_executor(), [self, event = std::move(event)]() mutable {
        if (self->is_sse_)
            self->enqueue_raw_write(std::move(event));
    });
}

void MCPSession::handle_sse_get()
{
    session_id_ = boost::uuids::to_string(boost::uuids::random_generator()());
    if (!server_.register_sse_session(session_id_, shared_from_this())) {
        session_id_.clear();
        write_response(http_status::service_unavailable, R"({"error":"Too many SSE sessions"})", true);
        return;
    }
    is_sse_ = true;
    BOOST_LOG_TRIVIAL(info) << "[MCP] SSE client connected";

    // Written by hand: an SSE stream must not carry Content-Length, or clients stop reading
    // after the first event.
    std::string head =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "X-Accel-Buffering: no\r\n"
        "\r\n";
    head += "event: endpoint\ndata: /messages?sessionId=" + session_id_ + "\n\n";
    enqueue_raw_write(std::move(head));
    do_listen_for_sse_disconnect();
}

void MCPSession::do_listen_for_sse_disconnect()
{
    auto self = shared_from_this();
    socket_.async_read_some(boost::asio::buffer(disconnect_buf_), [self](boost::beast::error_code, std::size_t) {
        // Clients never send data on an SSE stream; any read completion means it is gone.
        BOOST_LOG_TRIVIAL(info) << "[MCP] SSE client disconnected";
        self->fail_close();
    });
}

void MCPSession::enqueue_raw_write(std::string data)
{
    if (pending_writes_.size() >= max_pending_sse_writes) {
        BOOST_LOG_TRIVIAL(warning) << "[MCP] SSE client is not reading; closing the stream";
        fail_close();
        return;
    }
    pending_writes_.push_back(std::move(data));
    if (!writing_) {
        writing_ = true;
        write_next_raw();
    }
}

void MCPSession::write_next_raw()
{
    if (pending_writes_.empty()) {
        writing_ = false;
        return;
    }
    auto payload = std::make_shared<std::string>(std::move(pending_writes_.front()));
    pending_writes_.pop_front();

    auto self = shared_from_this();
    boost::asio::async_write(socket_, boost::asio::buffer(*payload), [self, payload](boost::beast::error_code ec, std::size_t) {
        if (ec) {
            self->fail_close();
            return;
        }
        self->write_next_raw();
    });
}

void MCPSession::write_response(http_status status, std::string body, bool close_after, const char* content_type,
                                const std::vector<std::pair<http::field, std::string>>& extra_headers)
{
    auto res = std::make_shared<http::response<http::string_body>>(status, req_.version());
    res->set(http::field::server, "bambu-studio-mcp");
    if (!body.empty() && content_type)
        res->set(http::field::content_type, content_type);
    for (const auto& h : extra_headers)
        res->set(h.first, h.second);
    res->keep_alive(!close_after && req_.keep_alive());
    res->body() = std::move(body);
    res->prepare_payload();

    auto self = shared_from_this();
    http::async_write(socket_, *res, [self, res](boost::beast::error_code ec, std::size_t) {
        if (ec || !res->keep_alive()) {
            self->fail_close();
            return;
        }
        self->do_read();
    });
}

void MCPSession::write_jsonrpc_error(http_status status, int code, const std::string& message, bool close_after)
{
    write_response(status, dump_json(MCPDispatcher::make_error(nullptr, code, message)), close_after);
}

// ---------------------------------------------------------------------------------------------
// MCPServer
// ---------------------------------------------------------------------------------------------

MCPServer::~MCPServer()
{
    stop();
}

bool MCPServer::start(int port, const std::string& token)
{
    if (running_.load())
        return true;

    if (port < min_port || port > max_port) {
        BOOST_LOG_TRIVIAL(error) << "[MCP] Invalid port " << port << " (allowed " << min_port << "-" << max_port << ")";
        return false;
    }
    if (token.size() < 32) {
        BOOST_LOG_TRIVIAL(error) << "[MCP] Refusing to start without an access token";
        return false;
    }

    port_  = port;
    token_ = token;

    boost::system::error_code ec;
    const tcp::endpoint ep{boost::asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(port)};
    acceptor_.open(ep.protocol(), ec);
    if (!ec) {
#ifndef _WIN32
        // On POSIX this only allows rebinding a port that is in TIME_WAIT. On Windows SO_REUSEADDR
        // would let another process bind the same port and receive our connections.
        acceptor_.set_option(tcp::acceptor::reuse_address(true), ec);
#endif
        if (!ec)
            acceptor_.bind(ep, ec);
        if (!ec)
            acceptor_.listen(boost::asio::socket_base::max_listen_connections, ec);
    }
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "[MCP] Failed to listen on 127.0.0.1:" << port << ": " << ec.message();
        boost::system::error_code ignored;
        acceptor_.close(ignored);
        return false;
    }

    guard_ = std::make_unique<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>>(io_.get_executor());
    running_.store(true);
    do_accept();
    worker_ = boost::thread([this] { run_io(); });

    BOOST_LOG_TRIVIAL(info) << "[MCP] Server listening on http://127.0.0.1:" << port << " (Streamable HTTP: /mcp, legacy SSE: /sse)";
    return true;
}

void MCPServer::run_io()
{
    for (;;) {
        try {
            io_.run();
            return;
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "[MCP] Unhandled exception in io thread: " << e.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(error) << "[MCP] Unhandled unknown exception in io thread";
        }
        if (io_.stopped())
            return;
    }
}

void MCPServer::stop()
{
    if (!running_.exchange(false))
        return;

    // The io thread never waits for the GUI thread, so this returns promptly.
    io_.stop();
    if (worker_.joinable())
        worker_.join();

    // The io thread is gone; sockets can be closed from this thread.
    boost::system::error_code ec;
    acceptor_.close(ec);
    try {
        accept_retry_timer_.cancel();
    } catch (...) {
    }

    std::unordered_map<std::string, std::shared_ptr<MCPSession>> sse;
    std::unordered_set<std::shared_ptr<MCPSession>>              inflight;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        sse.swap(sse_sessions_);
        inflight.swap(inflight_);
    }
    for (auto& kv : sse)
        kv.second->close();
    for (auto& s : inflight)
        s->close();

    guard_.reset();
    io_.restart();

    BOOST_LOG_TRIVIAL(info) << "[MCP] Server stopped";
}

void MCPServer::do_accept()
{
    acceptor_.async_accept([this](boost::system::error_code ec, tcp::socket socket) {
        if (!running_.load())
            return;
        if (ec) {
            if (ec == boost::asio::error::operation_aborted)
                return;
            BOOST_LOG_TRIVIAL(warning) << "[MCP] accept failed: " << ec.message();
            // Back off instead of spinning (e.g. when out of file descriptors).
            accept_retry_timer_.expires_after(std::chrono::milliseconds(200));
            accept_retry_timer_.async_wait([this](boost::system::error_code wait_ec) {
                if (!wait_ec && running_.load())
                    do_accept();
            });
            return;
        }
        if (connection_count_->load() >= max_connections) {
            BOOST_LOG_TRIVIAL(warning) << "[MCP] Too many open connections; refusing a new one";
            boost::system::error_code ignored;
            socket.close(ignored);
        } else {
            std::make_shared<MCPSession>(std::move(socket), *this)->run();
        }
        do_accept();
    });
}

bool MCPServer::is_authorized(boost::beast::string_view authorization_header) const
{
    static const std::string scheme = "Bearer ";
    if (token_.empty() || authorization_header.size() != scheme.size() + token_.size())
        return false;
    if (!boost::algorithm::iequals(std::string(authorization_header.substr(0, scheme.size())), scheme))
        return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < token_.size(); ++i)
        diff |= static_cast<unsigned char>(authorization_header[scheme.size() + i] ^ token_[i]);
    return diff == 0;
}

bool MCPServer::register_sse_session(const std::string& session_id, std::shared_ptr<MCPSession> session)
{
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    if (sse_sessions_.size() >= max_sse_sessions)
        return false;
    sse_sessions_[session_id] = std::move(session);
    return true;
}

void MCPServer::unregister_sse_session(const std::string& session_id)
{
    std::shared_ptr<MCPSession> released;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sse_sessions_.find(session_id);
        if (it == sse_sessions_.end())
            return;
        released = std::move(it->second);
        sse_sessions_.erase(it);
    }
    // `released` is destroyed here, outside the lock.
}

std::shared_ptr<MCPSession> MCPServer::find_sse_session(const std::string& session_id)
{
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    auto it = sse_sessions_.find(session_id);
    return it == sse_sessions_.end() ? nullptr : it->second;
}

std::shared_ptr<void> MCPServer::try_reserve_dispatch()
{
    std::size_t current = dispatch_count_->load();
    do {
        if (current >= max_inflight)
            return nullptr;
    } while (!dispatch_count_->compare_exchange_weak(current, current + 1));
    // The counter is shared, so the place can be released after the server is gone.
    std::shared_ptr<std::atomic<std::size_t>> counter = dispatch_count_;
    return std::shared_ptr<void>(static_cast<void*>(counter.get()), [counter](void*) { --*counter; });
}

void MCPServer::begin_inflight(const std::shared_ptr<MCPSession>& session)
{
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    inflight_.insert(session);
}

void MCPServer::end_inflight(const std::shared_ptr<MCPSession>& session)
{
    std::shared_ptr<MCPSession> released;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = inflight_.find(session);
        if (it == inflight_.end())
            return;
        released = *it;
        inflight_.erase(it);
    }
}

} // namespace GUI
} // namespace Slic3r
