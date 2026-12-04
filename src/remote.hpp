#pragma once

class RemoteCodex {
public:
    explicit RemoteCodex(const std::string& cli, const std::string& socket)
        : process_(socket.empty() ? std::vector<std::string>{resolve_codex_cli(cli), "app-server", "--listen", "stdio://"}
                                  : std::vector<std::string>{resolve_codex_cli(cli), "app-server", "proxy", "--sock", socket}, true),
          reader_([this] { receive(); }) {}
    ~RemoteCodex() {
        process_.terminate();
        reader_.join();
    }
    void initialize() {
        call("initialize", {{"clientInfo", {{"name", "coposter_remote"}, {"version", "0.1"}}},
            {"capabilities", {{"experimentalApi", true}}}});
        process_.send({{"method", "initialized"}});
    }
    Json call(const std::string& method, const Json& parameters) {
        std::unique_lock lock(mutex_);
        const auto id = ++request_;
        if (closed_) throw std::runtime_error("Codex 控制连接已关闭");
        process_.send({{"id", id}, {"method", method}, {"params", parameters}});
        if (!changed_.wait_for(lock, std::chrono::seconds(10), [&] { return closed_ || replies_.contains(id); }) ||
            !replies_.contains(id)) throw std::runtime_error("Codex 控制请求未获确认");
        const auto reply = replies_.extract(id).mapped();
        if (!reply.contains("result")) {
            throw std::runtime_error(field(reply.value("error", Json::object()), "message"));
        }
        return reply["result"];
    }
    void attach(const std::string& thread) {
        if (attached_.contains(thread)) return;
        const auto response = call("thread/resume", {{"threadId", thread}, {"excludeTurns", true}});
        if (field(response.at("thread"), "id") != thread) throw std::runtime_error("Codex 控制会话不匹配");
        attached_.insert(thread);
    }
    bool closed() {
        std::lock_guard lock(mutex_);
        return closed_;
    }
    std::vector<Json> events() {
        std::lock_guard lock(mutex_);
        std::vector<Json> result;
        result.swap(events_);
        return result;
    }
    void respond(const Json& id, const std::string& decision) {
        std::lock_guard lock(mutex_);
        if (closed_) throw std::runtime_error("Codex 控制连接已关闭");
        process_.send({{"id", id}, {"result", {{"decision", decision}}}});
    }
private:
    void receive() {
        std::string line;
        while (process_.read(line)) {
            auto message = Json::parse(line, nullptr, false);
            if (!message.is_object()) continue;
            std::lock_guard lock(mutex_);
            const auto method = field(message, "method");
            if (method.empty() && message.contains("id") && message["id"].is_number_integer()) {
                const auto id = message["id"].get<int>();
                if (id == request_) replies_[id] = std::move(message);
            } else if ((message.contains("id") && !method.empty()) || method == "serverRequest/resolved" ||
                       method == "turn/completed") {
                events_.push_back(std::move(message));
            }
            changed_.notify_all();
        }
        std::lock_guard lock(mutex_);
        closed_ = true;
        changed_.notify_all();
    }
    Process process_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<int, Json> replies_;
    std::vector<Json> events_;
    std::set<std::string> attached_;
    bool closed_{false};
    int request_{0};
    std::jthread reader_;
};
