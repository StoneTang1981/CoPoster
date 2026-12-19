#include <nlohmann/json.hpp>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <csignal>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
extern char** environ;
#endif
using Json = nlohmann::json;
namespace fs = std::filesystem;

static Json text_input(const std::string& text) {
    return {{"type", "text"}, {"text", text}, {"text_elements", Json::array()}};
}

static fs::path local_path(std::string path) {
#ifdef _WIN32
    // Read paths written by previous WSL builds without rewriting their journals.
    if (path.starts_with("/mnt/") && path.size() >= 7 && path[6] == '/') {
        path = path.substr(5, 1) + ":" + path.substr(6);
    }
    if (path.size() >= 2 && path[1] == ':') {
        path[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(path[0])));
    }
#endif
    return fs::path(std::u8string(path.begin(), path.end()));
}

static std::string path_text(const fs::path& path) {
    const auto bytes = path.u8string();
    return {bytes.begin(), bytes.end()};
}

static std::string process_path(const fs::path& path, const std::string& executable) {
    auto absolute = path_text(fs::absolute(path).lexically_normal());
#ifdef _WIN32
    return absolute;
#else
    if (fs::path(executable).extension() != ".exe") return absolute;
    if (absolute.size() < 7 || !absolute.starts_with("/mnt/") || absolute[6] != '/') {
        throw std::runtime_error("A Windows executable requires the attachment directory on a Windows drive");
    }
    absolute = absolute.substr(5, 1) + ":" + absolute.substr(6);
    std::replace(absolute.begin(), absolute.end(), '/', '\\');
    return absolute;
#endif
}

#ifdef _WIN32
#include "process_win.hpp"
#else
static std::string resolve_codex_cli(const std::string& configured) { return configured; }

class Process {
public:
    explicit Process(std::vector<std::string> arguments, bool writable = false, bool capture_errors = false) {
        int descriptors[2];
        if (pipe(descriptors) != 0) throw std::runtime_error("Cannot open process pipe");
        int input[2]{-1, -1};
        if (writable && pipe(input) != 0) {
            close(descriptors[0]);
            close(descriptors[1]);
            throw std::runtime_error("Cannot open process input pipe");
        }
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, descriptors[1], STDOUT_FILENO);
        if (capture_errors) posix_spawn_file_actions_adddup2(&actions, descriptors[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, descriptors[0]);
        posix_spawn_file_actions_addclose(&actions, descriptors[1]);
        if (writable) {
            posix_spawn_file_actions_adddup2(&actions, input[0], STDIN_FILENO);
            posix_spawn_file_actions_addclose(&actions, input[0]);
            posix_spawn_file_actions_addclose(&actions, input[1]);
        }
        std::vector<char*> argv;
        for (auto& argument : arguments) argv.push_back(argument.data());
        argv.push_back(nullptr);
        const int error = posix_spawnp(&pid_, argv[0], &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        close(descriptors[1]);
        if (writable) close(input[0]);
        if (error) {
            close(descriptors[0]);
            if (writable) close(input[1]);
            throw std::runtime_error("Cannot start " + arguments[0]);
        }
        input_ = input[1];
        output_ = fdopen(descriptors[0], "r");
        if (!output_) {
            close(descriptors[0]);
            if (input_ >= 0) close(input_);
            waitpid(pid_, nullptr, 0);
            throw std::runtime_error("Cannot read process output");
        }
    }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process() { if (output_) finish(); }
    bool read(std::string& line) {
        char* buffer = nullptr;
        size_t capacity = 0;
        const auto count = getline(&buffer, &capacity, output_);
        if (count > 0) line.assign(buffer, count);
        free(buffer);
        return count > 0;
    }
    void send(const Json& message) {
        auto bytes = message.dump() + "\n";
        size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = write(input_, bytes.data() + offset, bytes.size() - offset);
            if (count <= 0) throw std::runtime_error("Codex protocol input closed");
            offset += static_cast<size_t>(count);
        }
    }
    int finish() {
        if (input_ >= 0) close(input_);
        fclose(output_);
        output_ = nullptr;
        int code = 0;
        return waitpid(pid_, &code, 0) > 0 && WIFEXITED(code) ? WEXITSTATUS(code) : 1;
    }
    void terminate() { if (pid_ > 0) kill(pid_, SIGTERM); }
private:
    pid_t pid_{};
    FILE* output_{};
    int input_{-1};
};
#endif

class ExternalError : public std::runtime_error {
public:
    ExternalError(std::string code, const std::string& message)
        : std::runtime_error("External operation rejected " + code + " " + message), code(std::move(code)) {}
    std::string code;
};

static std::string run(std::vector<std::string> arguments) {
    // One-shot Lark commands emit structured API failures on stderr.
    Process process(std::move(arguments), false, true);
    std::string line, output;
    while (process.read(line)) output += line;
    if (process.finish() != 0) {
        const auto result = Json::parse(output, nullptr, false);
        if (result.is_object() && result.contains("error") && result.at("error").is_object()) {
            const auto& error = result.at("error");
            const auto code = error.contains("code") ? error.at("code").dump() : "";
            throw ExternalError(code, error.value("message", std::string{}));
        }
        throw std::runtime_error("External command returned a failure");
    }
    return output;
}

static std::string field(const Json& value, const char* name) {
    const auto found = value.find(name);
    return found != value.end() && found->is_string() ? found->get<std::string>() : "";
}

class Codex {
public:
    explicit Codex(const std::string& cli) : process_({resolve_codex_cli(cli), "app-server", "--listen", "stdio://"}, true) {
        call("initialize", {{"clientInfo", {{"name", "coposter_groups"}, {"version", "0.1"}}},
            {"capabilities", {{"experimentalApi", true}}}});
        process_.send({{"method", "initialized"}});
    }
    std::string read(const std::string& thread_id) {
        return field(snapshot(thread_id), "name");
    }
    Json snapshot(const std::string& thread_id) {
        auto thread = call("thread/read", {{"threadId", thread_id}}).at("thread");
        if (field(thread, "id") != thread_id) throw std::runtime_error("Codex returned a different thread");
        return thread;
    }
    void delete_thread(const std::string& thread_id) {
        call("thread/delete", {{"threadId", thread_id}});
    }
    std::set<std::string> persisted_threads(const Json& ids, bool archived) {
        const auto page = call("thread/list", {{"includedThreadIds", ids}, {"useStateDbOnly", true},
            {"archived", archived}, {"limit", ids.size() + 1}});
        if (!field(page, "nextCursor").empty()) throw std::runtime_error("Incomplete Codex lifecycle snapshot");
        std::set<std::string> present;
        for (const auto& thread : page.at("data")) {
            const auto id = field(thread, "id");
            if (id.empty() || std::find(ids.begin(), ids.end(), Json(id)) == ids.end()) {
                throw std::runtime_error("Unexpected Codex lifecycle snapshot");
            }
            present.insert(id);
        }
        return present;
    }
    std::string queue(const std::string& thread_id, const std::string& client_id, const Json& input) {
        const auto queued = call("thread/queue/add", {{"threadId", thread_id},
            {"clientUserMessageId", client_id}, {"input", input}})
            .at("queuedSubmission");
        const auto id = field(queued, "id");
        if (id.empty() || field(queued, "clientUserMessageId") != client_id) {
            throw std::runtime_error("Codex did not acknowledge the client message ID");
        }
        return id;
    }
    std::string queued_id(const std::string& thread, const std::string& client) {
        Json params{{"threadId", thread}, {"limit", 100}};
        for (int page = 0; page < 10; ++page) {
            const auto response = call("thread/queue/list", params);
            for (const auto& submission : response.at("data")) {
                if (field(submission, "clientUserMessageId") == client) return field(submission, "id");
            }
            const auto cursor = field(response, "nextCursor");
            if (cursor.empty()) break;
            params["cursor"] = cursor;
        }
        return "";
    }
    bool queue_empty(const std::string& thread) {
        const auto result = call("thread/queue/list", {{"threadId", thread}, {"limit", 1}});
        return result.at("data").empty() && field(result, "nextCursor").empty();
    }
private:
    Json call(const std::string& method, Json params) {
        const auto id = ++request_;
        process_.send({{"id", id}, {"method", method}, {"params", std::move(params)}});
        std::string line;
        while (process_.read(line)) {
            const auto reply = Json::parse(line, nullptr, false);
            if (!reply.is_object() || !reply.contains("id") || reply["id"] != id) continue;
            if (!reply.contains("result")) {
                const auto error = reply.value("error", Json::object());
                throw std::runtime_error("Codex rejected " + method + ": " + field(error, "message"));
            }
            return reply["result"];
        }
        throw std::runtime_error("Codex protocol closed before " + method);
    }
    Process process_;
    int request_{0};
};

#include "remote.hpp"

static std::string limit_group_name(std::string name) {
    int characters = 0;
    for (size_t i = 0; i < name.size(); ++i) {
        if ((static_cast<unsigned char>(name[i]) & 0xc0) != 0x80 && ++characters > 60) {
            name.resize(i);
            break;
        }
    }
    return name;
}

static std::string avatar_image_key(const std::string& url) {
    const auto path = url.substr(0, url.find_first_of("?#"));
    const auto slash = path.rfind('/');
    if (slash == std::string::npos) return "";
    const auto marker = path.find('~', slash + 1);
    return marker == std::string::npos ? "" : path.substr(slash + 1, marker - slash - 1);
}

static void save(const fs::path& path, const Json& data) {
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream stream(temporary);
    stream << data.dump(2) << '\n';
    stream.close();
    if (!stream) throw std::runtime_error("Cannot write message state");
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot replace message state");
    }
#else
    fs::rename(temporary, path);
#endif
}

#include "settings.hpp"

static bool root_desktop_turn(const Json& payload) {
    const auto turn = field(payload, "turn_id");
    const auto attribution = payload.value("turn_attribution", Json::object());
    return !turn.empty() && field(attribution, "turn_trigger") == "composer" &&
        field(attribution, "root_turn_id") == turn &&
        attribution.value("parent_turn_id", Json(nullptr)).is_null() &&
        attribution.value("initiating_agent_path", Json(nullptr)).is_null();
}

static fs::path repository_root(fs::path path) {
    for (; !path.empty() && path != path.root_path(); path = path.parent_path()) {
        const auto dot_git = path / ".git";
        if (fs::is_directory(dot_git)) return path;
        if (!fs::is_regular_file(dot_git)) continue;
        std::ifstream git(dot_git);
        std::string line;
        std::getline(git, line);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.starts_with("gitdir: ")) return {};
        const auto location = line.substr(8);
        auto admin = location.size() > 2 && location[1] == ':' ? project_path(location) : local_path(location);
        if (admin.is_relative()) admin = path / admin;
        std::ifstream common_file(admin / "commondir");
        std::string common;
        std::getline(common_file, common);
        if (!common.empty() && common.back() == '\r') common.pop_back();
        if (common.empty()) return {};
        auto common_dir = common.size() > 2 && common[1] == ':' ? project_path(common) : local_path(common);
        if (common_dir.is_relative()) common_dir = admin / common_dir;
        common_dir = fs::weakly_canonical(common_dir);
        return common_dir.filename() == ".git" ? common_dir.parent_path() : fs::path{};
    }
    return {};
}

static bool at_or_under(const fs::path& child, const fs::path& root) {
    if (child.empty() || root.empty()) return false;
    auto part = child.begin();
    for (const auto& component : root) {
        if (part == child.end() || *part++ != component) return false;
    }
    return true;
}

static std::string owning_project(const Json& metadata, const Json& desktop, const Json& automatic) {
    const auto cwd = project_path(field(metadata, "cwd"));
    const auto thread = field(metadata, "id");
    const auto projects = desktop.value("local-projects", Json::object());
    const auto assignments = desktop.value("thread-project-assignments", Json::object());
    const auto projectless = desktop.value("projectless-thread-ids", Json::array());
    if (projectless.is_array() && std::find(projectless.begin(), projectless.end(), Json(thread)) != projectless.end()) return "";
    if (assignments.contains(thread)) {
        const auto& value = assignments.at(thread);
        const auto project_id = value.is_string() ? value.get<std::string>() : field(value, "projectId");
        if (!project_id.empty()) {
            if (!projects.contains(project_id)) return "";
            const auto roots = projects.at(project_id).value("rootPaths", Json::array());
            if (roots.size() == 1 && roots.front().is_string()) return path_text(project_path(roots.front().get<std::string>()));
            for (const auto& root : roots) {
                if (root.is_string() && project_path(root.get<std::string>()) == cwd) return path_text(cwd);
            }
            return "";
        }
    }
    auto candidates = automatic;
    for (const auto& project : projects) {
        for (const auto& root : project.value("rootPaths", Json::array())) {
            if (root.is_string()) candidates[path_text(project_path(root.get<std::string>()))] = true;
        }
    }
    if (candidates.contains(path_text(cwd))) return path_text(cwd);
    const auto repository = repository_root(cwd);
    std::string best;
    for (const auto& [root, ignored] : candidates.items()) {
        if (root.size() > best.size() && at_or_under(repository, local_path(root))) best = root;
    }
    return best;
}

static bool has_new_desktop_answer(const fs::path& path, std::int64_t since) {
    std::ifstream file(path);
    std::string line, active;
    bool user = false, answer = false;
    while (std::getline(file, line)) {
        auto event = Json::parse(line, nullptr, false);
        if (!event.is_object() || !event.contains("payload")) continue;
        const auto& payload = event["payload"];
        const auto kind = field(payload, "type");
        if (kind == "task_started") {
            active = root_desktop_turn(payload) && payload.value("started_at", std::int64_t{0}) >= since
                ? field(payload, "turn_id") : "";
            user = answer = false;
        }
        if (active.empty()) continue;
        user |= field(payload, "role") == "user";
        if (field(payload, "role") == "assistant" && field(payload, "phase") == "final_answer") {
            answer = false;
            for (const auto& part : payload.value("content", Json::array())) answer |= !field(part, "text").empty();
        }
        if (kind == "task_complete" && field(payload, "turn_id") == active && user && answer) return true;
    }
    return false;
}

static std::pair<std::string, std::string> completed_turn(const fs::path& transcript,
    const std::string& client_id, const std::string& legacy_prompt, bool* running = nullptr) {
    std::ifstream stream(transcript);
    std::string line, active, answer;
    bool matched = false;
    while (std::getline(stream, line)) {
        const auto event = Json::parse(line, nullptr, false);
        if (!event.is_object() || !event.contains("payload")) continue;
        const auto& payload = event["payload"];
        const auto kind = field(payload, "type");
        if (kind == "task_started") {
            if (running) *running = false;
            active = field(payload, "turn_id");
            matched = false;
            answer.clear();
        }
        if (client_id.empty() && field(payload, "role") == "user" && payload.contains("content")) {
            for (const auto& part : payload["content"]) {
                if (field(part, "text") == legacy_prompt) matched = true;
            }
        }
        if (!client_id.empty() && kind == "item_completed" && field(payload, "turn_id") == active &&
            payload.contains("item")) {
            const auto& item = payload.at("item");
            if (field(item, "type") == "UserMessage" && field(item, "client_id") == client_id) matched = true;
        }
        if (!matched || active.empty()) continue;
        if (running) *running = true;
        if (field(payload, "role") == "assistant" && field(payload, "phase") == "final_answer") {
            answer.clear();
            if (payload.contains("content")) {
                for (const auto& part : payload["content"]) {
                    if (field(part, "type") == "output_text") answer += field(part, "text");
                }
            }
        }
        if (kind == "task_complete" && field(payload, "turn_id") == active && !answer.empty()) return {active, answer};
        if ((kind == "turn_aborted" || kind == "task_complete") && field(payload, "turn_id") == active) {
            if (running) *running = false;
            return {active, ""};
        }
    }
    return {};
}

static std::optional<std::string> current_turn(const fs::path& transcript) {
    std::ifstream stream(transcript, std::ios::binary | std::ios::ate);
    if (!stream) return std::nullopt;
    const auto size = static_cast<std::streamoff>(stream.tellg());
    // Find the latest complete lifecycle record without replaying the whole transcript.
    for (auto length = std::min<std::streamoff>(size, 65536); length > 0;) {
        const auto offset = size - length;
        stream.clear();
        stream.seekg(offset);
        std::string tail(static_cast<size_t>(length), '\0');
        if (!stream.read(tail.data(), length)) return std::nullopt;
        const auto first_line = offset == 0 ? 0 : tail.find('\n') + 1;
        auto end = tail.rfind('\n');
        while (end != std::string::npos && end >= first_line) {
            const auto before = end > 0 ? tail.rfind('\n', end - 1) : std::string::npos;
            const auto begin = before == std::string::npos ? 0 : before + 1;
            if (begin >= first_line && begin < end) {
                const auto event = Json::parse(tail.begin() + begin, tail.begin() + end, nullptr, false);
                if (event.is_object() && event.contains("payload")) {
                    const auto& payload = event["payload"];
                    const auto kind = field(payload, "type");
                    const auto turn = field(payload, "turn_id");
                    if (!turn.empty()) {
                        if (kind == "task_started") return turn;
                        if (kind == "task_complete" || kind == "turn_aborted") return std::string{};
                    }
                }
            }
            end = before;
        }
        if (length == size) break;
        length = length >= size / 2 ? size : length * 2;
    }
    return std::nullopt;
}

class Bridge {
public:
    explicit Bridge(Json configuration) : config_(std::move(configuration)),
        directory_(local_path(field(config_, "state_directory"))) {
        fs::create_directories(directory_);
        const auto control = local_path(field(config_, "control_directory"));
        if (!control.empty()) {
            fs::create_directories(control);
            const auto existing = read_object(control / "bindings.json");
            auto& groups = config_["groups"];
            for (auto item = groups.begin(); item != groups.end();) {
                const auto saved = existing.value(field(item.value(), "thread_id"), Json::object());
                if (!saved.empty() && (saved.contains("handoff_target") || saved.contains("disconnected_at") || saved.contains("unbound") ||
                    field(saved, "chat_id") != item.key())) item = groups.erase(item);
                else ++item;
            }
            for (const auto& [thread, binding] : existing.items()) {
                const auto chat = field(binding, "chat_id");
                if (!chat.empty() && !binding.contains("handoff_target") && !binding.contains("disconnected_at") && !binding.contains("unbound") &&
                    !groups.contains(chat)) groups[chat] = binding;
            }
            for (auto item = groups.begin(); item != groups.end();) {
                const auto job = read_object(control / "deletions" / (field(item.value(), "thread_id") + ".json"));
                if (job.value("codex_deleted", false)) item = groups.erase(item);
                else ++item;
            }
        }
        for (const auto& [chat, binding] : config_.at("groups").items()) {
            const auto transcript = local_path(field(binding, "transcript"));
            if (!fs::exists(transcript)) continue;
            std::ifstream log(transcript);
            std::string first;
            std::getline(log, first);
            const auto meta = Json::parse(first).at("payload");
            if (meta.at("id") != binding.at("thread_id") || meta.at("cwd") != binding.at("recorded_cwd")) {
                throw std::runtime_error("Configured chat does not match its session transcript");
            }
        }
    }
    bool serve() {
        auto arguments = lark({"event", "consume", "im.message.receive_v1"});
        if (const auto timeout = field(config_, "listen_timeout"); !timeout.empty()) {
            arguments.insert(arguments.end(), {"--timeout", timeout});
        }
        Process listener(std::move(arguments), true);
        std::unique_ptr<Process> card_listener;
        std::jthread card_reader;
        if (config_.value("enable_card_actions", false)) {
            card_listener = std::make_unique<Process>(lark({"event", "consume", "card.action.trigger"}), true);
            card_reader = std::jthread([&] {
                std::string line;
                while (card_listener->read(line)) {
                    try {
                        accept_card(Json::parse(line));
                    } catch (const std::exception& error) {
                        std::cerr << "Card callback: " << error.what() << '\n';
                    }
                }
            });
        }
        std::atomic<bool> ended{false};
        std::jthread reader([&] {
            std::string line;
            while (listener.read(line)) {
                try {
                    accept(Json::parse(line));
                } catch (const std::exception& error) {
                    std::cerr << "Receive: " << error.what() << '\n';
                }
            }
            ended = true;
        });
        auto next_group_sync = std::chrono::steady_clock::now();
        auto next_discovery = next_group_sync;
        bool stopping = false;
        while (!ended) {
            if (stop_requested()) {
                stopping = true;
#ifdef _WIN32
                listener.close_input();
#else
                listener.terminate();
#endif
                break;
            }
            if (std::chrono::steady_clock::now() >= next_discovery) {
                const auto control = local_path(field(config_, "control_directory"));
                if (!control.empty()) save(control / "heartbeat.json", {{"time", epoch_now()}});
                process_unbinds();
                process_handoffs();
                observe_desktop_deletions();
                process_deletions();
                discover();
                process_diagnostics();
                next_discovery = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            }
            capture_desktop_results();
            process_remote_events();
            deliver_pending();
            if (std::chrono::steady_clock::now() >= next_group_sync) {
                try {
                    sync_groups();
                } catch (const std::exception& error) {
                    std::cerr << "Group appearance: " << error.what() << '\n';
                }
                next_group_sync = std::chrono::steady_clock::now() +
                    std::chrono::seconds(std::max(5, config_.value("group_sync_seconds", 15)));
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        reader.join();
        if (card_listener) {
#ifdef _WIN32
            card_listener->close_input();
#else
            card_listener->terminate();
#endif
            card_reader.join();
        }
        capture_desktop_results();
        deliver_pending();
        const auto listener_status = listener.finish();
        if (!stopping && listener_status != 0) throw std::runtime_error("Feishu listener exited with an error");
        return stopping;
    }
    void sync_groups() {
        std::lock_guard lock(mutex_);
        const auto defaults = config_.value("group_appearance", Json::object());
        const auto path = directory_ / "group-appearance.json";
        Json state = Json::object();
        if (fs::exists(path)) {
            std::ifstream file(path);
            state = Json::parse(file);
        }
        std::unique_ptr<Codex> titles;
        const auto groups = config_.at("groups");
        for (const auto& [chat, binding] : groups.items()) {
            try {
                auto appearance = defaults;
                appearance.update(binding.value("appearance", Json::object()));
                const auto endpoint = "/open-apis/im/v1/chats/" + chat;
                const auto current = group_info(chat);
                if (detach_dissolved(chat, current) || !appearance.value("managed", true)) continue;
                if (field(current, "chat_type") != "private") throw std::runtime_error("Group is no longer private");
                Json changes = Json::object();
                auto title = appearance.value("fixed_title", std::string{});
                if (appearance.value("follow_title", true)) {
                    if (!titles) titles = std::make_unique<Codex>(field(config_, "codex_cli"));
                    title = titles->read(field(binding, "thread_id"));
                }
                if (!title.empty()) {
                    const auto desired = limit_group_name(appearance.value("prefix", std::string("Codex：")) + title);
                    if (field(current, "name") != desired) changes["name"] = desired;
                }
                const auto image = appearance.value("avatar_file", std::string("assets/codex.png"));
                const auto key = avatar_key(image, state);
                auto& applied = state["groups"][chat];
                const auto current_avatar = field(current, "avatar");
                const auto current_key = avatar_image_key(current_avatar);
                const bool current_matches = current_key.empty()
                    ? field(applied, "avatar_key") == key && field(applied, "avatar_url") == current_avatar
                    : current_key == key;
                if (!key.empty() && !current_matches) changes["avatar"] = key;
                if (changes.empty()) continue;
                feishu({"api", "PUT", endpoint, "--data", changes.dump()});
                const auto updated = feishu({"api", "GET", endpoint});
                if (changes.contains("name") && updated.at("name") != changes.at("name")) {
                    throw std::runtime_error("Updated group name could not be verified");
                }
                const auto verified_avatar = field(updated, "avatar");
                if (changes.contains("avatar") && (verified_avatar.empty() ||
                    (!avatar_image_key(verified_avatar).empty() && avatar_image_key(verified_avatar) != key))) {
                    throw std::runtime_error("Updated group avatar could not be verified");
                }
                if (changes.contains("avatar")) {
                    applied["avatar_key"] = key;
                    applied["avatar_url"] = verified_avatar;
                }
                applied["name"] = field(updated, "name");
                save(path, state);
                std::cout << "GROUP_UPDATED " << chat << " " << changes.dump() << std::endl;
            } catch (const std::exception& error) {
                std::cerr << "Group " << chat << ": " << error.what() << '\n';
            }
        }
    }
private:
    static constexpr std::string_view dissolved_chat_code = "232009";
    static constexpr std::string_view outside_chat_code = "230002";
    Json group_info(const std::string& chat) const {
        try {
            return feishu({"api", "GET", "/open-apis/im/v1/chats/" + chat});
        } catch (const ExternalError& error) {
            if (error.code == dissolved_chat_code) return {{"chat_status", "dissolved"}};
            throw;
        }
    }
    void stop_group_jobs(const std::string& chat, const std::string& thread, const char* reason) {
        for (const auto& entry : fs::directory_iterator(directory_)) {
            if (entry.path().extension() != ".json") continue;
            auto job = read_object(entry.path());
            if (field(job, "chat_id") != chat || field(job, "thread_id") != thread) continue;
            const auto phase = field(job, "state");
            if (phase == "received" || phase == "queued" || phase == "queue_requested" || phase == "control_requested" ||
                phase == "codex_completed" || phase == "feishu_accepted") {
                job["disconnected_stage"] = phase;
                job["state"] = reason;
                job.erase("retry_at");
            } else if (!job.contains("progress_retry_at")) continue;
            job.erase("progress_retry_at");
            save(entry.path(), job);
        }
    }
    bool detach_dissolved(const std::string& chat, const Json& info) {
        if (field(info, "chat_status") != "dissolved") return false;
        auto& groups = config_.at("groups");
        if (!groups.contains(chat)) return true;
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty()) throw std::runtime_error("Group recovery requires a control directory");
        auto binding = groups.at(chat);
        const auto thread = field(binding, "thread_id");
        binding["chat_id"] = chat;
        binding["paused_turn"] = field(desktop_cursor(thread), "pause_turn");
        binding["disconnected_at"] = epoch_now();
        auto saved = read_object(control / "bindings.json");
        stop_group_jobs(chat, thread, "group_disconnected");
        saved[thread] = std::move(binding);
        save(control / "bindings.json", saved);
        groups.erase(chat);
        std::erase_if(approvals_, [&](const auto& entry) { return entry.second.chat == chat; });
        std::cout << "GROUP_DISCONNECTED " << thread << ' ' << chat << std::endl;
        return true;
    }
    bool unbind_group(const fs::path& control, const Json& request) {
        const auto thread = field(request, "thread");
        const auto chat = field(request, "chat");
        if (!handoff_thread_id(thread) || chat.empty()) return false;
        const auto file = control / "bindings.json";
        auto saved = read_object(file);
        auto& groups = config_.at("groups");
        auto binding = saved.value(thread, groups.value(chat, Json::object()));
        if (binding.contains("unbound") || binding.contains("handoff_target") || field(binding, "thread_id") != thread ||
            field(binding, "cursor_route") != field(request, "generation") ||
            (saved.contains(thread) && field(binding, "chat_id") != chat) ||
            (groups.contains(chat) && field(groups.at(chat), "thread_id") != thread)) return false;
        const auto deletion = read_object(control / "deletions" / (thread + ".json"));
        if (deletion.value("codex_deleted", false) || (field(deletion, "status") != "failed" && !deletion.empty())) return false;
        const auto handoffs = read_object(control / "settings.json").value("handoff_requests", Json::object());
        if (handoff_in_progress(handoffs.value(thread, Json::object()))) return false;
        if (!binding.contains("disconnected_at")) binding["paused_turn"] = field(desktop_cursor(thread), "pause_turn");
        binding["chat_id"] = chat;
        binding.erase("disconnected_at");
        auto history = binding.value("unbinding_history", Json::array());
        binding["unbound"] = {{"at", epoch_now()}, {"version", history.size() + 1}, {"chat_id", chat}};
        history.push_back(binding.at("unbound"));
        binding["unbinding_history"] = std::move(history);
        stop_group_jobs(chat, thread, "group_unbound");
        saved[thread] = std::move(binding);
        save(file, saved);
        groups.erase(chat);
        std::erase_if(approvals_, [&](const auto& item) { return item.second.chat == chat; });
        std::cout << "GROUP_UNBOUND " << thread << ' ' << chat << std::endl;
        return true;
    }
    void process_unbinds() {
        const auto control = local_path(field(config_, "control_directory"));
        const auto requests = control / "unbind-requests";
        if (control.empty() || !fs::is_directory(requests)) return;
        std::lock_guard lock(mutex_);
        for (const auto& entry : fs::directory_iterator(requests)) {
            if (entry.path().extension() != ".json") continue;
            try {
                unbind_group(control, read_object(entry.path()));
                fs::remove(entry.path());
            } catch (const std::exception& error) {
                std::cerr << "Group unbind: " << error.what() << '\n';
            }
        }
    }
    bool routing_held(const std::string& thread) const {
        const auto control = local_path(field(config_, "control_directory"));
        return !control.empty() && !thread.empty() &&
            fs::exists(control / "routing-hold" / (thread + ".json"));
    }
    bool stop_requested() const {
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty()) return false;
#ifdef _WIN32
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        return read_object(control / "stop-request.json").value("pid", 0L) == pid;
    }
    static bool rollout_exists(const fs::path& root, const std::string& thread) {
        const auto suffix = "-" + thread + ".jsonl";
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            if (path_text(entry.path().filename()).ends_with(suffix)) return true;
        }
        return false;
    }
    static fs::path handoff_rollout(const fs::path& root, const std::string& thread) {
        if (!fs::is_directory(root)) return {};
        const auto suffix = "-" + thread + ".jsonl";
        fs::path result;
        for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied)) {
            if (!path_text(entry.path().filename()).ends_with(suffix) || !entry.is_regular_file()) continue;
            if (!result.empty()) throw std::runtime_error("会话存在多个本地记录");
            result = entry.path();
        }
        return result;
    }
    bool handoff_delivery_idle(const std::string& source) const {
        if (queue_workers_.contains(source)) return false;
        for (const auto& [_, approval] : approvals_) {
            if (approval.thread == source && approval.closing_text.empty()) return false;
        }
        for (const auto& entry : fs::directory_iterator(directory_)) {
            if (entry.path().extension() != ".json" || entry.path() == desktop_cursor_path(source)) continue;
            const auto job = read_object(entry.path());
            if (field(job, "thread_id") != source) continue;
            const auto state = field(job, "state");
            if (state == "received" || state == "queue_requested" || state == "queued" ||
                state == "control_requested" || state == "codex_completed" || state == "feishu_accepted") return false;
        }
        return true;
    }
    std::string transfer_handoff(const fs::path& control, const std::string& source, const Json& request) {
        const auto destination = field(request, "destination");
        if (!handoff_thread_id(source) || !handoff_thread_id(destination) || source == destination) {
            throw std::runtime_error("交接会话 ID 无效");
        }
        const auto binding_file = control / "bindings.json";
        auto saved = read_object(binding_file);
        const auto original = saved.value(source, Json::object());
        if (field(original, "handoff_target") == destination) {
            if (original.contains("disconnected_at")) return "交接已完成，原群已解散，请为新会话手动重连";
            return "已迁移，原群由新会话继续使用";
        }
        auto& groups = config_.at("groups");
        const auto old = std::find_if(groups.begin(), groups.end(), [&](const auto& binding) {
            return field(binding, "thread_id") == source;
        });
        if (old == groups.end() && !original.contains("disconnected_at")) throw std::runtime_error("原会话没有可迁移的群");
        const auto chat = old == groups.end() ? field(original, "chat_id") : old.key();
        if (!std::regex_match(chat, std::regex("oc_[A-Za-z0-9_]+"))) throw std::runtime_error("原飞书群 ID 无效");
        const auto pairing = read_object(control / "private-setup.json");
        if (saved.contains(destination) ||
            std::any_of(groups.begin(), groups.end(), [&](const auto& binding) { return field(binding, "thread_id") == destination; }) ||
            field(read_object(control / "private-binding.json"), "thread_id") == destination ||
            (pairing.value("expires_at", std::int64_t{0}) > epoch_now() && field(pairing, "thread_id") == destination)) {
            throw std::runtime_error("新会话已经绑定或预约了其他飞书会话");
        }
        if (fs::exists(control / "deletions" / (source + ".json")) ||
            fs::exists(control / "deletions" / (destination + ".json")) ||
            routing_held(source) || routing_held(destination)) throw std::runtime_error("会话存在删除或路由限制");
        auto next = old == groups.end() ? original : old.value();
        if (!next.contains("disconnected_at")) {
            const auto group = group_info(chat);
            if (detach_dissolved(chat, group)) {
                saved = read_object(binding_file);
                next = saved.at(source);
            } else if (field(group, "chat_type") != "private" || field(group, "owner_id") != field(config_, "allowed_sender") ||
                field(group, "user_count") != "1" || field(group, "bot_count") != "1") {
                throw std::runtime_error("原飞书群已经不符合私有群绑定条件");
            }
        }
        const bool disconnected = next.contains("disconnected_at");
        if (!disconnected && !handoff_delivery_idle(source)) return "等待原会话消息处理完成";

        const auto sessions = local_path(field(config_, "sessions_directory"));
        const auto archived = sessions.parent_path() / "archived_sessions";
        const auto original_file = handoff_rollout(archived, source);
        const auto target_file = handoff_rollout(sessions, destination);
        if (original_file.empty() || target_file.empty()) return "等待旧会话归档及新会话记录就绪";
        std::ifstream log(target_file, std::ios::binary);
        std::string first;
        std::getline(log, first);
        const auto meta = Json::parse(first).at("payload");
        const auto cwd = field(meta, "cwd");
        const auto history = meta.value("history_base", Json::object());
        if (field(meta, "id") != destination || cwd.empty() || field(meta, "forked_from_id") != source ||
            (history.is_object() && field(history, "thread_id") != "" && field(history, "thread_id") != source)) {
            throw std::runtime_error("新会话记录与确认的交接来源不符");
        }
        const auto offset = fs::file_size(target_file);
        Codex codex(field(config_, "codex_cli"));
        if (!codex.persisted_threads(Json::array({source}), true).contains(source) ||
            !codex.persisted_threads(Json::array({destination}), false).contains(destination)) {
            return "等待 Codex 确认旧会话归档及新会话生效";
        }
        const auto destination_thread = codex.snapshot(destination);
        if (!disconnected) {
            const auto source_turn = current_turn(original_file);
            const auto target_turn = current_turn(target_file);
            if ((source_turn && !source_turn->empty()) || (target_turn && !target_turn->empty())) return "等待新旧会话结束执行";
            const auto status = field(destination_thread.value("status", Json::object()), "type");
            if (status != "idle" && status != "notLoaded") return "等待新会话进入空闲";
            if (!codex.queue_empty(source)) return "等待原 Codex 队列清空";
            log.clear();
            log.seekg(static_cast<std::streamoff>(offset) - 1);
            if (log.get() != '\n') return "等待新会话记录写入完毕";
        }
        next["thread_id"] = destination;
        next["chat_id"] = chat;
        next["transcript"] = path_text(target_file);
        next["recorded_cwd"] = cwd;
        next["auto_since"] = 0;
        next["handoff_from"] = source;
        const auto title = field(destination_thread, "name");
        if (!title.empty()) next["title"] = title;
        const auto requests = read_object(control / "settings.json").value("handoff_requests", Json::object());
        if (requests.value(source, Json::object()) != request || fs::exists(control / "deletions" / (source + ".json")) ||
            (!disconnected && fs::file_size(target_file) != offset)) return "交接请求或会话记录已更新，等待重新检查";

        Json cursor{{"offset", offset}, {"active", Json::object()}};
        const auto pause = disconnected ? field(next, "paused_turn") : field(desktop_cursor(source), "pause_turn");
        if (!pause.empty()) cursor.update(Json{{"pause_turn", pause}, {"inherited_pause", true}});
        next.erase("cursor_route");
        next["handoff_cursor"] = std::move(cursor);
        // Publish the route, initial cursor and old-route tombstone in one atomic write.
        saved[source] = {{"thread_id", source}, {"chat_id", chat}, {"handoff_target", destination}};
        if (disconnected) saved[source]["disconnected_at"] = next.at("disconnected_at");
        if (next.contains("unbinding_history")) {
            saved[source]["unbinding_history"] = next.at("unbinding_history");
            next.erase("unbinding_history");
        }
        saved[destination] = next;
        save(binding_file, saved);
        if (disconnected) return "交接已完成，原群已解散，请为新会话手动重连";
        groups[chat] = std::move(next);
        std::cout << "GROUP_HANDOFF " << source << ' ' << destination << ' ' << chat << std::endl;
        return "已迁移，原群由新会话继续使用";
    }
    void process_handoffs() {
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty()) return;
        try {
            const auto requests = read_object(control / "settings.json").value("handoff_requests", Json::object());
            if (requests.empty()) return;
            std::lock_guard lock(mutex_);
            const auto file = control / "handoff-results.json";
            auto results = Json::object();
            for (const auto& [source, request] : requests.items()) {
                std::string message;
                try {
                    if (!field(request, "destination").empty()) message = transfer_handoff(control, source, request);
                    else if (request.value("expires_at", std::int64_t{0}) <= epoch_now()) message = "交接预约已过期";
                } catch (const std::exception& error) {
                    message = error.what();
                }
                if (!message.empty()) results[source] = {{"message", message}};
            }
            if (results != read_object(file)) save(file, results);
        } catch (const std::exception& error) {
            std::cerr << "Group handoff: " << error.what() << '\n';
        }
    }
    void observe_desktop_deletions() {
        if (!config_.value("watch_desktop_deletions", false)) return;
        const auto control = local_path(field(config_, "control_directory"));
        const auto sessions = local_path(field(config_, "sessions_directory"));
        const auto archived_sessions = sessions.parent_path() / "archived_sessions";
        if (control.empty() || sessions.empty() || !fs::is_directory(sessions) ||
            !fs::is_directory(archived_sessions)) return;
        try {
            std::lock_guard lock(mutex_);
            const auto& groups = config_.at("groups");
            if (groups.empty()) return;
            auto ids = Json::array();
            for (const auto& binding : groups) ids.push_back(field(binding, "thread_id"));
            Codex codex(field(config_, "codex_cli"));
            const auto active = codex.persisted_threads(ids, false);
            const auto archived = codex.persisted_threads(ids, true);
            // A blank snapshot across all bound threads can also mean a reset or an unavailable store.
            if (active.empty() && archived.empty()) return;
            const auto lifecycle = control / "desktop-lifecycle.json";
            auto observations = read_object(lifecycle);
            const auto handoffs = read_object(control / "settings.json").value("handoff_requests", Json::object());
            const auto jobs = control / "deletions";
            auto next = observations;
            for (const auto& [chat, binding] : groups.items()) {
                const auto thread = field(binding, "thread_id");
                if (!std::regex_match(chat, std::regex("oc_[A-Za-z0-9]+")) ||
                    !std::regex_match(thread, std::regex("[0-9a-fA-F-]{36}"))) continue;
                if (handoff_in_progress(handoffs.value(thread, Json::object()))) continue;
                const auto job = jobs / (thread + ".json");
                if (fs::exists(job)) continue;
                auto previous = observations.value(thread, Json::object());
                if (active.contains(thread) || archived.contains(thread)) {
                    next[thread] = {{"chat_id", chat}, {"last_present", archived.contains(thread) ? "archived" : "active"}};
                    continue;
                }
                if (field(previous, "chat_id") != chat || field(previous, "last_present").empty()) continue;
                const auto file = local_path(field(binding, "transcript"));
                if (file.empty() || fs::exists(file) || rollout_exists(sessions, thread) ||
                    rollout_exists(archived_sessions, thread)) {
                    previous.erase("missing_since");
                    previous.erase("missing_samples");
                    next[thread] = previous;
                    continue;
                }
                const auto now = epoch_now();
                const auto since = previous.value("missing_since", now);
                previous["missing_since"] = since;
                const auto samples = previous.value("missing_samples", 0) + 1;
                previous["missing_samples"] = samples;
                next[thread] = previous;
                if (samples < 3 || now - since < 12) continue;
                fs::create_directories(jobs);
                save(job, {{"thread_id", thread}, {"chat_id", chat}, {"status", "queued"},
                    {"codex_deleted", true}, {"source", "desktop_lifecycle"},
                    {"last_present", field(previous, "last_present")}, {"confirmed_at", now}});
                std::cout << "DESKTOP_DELETION_CONFIRMED " << thread << ' ' << chat << std::endl;
            }
            if (next != observations) save(lifecycle, next);
        } catch (const std::exception& error) {
            std::cerr << "Desktop lifecycle: " << error.what() << '\n';
        }
    }
    void process_deletions() {
        const auto control = local_path(field(config_, "control_directory"));
        const auto jobs = control / "deletions";
        if (control.empty() || !fs::is_directory(jobs)) return;
        std::lock_guard lock(mutex_);
        for (const auto& entry : fs::directory_iterator(jobs)) {
            if (entry.path().extension() != ".json") continue;
            auto job = read_object(entry.path());
            const auto status = field(job, "status");
            if (status != "queued" && status != "codex_deleted") continue;
            const auto thread = field(job, "thread_id");
            const auto chat = field(job, "chat_id");
            try {
                const auto endpoint = "/open-apis/im/v1/chats/" + chat;
                if (!std::regex_match(chat, std::regex("oc_[A-Za-z0-9]+")) ||
                    entry.path().stem() != thread || !std::regex_match(thread, std::regex("[0-9a-fA-F-]{36}"))) {
                    throw std::runtime_error("删除请求中的会话或群 ID 无效");
                }
                auto& groups = config_.at("groups");
                auto bindings = read_object(control / "bindings.json");
                if (!field(bindings.value(thread, Json::object()), "handoff_target").empty() ||
                    (groups.contains(chat) && field(groups.at(chat), "thread_id") != thread)) {
                    throw std::runtime_error("群已迁移到其他会话");
                }
                if (!job.value("codex_deleted", false) &&
                    (!groups.contains(chat) || field(groups.at(chat), "thread_id") != thread)) {
                    throw std::runtime_error("会话与群的绑定已经变更");
                }
                const auto group = group_info(chat);
                const bool already_dissolved = field(group, "chat_status") == "dissolved";
                if (already_dissolved && !job.value("codex_deleted", false)) {
                    detach_dissolved(chat, group);
                    throw std::runtime_error("飞书群已经解散");
                }
                if (!already_dissolved && (field(group, "chat_type") != "private" ||
                    field(group, "owner_id") != field(config_, "allowed_sender") ||
                    field(group, "user_count") != "1" || field(group, "bot_count") != "1")) {
                    throw std::runtime_error("群已经不符合原有私有绑定条件");
                }
                if (!job.value("codex_deleted", false)) {
                    job["status"] = "deleting_codex";
                    save(entry.path(), job);
                    Codex codex(field(config_, "codex_cli"));
                    codex.delete_thread(thread);
                    job["codex_deleted"] = true;
                    job["status"] = "codex_deleted";
                    save(entry.path(), job);
                }
                groups.erase(chat);
                if (!already_dissolved) feishu({"api", "DELETE", endpoint});
                job["status"] = "finished";
                job["completed_at"] = epoch_now();
                save(entry.path(), job);
                if (bindings.contains(thread)) {
                    bindings.erase(thread);
                    save(control / "bindings.json", bindings);
                }
                std::cout << "DISBANDED " << thread << ' ' << chat << std::endl;
            } catch (const std::exception& error) {
                job["status"] = "failed";
                job["error"] = std::string(job.value("codex_deleted", false) ? "Codex 已删；群未确认解散：" : "Codex 删除未确认：") + error.what();
                save(entry.path(), job);
                std::cerr << "Deletion " << thread << ": " << error.what() << '\n';
            }
        }
    }
    void discover() {
        const auto control = local_path(field(config_, "control_directory"));
        const auto sessions = local_path(field(config_, "sessions_directory"));
        if (control.empty() || sessions.empty()) return;
        try {
            const auto settings = read_object(control / "settings.json");
            const auto automatic = automatic_projects(settings);
            const auto manual = settings.value("manual", Json::object());
            const auto reconnect = settings.value("reconnect", Json::object());
            const auto handoffs = settings.value("handoff_requests", Json::object());
            if (automatic.empty() && manual.empty() && reconnect.empty()) return;
            const auto desktop = read_object(sessions.parent_path() / ".codex-global-state.json");
            std::int64_t earliest = epoch_now();
            for (const auto& [project, start] : automatic.items()) earliest = std::min(earliest, start.get<std::int64_t>());
            std::lock_guard lock(mutex_);
            auto bindings = read_object(control / "bindings.json");
            const auto private_route = read_object(control / "private-binding.json");
            const auto pairing = read_object(control / "private-setup.json");
            for (const auto& entry : fs::recursive_directory_iterator(sessions, fs::directory_options::skip_permission_denied)) {
                if (entry.path().extension() != ".jsonl" || !entry.is_regular_file()) continue;
#ifdef _MSC_VER
                // MSVC's file clock converts through UTC rather than providing to_sys.
                const auto modified = std::chrono::clock_cast<std::chrono::system_clock>(entry.last_write_time());
#else
                const auto modified = fs::file_time_type::clock::to_sys(entry.last_write_time());
#endif
                const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                    modified.time_since_epoch()).count();
                if (manual.empty() && reconnect.empty() && age < earliest) continue;
                std::ifstream log(entry.path());
                std::string first;
                std::getline(log, first);
                const auto row = Json::parse(first, nullptr, false);
                if (!row.is_object() || !row.contains("payload")) continue;
                const auto& meta = row.at("payload");
                const auto thread = field(meta, "id");
                if (thread.empty() || field(meta, "cwd").empty() || routing_held(thread)) continue;
                const auto previous = bindings.value(thread, Json::object());
                const auto recovery = reconnect.value(thread, Json::object());
                const auto unbound = previous.value("unbound", Json::object());
                const auto version = unbound.value("version", 0);
                const bool reconnecting = !previous.contains("handoff_target") &&
                    (previous.contains("disconnected_at") || version > 0) && recovery.value("unbind_version", 0) == version &&
                    field(recovery, "old_chat") == field(previous, "chat_id") && !field(recovery, "old_chat").empty();
                if (bindings.contains(thread) && !reconnecting) continue;
                const auto reservation = handoffs.value(field(meta, "forked_from_id"), Json::object());
                if (!reconnecting && (handoff_reserved(handoffs, thread) || (field(reservation, "destination").empty() &&
                    reservation.value("expires_at", std::int64_t{0}) > epoch_now()))) continue;
                if (reconnecting && handoff_in_progress(handoffs.value(thread, Json::object()))) continue;
                if (thread == field(private_route, "thread_id") ||
                    (pairing.value("expires_at", std::int64_t{0}) > epoch_now() && thread == field(pairing, "thread_id"))) continue;
                const auto& groups = config_.at("groups");
                if (std::any_of(groups.begin(), groups.end(), [&](const auto& b) { return field(b, "thread_id") == thread; })) continue;
                const bool requested = reconnecting || manual.contains(thread);
                const auto project = requested ? "" : owning_project(meta, desktop, automatic);
                if (!requested && (!automatic.contains(project) || age < earliest)) continue;
                const auto since = requested ? 0 : automatic.at(project).get<std::int64_t>();
                const auto origin = field(meta, "originator");
                if (!requested && ((origin != "Codex Desktop" && origin != "codex_work_desktop") ||
                    !has_new_desktop_answer(entry.path(), since))) continue;
                try {
                    Codex codex(field(config_, "codex_cli"));
                    const auto title = codex.read(thread);
                    if (title.empty()) continue;
                    const auto configured_chat = manual.value(thread, Json());
                    auto chat = reconnecting ? field(recovery, "chat") :
                        (configured_chat.is_string() ? configured_chat.get<std::string>() : "");
                    const auto owner = field(config_, "allowed_sender");
                    const auto offset = reconnecting ? fs::file_size(entry.path()) : 0;
                    if (reconnecting) {
                        const auto turn = current_turn(entry.path());
                        if (!turn || !turn->empty()) continue;
                        log.clear();
                        log.seekg(static_cast<std::streamoff>(offset) - 1);
                        if (log.get() != '\n') continue;
                    }
                    if (chat.empty()) {
                        const auto appearance = config_.value("group_appearance", Json::object());
                        auto compact_id = thread;
                        std::erase(compact_id, '-');
                        const auto key = version > 0 ? "co-u-" + compact_id + "-" + std::to_string(version) :
                            (reconnecting ? "co-r-" + field(recovery, "old_chat") : "co-" + thread);
                        const auto params = Json{{"set_bot_manager", true}, {"user_id_type", "open_id"}, {"uuid", key}};
                        const auto group = Json{{"name", limit_group_name(appearance.value("prefix", std::string("Codex：")) + title)},
                            {"owner_id", owner}, {"user_id_list", Json::array({owner})}, {"chat_type", "private"}, {"chat_mode", "group"}};
                        chat = field(feishu({"api", "POST", "/open-apis/im/v1/chats", "--params", params.dump(), "--data", group.dump()}), "chat_id");
                    }
                    if (chat.empty() || groups.contains(chat)) throw std::runtime_error("群已绑定或创建失败");
                    const auto info = group_info(chat);
                    if (field(info, "chat_status") == "dissolved" || field(info, "chat_type") != "private" || field(info, "owner_id") != owner ||
                        info.value("user_count", std::string{}) != "1" || info.value("bot_count", std::string{}) != "1") {
                        throw std::runtime_error("群成员或群主不符合私有绑定要求");
                    }
                    auto binding = reconnecting ? previous : Json::object();
                    binding.update(Json{{"thread_id", thread}, {"chat_id", chat}, {"title", title},
                        {"transcript", path_text(entry.path())}, {"recorded_cwd", meta["cwd"]}, {"auto_since", since}});
                    if (reconnecting) {
                        if (fs::file_size(entry.path()) != offset) continue;
                        auto cursor = Json{{"offset", offset}, {"active", Json::object()}};
                        const auto pause = field(previous, "paused_turn");
                        if (!pause.empty()) cursor.update(Json{{"pause_turn", pause}, {"inherited_pause", true}});
                        binding["handoff_cursor"] = std::move(cursor);
                        binding["cursor_route"] = chat;
                        if (version > 0) {
                            binding["cursor_route"] = chat + "-u" + std::to_string(version);
                            binding.erase("unbound");
                        }
                        binding.erase("disconnected_at");
                        binding.erase("paused_turn");
                    }
                    bindings[thread] = binding;
                    save(control / "bindings.json", bindings);
                    config_["groups"][chat] = binding;
                    std::cout << "BOUND " << thread << ' ' << chat << std::endl;
                } catch (const std::exception& error) {
                    auto failures = read_object(control / "binding-failures.json");
                    failures[thread] = {{"time", epoch_now()}, {"message", error.what()}};
                    save(control / "binding-failures.json", failures);
                    std::cerr << "Binding " << thread << ": " << error.what() << '\n';
                }
            }
        } catch (const std::exception& error) {
            std::cerr << "Discovery: " << error.what() << '\n';
        }
    }
    void process_diagnostics() {
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty() || !fs::exists(control / "diagnostic-request.json")) return;
        std::lock_guard lock(mutex_);
        try {
            const auto request = read_object(control / "diagnostic-request.json");
            if (request == last_diagnostic_request_) return;
            auto groups = Json::object();
            for (const auto& [chat, binding] : config_.at("groups").items()) {
                const auto transcript = local_path(field(binding, "transcript"));
                const auto thread = field(binding, "thread_id");
                auto probe = Json{{"transcript_readable", static_cast<bool>(std::ifstream(transcript))},
                                  {"paused", !field(desktop_cursor(thread), "pause_turn").empty()}};
                try {
                    const auto info = feishu({"api", "GET", "/open-apis/im/v1/chats/" + chat});
                    probe["feishu_group_readable"] = field(info, "chat_type") == "private";
                } catch (const std::exception& error) {
                    probe["feishu_group_readable"] = false;
                    probe["feishu_error"] = error.what();
                }
                groups[thread] = std::move(probe);
            }
            save(control / "diagnostic-result.json", {{"time", epoch_now()}, {"groups", groups}});
            last_diagnostic_request_ = request;
        } catch (const std::exception& error) {
            std::cerr << "Diagnostics: " << error.what() << '\n';
        }
    }
    void capture_desktop_results() {
        std::lock_guard lock(mutex_);
        for (const auto& [chat, binding] : config_.at("groups").items()) {
            if (routing_held(field(binding, "thread_id"))) continue;
            try {
                capture_desktop_group(chat, binding);
            } catch (const std::exception& error) {
                std::cerr << "Desktop delivery " << chat << ": " << error.what() << '\n';
            }
        }
    }
    fs::path desktop_cursor_path(const std::string& thread) const {
        for (const auto& binding : config_.at("groups")) {
            const auto route = field(binding, "cursor_route");
            if (!route.empty() && field(binding, "thread_id") == thread) {
                return directory_ / ("desktop-cursor-" + thread + "-" + route + ".json");
            }
        }
        return directory_ / ("desktop-cursor-" + thread + ".json");
    }
    Json desktop_cursor(const std::string& thread) const {
        const auto path = desktop_cursor_path(thread);
        if (!fs::exists(path)) {
            for (const auto& binding : config_.at("groups")) {
                if (field(binding, "thread_id") == thread && binding.contains("handoff_cursor")) return binding.at("handoff_cursor");
            }
            return {{"offset", 0}, {"active", Json::object()}};
        }
        std::ifstream input(path);
        return Json::parse(input);
    }
    void capture_desktop_group(const std::string& chat, const Json& binding) {
        const auto thread = field(binding, "thread_id");
        const auto file = local_path(field(binding, "transcript"));
        if (!fs::exists(file)) return;
        const auto cursor_path = desktop_cursor_path(thread);
        const bool initial = !fs::exists(cursor_path) && !binding.contains("handoff_cursor");
        auto cursor = desktop_cursor(thread);
        const auto wake_notice = field(cursor, "wake_notice");
        if (!wake_notice.empty()) record_wake(chat, thread, wake_notice, true);
        if (cursor.at("offset").get<std::uintmax_t>() > fs::file_size(file)) {
            throw std::runtime_error("Session transcript was shortened");
        }
        std::ifstream stream(file, std::ios::binary);
        stream.seekg(cursor.at("offset").get<std::streamoff>());
        if (!stream) throw std::runtime_error("Cannot read the session transcript cursor");
        std::string line;
        bool changed = initial;
        auto& active = cursor.at("active");
        while (std::getline(stream, line) && !stream.eof()) {
            cursor["offset"] = static_cast<std::streamoff>(stream.tellg());
            changed = true;
            const auto event = Json::parse(line, nullptr, false);
            if (!event.is_object() || !event.contains("payload")) continue;
            const auto& payload = event["payload"];
            const auto kind = field(payload, "type");
            if (kind == "task_started") {
                active = Json::object();
                const auto turn = field(payload, "turn_id");
                const auto since = binding.value("auto_since", std::int64_t{0});
                if (root_desktop_turn(payload) && payload.value("started_at", since) >= since) {
                    active = {{"turn_id", turn}, {"user_seen", false}};
                }
                continue;
            }
            if (active.empty()) continue;
            if (field(payload, "role") == "user" && !active.value("user_seen", false)) {
                active["user_seen"] = true;
                if (!initial && field(cursor, "pause_turn").empty()) {
                    cursor["pause_turn"] = active.at("turn_id");
                }
            }
            if (field(payload, "role") == "assistant" && field(payload, "phase") == "final_answer") {
                std::string answer;
                for (const auto& part : payload.value("content", Json::array())) {
                    if (field(part, "type") == "output_text") answer += field(part, "text");
                }
                active["answer"] = std::move(answer);
            }
            if (field(payload, "turn_id") != field(active, "turn_id")) continue;
            if (kind == "task_complete") {
                const auto answer = field(active, "answer");
                if ((!initial || binding.value("auto_since", std::int64_t{0}) > 0) &&
                    binding.value("push_desktop_final", true) && active.value("user_seen", false) && !answer.empty()) {
                    const auto turn = field(active, "turn_id");
                    const auto key = "desk-" + turn;
                    const auto output = directory_ / (key + ".json");
                    if (!fs::exists(output)) {
                        const bool paused = !field(cursor, "pause_turn").empty();
                        Json job{{"state", paused ? "suppressed" : "codex_completed"}, {"kind", "desktop_final"},
                            {"chat_id", chat}, {"thread_id", thread}, {"turn_id", turn}, {"message_id", key}};
                        if (!paused) job["final_answer"] = answer;
                        save(output, job);
                    }
                }
                active = Json::object();
            } else if (kind == "turn_aborted") {
                active = Json::object();
            }
        }
        if (changed) save(cursor_path, cursor);
        const auto pause_turn = field(cursor, "pause_turn");
        if (pause_turn.empty() || cursor.value("inherited_pause", false)) return;
        const auto key = "pause-" + pause_turn;
        const auto output = directory_ / (key + ".json");
        if (!fs::exists(output)) {
            save(output, {{"state", "codex_completed"}, {"kind", "pause_notice"}, {"chat_id", chat},
                {"thread_id", thread}, {"turn_id", pause_turn}, {"message_id", key},
                {"final_answer", "Codex对话已经接管，停止消息传递；如果需要重启，请发言。"}});
        }
    }
    struct PendingStatus {
        bool queued = false;
        bool uncertain = false;
        bool sending = false;
    };
    enum class RunStatus { working, queued, sending, uncertain, idle };
    static constexpr std::string_view status_labels[]{"工作中", "排队中", "结果回传中", "待确认", "空闲"};
    std::map<std::string, PendingStatus> pending_statuses() const {
        std::map<std::string, PendingStatus> result;
        for (const auto& entry : fs::directory_iterator(directory_)) {
            if (entry.path().extension() != ".json") continue;
            std::ifstream file(entry.path());
            const auto state = Json::parse(file, nullptr, false);
            const auto thread = field(state, "thread_id");
            if (thread.empty()) continue;
            const auto kind = field(state, "kind");
            if (kind == "status" || kind == "help" || kind == "pause_notice" || kind == "wake_notice") continue;
            const auto status = field(state, "state");
            if (status == "received" || status == "queued") result[thread].queued = true;
            if (status == "queue_requested") result[thread].uncertain = true;
            if (status == "codex_completed" || status == "feishu_accepted") result[thread].sending = true;
        }
        return result;
    }
    static RunStatus run_status(const Json& binding, const std::map<std::string, PendingStatus>& pending) {
        const auto active = current_turn(local_path(field(binding, "transcript")));
        const auto& found = pending.find(field(binding, "thread_id"));
        const auto jobs = found == pending.end() ? PendingStatus{} : found->second;
        if (active && !active->empty()) return RunStatus::working;
        if (jobs.queued) return RunStatus::queued;
        if (jobs.uncertain || !active) return RunStatus::uncertain;
        if (jobs.sending) return RunStatus::sending;
        return RunStatus::idle;
    }
    std::string status_text(const Json& binding) const {
        return "Codex 状态：" + std::string(status_labels[static_cast<size_t>(run_status(binding, pending_statuses()))]);
    }
    static Json overview_button(const std::string& title, size_t page, bool expanded) {
        const Json callback{{"type", "callback"}, {"value", {{"overview", true}, {"page", page}, {"expanded", expanded}}}};
        return {{"tag", "button"}, {"text", {{"tag", "plain_text"}, {"content", title}}},
            {"type", "default"}, {"behaviors", Json::array({callback})}};
    }
    Json overview_card(size_t page, bool expanded) const {
        struct Row {
            std::string title;
            RunStatus state;
            bool paused, private_chat, disconnected;
            std::string thread, chat, generation;
        };
        std::vector<Row> rows;
        size_t counts[5]{}, paused_count = 0;
        const auto pending = pending_statuses();
        const auto names = read_object(directory_ / "group-appearance.json").value("groups", Json::object());
        for (const auto& [chat, binding] : config_.at("groups").items()) {
            const auto thread = field(binding, "thread_id");
            auto title = field(names.value(chat, Json::object()), "name");
            if (title.empty()) title = field(binding, "title");
            if (title.empty()) title = "会话 " + thread.substr(0, 8);
            const auto state = run_status(binding, pending);
            const bool paused = !field(desktop_cursor(thread), "pause_turn").empty();
            ++counts[static_cast<size_t>(state)];
            paused_count += paused;
            rows.push_back({limit_group_name(std::move(title)), state, paused, false, false, thread, chat, field(binding, "cursor_route")});
        }
        const auto control = local_path(field(config_, "control_directory"));
        size_t disconnected_count = 0;
        if (!control.empty()) {
            const auto saved = read_object(control / "bindings.json");
            for (const auto& [thread, group] : saved.items()) {
                if (!group.contains("disconnected_at") || group.contains("handoff_target") || group.contains("unbound")) continue;
                const auto title = field(group, "title");
                const auto state = run_status(group, pending);
                ++counts[static_cast<size_t>(state)];
                ++disconnected_count;
                rows.push_back({limit_group_name(title.empty() ? "会话 " + thread.substr(0, 8) : title), state, false, false, true,
                    thread, field(group, "chat_id"), field(group, "cursor_route")});
            }
            const auto binding = read_object(control / "private-binding.json");
            if (!field(binding, "recipient").empty() && field(binding, "recipient") == field(config_, "allowed_sender")) {
                const auto state = run_status(binding, pending);
                ++counts[static_cast<size_t>(state)];
                rows.push_back({limit_group_name(field(binding, "title")), state, false, true, false, {}, {}, {}});
            }
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.state < b.state; });
        constexpr size_t page_size = 12;
        const auto pages = std::max<size_t>(1, (rows.size() + page_size - 1) / page_size);
        page = std::min(page, pages - 1);
        const auto plain = [](const std::string& text) { return Json{{"tag", "plain_text"}, {"content", text}}; };
        const auto div = [&](const std::string& text) { return Json{{"tag", "div"}, {"text", plain(text)}}; };
        const bool interactive = config_.value("enable_card_actions", false);
        auto summary = "已绑定 " + std::to_string(rows.size() - disconnected_count) + " · 工作中 " + std::to_string(counts[0]) +
            " · 飞书暂停 " + std::to_string(paused_count);
        if (disconnected_count) summary += " · 群已解散 " + std::to_string(disconnected_count) + "（在 CoPoster 设置中重连）";
        if (rows.empty()) summary = "当前没有绑定的 Codex 对话。";
        auto elements = Json::array({div(summary)});
        if (interactive) elements.push_back(overview_button("刷新", page, expanded));
        auto details = Json::array();
        constexpr std::string_view indicators[]{"🔵 ", "🟡 ", "🔵 ", "🟡 ", "⚪ "};
        for (auto i = page * page_size; i < std::min(rows.size(), (page + 1) * page_size); ++i) {
            const auto& row = rows[i];
            const auto status = static_cast<size_t>(row.state);
            const auto route = row.disconnected ? "飞书群已解散 · 在 CoPoster 设置中重连" :
                (row.private_chat ? "飞书私聊" : (row.paused ? "飞书已暂停" : "飞书可传送"));
            auto label = div(row.title + "\n" + std::string(indicators[status]) + std::string(status_labels[status]) + " · " + route);
            if (interactive && !row.private_chat && !control.empty()) {
                auto button = overview_button("解除绑定", page, true);
                button["behaviors"][0]["value"]["unbind"] = {{"thread", row.thread}, {"chat", row.chat}, {"generation", row.generation}};
                const auto tail = row.chat.substr(row.chat.size() > 8 ? row.chat.size() - 8 : 0);
                button["confirm"] = {{"title", plain("解除绑定")}, {"text", plain(row.title + "（群尾号 " + tail + "）\nCodex 对话和历史将保留。")}};
                details.push_back({{"tag", "column_set"}, {"columns", Json::array({
                    {{"tag", "column"}, {"width", "weighted"}, {"weight", 1}, {"elements", Json::array({std::move(label)})}},
                    {{"tag", "column"}, {"width", "auto"}, {"elements", Json::array({std::move(button)})}}
                })}});
            } else details.push_back(std::move(label));
        }
        auto panel_title = std::string("对话详情");
        if (pages > 1) {
            panel_title += " · " + std::to_string(page + 1) + "/" + std::to_string(pages);
            if (interactive) {
                if (page > 0) details.push_back(overview_button("上一页", page - 1, true));
                if (page + 1 < pages) details.push_back(overview_button("下一页", page + 1, true));
            } else {
                details.push_back(div("发送「状态 页码」查看其他页。"));
            }
        }
        if (!details.empty()) elements.push_back({{"tag", "collapsible_panel"}, {"expanded", expanded},
            {"header", {{"title", plain(panel_title)}}}, {"elements", details}});
        return {{"schema", "2.0"}, {"config", {{"update_multi", true}}},
            {"header", {{"title", plain("Codex 对话状态")}, {"template", "blue"}}}, {"body", {{"elements", elements}}}};
    }
    std::string command_help(const Json& binding) const {
        std::string text = "CoPoster 命令\n/help、帮助、命令 — 查看此列表";
        if (binding.value("enable_status_command", true)) text += "\n状态 — 查询 Codex 当前状态";
        if (remote_enabled(field(binding, "thread_id"))) {
            text += "\n/steer <内容> — 补充到当前执行轮次\n/stop — 请求停止当前执行轮次"
                    "\n任务控制要求 CoPoster 能连接到持有会话的 App Server。";
            if (config_.value("enable_card_actions", false)) text += "\n收到审批卡片时，可选择批准本次或拒绝。";
        } else {
            text += "\n/steer 和 /stop 需要在设置中为本会话开启任务控制。";
        }
        return text;
    }
    Json feishu(std::vector<std::string> arguments) const {
        const auto response = Json::parse(run(lark(std::move(arguments))));
        if (!response.value("ok", false)) {
            const auto error = response.value("error", Json::object());
            throw ExternalError(error.contains("code") ? error.at("code").dump() : "", field(error, "message"));
        }
        return response.value("data", Json::object());
    }
    static Json status_card(const std::string& title, const std::string& description) {
        const Json plain{{"tag", "plain_text"}, {"content", description}};
        return {{"config", {{"update_multi", true}}},
            {"header", {{"title", {{"tag", "plain_text"}, {"content", title}}}}},
            {"elements", Json::array({{{"tag", "div"}, {"text", plain}}})}};
    }
    std::string send_card(const std::string& chat, const std::string& key, const Json& card) const {
        const auto control = local_path(field(config_, "control_directory"));
        const auto binding = control.empty() || config_.at("groups").contains(chat) ? Json::object() :
            read_object(control / "private-binding.json");
        const auto recipient = field(binding, "chat_id") == chat ? field(binding, "recipient") : "";
        const auto result = feishu({"im", "+messages-send", recipient.empty() ? "--chat-id" : "--user-id",
            recipient.empty() ? chat : recipient, "--msg-type", "interactive",
            "--content", card.dump(), "--idempotency-key", key});
        const auto id = field(result, "message_id");
        if (field(result, "chat_id") != chat || !std::regex_match(id, std::regex("om_[A-Za-z0-9_]+"))) {
            throw std::runtime_error("Feishu card destination did not match the bound group");
        }
        return id;
    }
    void update_card(const std::string& id, const Json& card) const {
        feishu({"api", "PATCH", "/open-apis/im/v1/messages/" + id,
            "--data", Json{{"content", card.dump()}}.dump()});
    }
    bool remote_enabled(const std::string& thread) const {
        const auto control = local_path(field(config_, "control_directory"));
        const auto settings = control.empty() ? Json::object() : read_object(control / "settings.json");
        return settings.value("remote_controls", Json::object()).value(thread, false);
    }
    RemoteCodex& remote() {
        if (!remote_ || remote_->closed()) {
            auto session = std::make_shared<RemoteCodex>(field(config_, "codex_cli"), field(config_, "codex_control_socket"));
            session->initialize();
            remote_ = std::move(session);
        }
        return *remote_;
    }
    struct Approval {
        Json request_id;
        std::string thread;
        std::string turn;
        std::string chat;
        std::string detail;
        std::string message;
        std::string closing_text;
        std::weak_ptr<RemoteCodex> owner;
        std::int64_t next_attempt = 0;
    };
    void collect_approvals(const std::shared_ptr<RemoteCodex>& owner, const std::string& worker_thread = {}) {
        for (const auto& event : owner->events()) {
            const auto method = field(event, "method");
            const auto parameters = event.value("params", Json::object());
            const auto thread = field(parameters, "threadId");
            if (!worker_thread.empty() && thread != worker_thread) continue;
            if (method == "serverRequest/resolved" || method == "turn/completed") {
                for (auto& [_, approval] : approvals_) {
                    if (thread != approval.thread || approval.owner.lock() != owner) continue;
                    if ((method == "serverRequest/resolved" && parameters.value("requestId", Json(nullptr)) == approval.request_id) ||
                        (method == "turn/completed" && field(parameters.value("turn", Json::object()), "id") == approval.turn)) {
                        if (approval.closing_text.empty()) approval.closing_text = "该请求已经结束";
                    }
                }
                continue;
            }
            if (!config_.value("enable_card_actions", false) || (worker_thread.empty() && !remote_enabled(thread)) ||
                !event.contains("id") ||
                (method != "item/commandExecution/requestApproval" && method != "item/fileChange/requestApproval")) continue;
            const auto& groups = config_.at("groups");
            const auto group = std::find_if(groups.begin(), groups.end(), [&](const Json& binding) {
                return field(binding, "thread_id") == thread;
            });
            std::string chat;
            if (group != groups.end()) {
                if (!field(desktop_cursor(thread), "pause_turn").empty()) continue;
                chat = group.key();
            } else if (!worker_thread.empty()) {
                const auto control = local_path(field(config_, "control_directory"));
                if (control.empty()) continue;
                const auto binding = read_object(control / "private-binding.json");
                if (field(binding, "thread_id") != thread || field(binding, "recipient").empty() ||
                    field(binding, "recipient") != field(config_, "allowed_sender")) continue;
                chat = field(binding, "chat_id");
            }
            if (chat.empty()) continue;
            const auto choices = parameters.value("availableDecisions", Json(nullptr));
            if (choices.is_array() &&
                (!std::any_of(choices.begin(), choices.end(), [](const Json& value) { return value == "accept"; }) ||
                 !std::any_of(choices.begin(), choices.end(), [](const Json& value) { return value == "decline"; }))) continue;
            const auto key = "approve-" + std::to_string(epoch_now()) + "-" + std::to_string(approval_random_());
            auto detail = field(parameters, "reason");
            if (const auto command = field(parameters, "command"); !command.empty()) detail += "\n" + command;
            if (const auto cwd = field(parameters, "cwd"); !cwd.empty()) detail += "\n工作目录 " + cwd;
            if (const auto root = field(parameters, "grantRoot"); !root.empty()) detail += "\n请求写入目录 " + root;
            const auto network = parameters.value("networkApprovalContext", Json(nullptr));
            if (const auto host = field(network, "host"); !host.empty()) detail += "\n网络主机 " + host;
            if (detail.empty()) detail = method == "item/fileChange/requestApproval" ? "Codex 请求批准文件修改" : "Codex 请求批准命令";
            const auto turn = field(parameters, "turnId");
            approvals_.emplace(key, Approval{event.at("id"), thread, turn, chat, std::move(detail), {}, {}, owner});
        }
    }
    void process_remote_events() {
        std::lock_guard lock(mutex_);
        if (remote_) collect_approvals(remote_);
        for (const auto& [thread, worker] : queue_workers_) collect_approvals(worker.connection, thread);
        for (auto& [_, approval] : approvals_) {
            const auto owner = approval.owner.lock();
            if ((!owner || owner->closed()) && approval.closing_text.empty()) {
                approval.closing_text = "Codex 控制连接已关闭";
            }
        }
        for (auto entry = approvals_.begin(); entry != approvals_.end();) {
            auto& [key, approval] = *entry;
            if (approval.next_attempt > epoch_now()) { ++entry; continue; }
            try {
                if (!approval.closing_text.empty()) {
                    if (!approval.message.empty()) update_card(approval.message, status_card("Codex 审批", approval.closing_text));
                    entry = approvals_.erase(entry);
                    continue;
                }
                if (approval.message.empty() && field(desktop_cursor(approval.thread), "pause_turn").empty()) {
                    auto card = status_card("Codex 审批", approval.detail);
                    Json actions = Json::array();
                    for (const auto& [decision, title] : std::map<std::string, std::string>{{"accept", "批准本次"}, {"decline", "拒绝"}}) {
                        actions.push_back({{"tag", "button"}, {"text", {{"tag", "plain_text"}, {"content", title}}},
                            {"type", decision == "accept" ? "primary" : "danger"},
                            {"value", {{"approval", key}, {"decision", decision}}}});
                    }
                    card["elements"].push_back({{"tag", "action"}, {"actions", actions}});
                    approval.message = send_card(approval.chat, key, card);
                }
            } catch (const std::exception& error) {
                approval.next_attempt = epoch_now() + 30;
                std::cerr << "Approval card: " << error.what() << '\n';
            }
            ++entry;
        }
    }
    static bool overview_expired(const Json& card) {
        constexpr std::int64_t lifetime = 14 * 24 * 60 * 60;
        return epoch_now() - card.value("created_at", std::int64_t{0}) >= lifetime;
    }
    void accept_card(const Json& event) {
        if (field(event, "operator_id") != field(config_, "allowed_sender") || field(event, "action_tag") != "button") return;
        const auto action = Json::parse(field(event, "action_value"), nullptr, false);
        if (action.is_object() && action.value("overview", false)) {
            std::lock_guard lock(mutex_);
            const auto control = local_path(field(config_, "control_directory"));
            if (control.empty()) return;
            const auto card_file = control / "private-overview.json";
            auto card = read_object(card_file);
            if (field(card, "recipient") != field(event, "operator_id") ||
                field(card, "chat_id") != field(event, "chat_id") ||
                field(card, "message_id") != field(event, "message_id")) return;
            if (action.contains("unbind") && action.at("unbind").is_object()) unbind_group(control, action.at("unbind"));
            const auto source = field(card, "message_id");
            const auto page = action.value("page", size_t{0});
            const auto expanded = action.value("expanded", false);
            if (!std::regex_match(source, std::regex("om_[A-Za-z0-9_]+"))) return;
            if (!overview_expired(card)) {
                try {
                    update_card(source, overview_card(page, expanded));
                    card["last_updated"] = epoch_now();
                    save(card_file, card);
                    return;
                } catch (const ExternalError& error) {
                    if (error.code != "230031") throw;
                }
            }
            const auto job_path = directory_ / ("overview-refresh-" + source + ".json");
            const auto job = read_object(job_path);
            if (job.empty() || job.value("attempts", 0) >= 8) {
                save(job_path, {{"state", "codex_completed"}, {"kind", "dm_status"}, {"refresh_expired", true},
                    {"message_id", source}, {"chat_id", card.at("chat_id")}, {"recipient", card.at("recipient")},
                    {"page", page}, {"expanded", expanded}});
            }
            return;
        }
        const auto key = field(action, "approval");
        const auto decision = field(action, "decision");
        if (decision != "accept" && decision != "decline") return;
        std::lock_guard lock(mutex_);
        const auto entry = approvals_.find(key);
        if (entry == approvals_.end()) return;
        auto& approval = entry->second;
        const auto owner = approval.owner.lock();
        if (!owner || owner->closed() || (owner == remote_ && !remote_enabled(approval.thread))) return;
        if (approval.message.empty() || approval.message != field(event, "message_id") ||
            approval.chat != field(event, "chat_id") || !approval.closing_text.empty()) return;
        const auto& groups = config_.at("groups");
        if (groups.contains(approval.chat)) {
            const auto& binding = groups.at(approval.chat);
            if (field(binding, "thread_id") != approval.thread) return;
            capture_desktop_group(approval.chat, binding);
            if (!field(desktop_cursor(approval.thread), "pause_turn").empty()) return;
        } else {
            const auto control = local_path(field(config_, "control_directory"));
            if (control.empty()) return;
            const auto binding = read_object(control / "private-binding.json");
            if (field(binding, "chat_id") != approval.chat || field(binding, "thread_id") != approval.thread ||
                field(binding, "recipient") != field(event, "operator_id")) return;
        }
        owner->respond(approval.request_id, decision);
        approval.closing_text = decision == "accept" ? "已提交本次批准" : "已提交拒绝";
        approval.next_attempt = 0;
    }
    std::string remote_command(const Json& binding, const std::string& id, const std::string& content) {
        const auto thread = field(binding, "thread_id");
        if (!remote_enabled(thread)) return "请先在 CoPoster 设置中启用该会话的飞书任务控制。";
        const auto active = current_turn(local_path(field(binding, "transcript")));
        if (!active || active->empty()) return "当前没有可控制的执行轮次";
        auto& codex = remote();
        codex.attach(thread);
        if (content == "/stop") {
            codex.call("turn/interrupt", {{"threadId", thread}, {"turnId", *active}});
            return "已提交停止请求";
        }
        const auto result = codex.call("turn/steer", {{"threadId", thread}, {"expectedTurnId", *active},
            {"input", Json::array({text_input(content.substr(7))})}, {"clientUserMessageId", "coposter-" + id}});
        if (field(result, "turnId") != *active) throw std::runtime_error("Codex 续跑轮次未获确认");
        return "已补充到当前任务";
    }
    void update_progress(const fs::path& journal, Json& state, const std::string& progress) {
        if (field(state, "progress_label") == progress ||
            state.value("progress_retry_at", std::int64_t{0}) > epoch_now()) return;
        const auto thread = field(state, "thread_id");
        if (!field(desktop_cursor(thread), "pause_turn").empty()) return;
        const auto id = field(state, "progress_id");
        if (id.empty()) {
            const auto control = local_path(field(config_, "control_directory"));
            const auto preferences = control.empty() ? Json::object() : read_object(control / "settings.json");
            if (!preferences.value("progress_cards", Json::object()).value(thread, false)) return;
        }
        try {
            const auto card = status_card("CoPoster 任务状态", progress);
            if (id.empty()) {
                state["progress_id"] = send_card(field(state, "chat_id"), "progress-" + field(state, "message_id"), card);
            } else {
                update_card(id, card);
            }
            state["progress_label"] = progress;
            state.erase("progress_retry_at");
        } catch (const std::exception& error) {
            state["progress_retry_at"] = epoch_now() + 30;
            std::cerr << "Progress card: " << error.what() << '\n';
        }
        save(journal, state);
    }
    std::string avatar_key(const std::string& file, Json& state) {
        if (file.empty()) return "";
        std::error_code error;
        const auto modified = fs::last_write_time(local_path(file), error);
        if (error) return "";
        const auto signature = file + ":" + std::to_string(modified.time_since_epoch().count());
        auto& uploaded = state["uploaded_avatars"][signature];
        if (uploaded.is_string()) return uploaded.get<std::string>();
        try {
            const auto response = feishu({"im", "images", "create", "--data", R"({"image_type":"avatar"})",
                "--file", process_path(local_path(file), field(config_, "lark_cli"))});
            uploaded = response.at("image_key");
            save(directory_ / "group-appearance.json", state);
            return uploaded.get<std::string>();
        } catch (const std::exception& error) {
            std::cerr << "Avatar upload: " << error.what() << '\n';
            return "";
        }
    }
    std::vector<std::string> lark(std::vector<std::string> args) const {
        args.insert(args.begin(), config_.at("lark_cli").get<std::string>());
        args.insert(args.end(), {"--profile", config_.at("profile").get<std::string>(), "--as", "bot"});
        return args;
    }
    struct Resource {
        std::string key;
        std::string type;
        std::string name;
    };
    static void add_resource(std::vector<Resource>& resources, const Json& item) {
        const auto image = field(item, "image_key");
        const auto file = field(item, "file_key");
        if (!image.empty()) resources.push_back({image, "image", ""});
        else if (!file.empty()) resources.push_back({file, "file", field(item, "file_name")});
    }
    Json prepare_input(const Json& state) const {
        auto input = Json::array();
        const auto type = field(state, "message_type");
        const auto content = field(state, "content");
        if ((type == "text" || type == "post") && !content.empty()) input.push_back(text_input(content));
        if (type == "text") return input;

        const auto id = field(state, "message_id");
        const auto response = feishu({"api", "GET", "/open-apis/im/v1/messages/" + id});
        const auto& item = response.at("items").at(0);
        if (field(item, "message_id") != id || field(item, "chat_id") != field(state, "chat_id") ||
            field(item, "msg_type") != type) throw std::runtime_error("Feishu attachment route mismatch");
        const auto body = Json::parse(item.at("body").at("content").get<std::string>());
        if (!body.is_object()) throw std::runtime_error("Invalid Feishu attachment content");
        std::vector<Resource> resources;
        if (type == "post") {
            const Json* post = &body;
            if (!body.contains("content")) {
                for (const auto& locale : body) {
                    if (locale.is_object() && locale.contains("content")) {
                        post = &locale;
                        break;
                    }
                }
            }
            for (const auto& line : post->value("content", Json::array())) {
                for (const auto& element : line) {
                    if (element.is_object()) add_resource(resources, element);
                }
            }
        } else {
            add_resource(resources, body);
        }

        if (resources.size() > 8) throw std::runtime_error("A message can contain at most eight attachments");
        const auto staging = directory_ / "attachments" / id;
        for (size_t index = 0; index < resources.size(); ++index) {
            const auto& resource = resources[index];
            const auto key_pattern = resource.type == "image" ? "img_[A-Za-z0-9_-]+" : "file_[A-Za-z0-9_-]+";
            if (!std::regex_match(resource.key, std::regex(key_pattern))) {
                throw std::runtime_error("Invalid Feishu attachment key");
            }
            fs::create_directories(staging);
            const auto lark_cli = field(config_, "lark_cli");
            const auto extension = path_text(local_path(resource.name).extension());
            const auto suffix = resource.type == "image" ? ".png" :
                (std::regex_match(extension, std::regex("\\.[A-Za-z0-9]{1,10}")) ? extension : ".bin");
            const auto name = std::to_string(index + 1) + suffix;
            const auto target = staging / name;
            if (!fs::is_regular_file(target)) {
                const auto draft = staging / ("download-" + name);
                std::error_code ignored;
                fs::remove(draft, ignored);
                feishu({"im", "+messages-resources-download", "--message-id", id, "--file-key", resource.key,
                    "--type", resource.type, "--output", process_path(draft, lark_cli)});
                if (!fs::is_regular_file(draft) || fs::file_size(draft) == 0 ||
                    fs::file_size(draft) > 25 * 1024 * 1024) {
                    fs::remove(draft, ignored);
                    throw std::runtime_error("Attachment is empty or exceeds 25 MiB");
                }
                fs::rename(draft, target);
            }
            const auto path = process_path(target, field(config_, "codex_cli"));
            if (resource.type == "image") input.push_back({{"type", "localImage"}, {"path", path}});
            else input.push_back(text_input("飞书附件。仅在任务需要时读取此文件。\n" + path));
        }
        if (input.empty()) throw std::runtime_error("Feishu message did not contain a readable attachment");
        return input;
    }
    void accept(const Json& message) {
        const auto sender = field(message, "sender_id");
        if (sender.empty() || field(message, "sender_type") != "user" || sender != field(config_, "allowed_sender")) return;
        const auto chat_type = field(message, "chat_type");
        if (chat_type != "group" && chat_type != "p2p") return;
        std::lock_guard lock(mutex_);
        const auto chat = field(message, "chat_id");
        const auto id = field(message, "message_id");
        if (!std::regex_match(id, std::regex("om_[A-Za-z0-9_]+"))) return;
        const auto path = directory_ / (id + ".json");
        if (fs::exists(path)) return;
        const auto content = field(message, "content");
        const auto type = field(message, "message_type");
        const bool text_message = type == "text" || type == "post";
        if (chat_type == "p2p") {
            if (!std::regex_match(chat, std::regex("oc_[A-Za-z0-9_]+"))) return;
            static const std::regex overview_command("状态( [1-9][0-9]{0,5})?");
            if (text_message && std::regex_match(content, overview_command)) {
                const auto separator = content.find(' ');
                const auto page = separator == std::string::npos ? 0 : std::stoul(content.substr(separator + 1)) - 1;
                save(path, {{"state", "codex_completed"}, {"kind", "dm_status"}, {"chat_id", chat},
                    {"message_id", id}, {"recipient", sender}, {"page", page}, {"expanded", separator != std::string::npos}});
            } else {
                accept_private(message, path);
            }
            return;
        }
        const auto& groups = config_.at("groups");
        if (!groups.contains(chat)) return;
        const auto& binding = groups.at(chat);
        const auto thread = field(binding, "thread_id");
        if (routing_held(thread)) return;
        capture_desktop_group(chat, binding);
        auto cursor = desktop_cursor(thread);
        // The cursor is written first. Repair a missing receipt if the service stopped between writes.
        const auto last_wake = field(cursor, "last_wake");
        if (!last_wake.empty()) record_wake(chat, thread, last_wake);
        if (last_wake == id) return;
        const bool paused = !field(cursor, "pause_turn").empty();
        const bool status = text_message && content == "状态" && binding.value("enable_status_command", true);
        const bool help = text_message && (content == "/help" || content == "帮助" || content == "命令");
        if (status || help) {
            auto answer = status ? status_text(binding) : command_help(binding);
            if (paused) {
                answer += "\n飞书传送：已暂停";
                if (help) answer += "。第一条普通消息只恢复传送。";
            }
            save(path, {{"state", "codex_completed"}, {"chat_id", chat}, {"thread_id", thread},
                {"message_id", id}, {"kind", status ? "status" : "help"}, {"final_answer", answer}});
            return;
        }
        if (paused) {
            deliver_group(chat);
            if (!groups.contains(chat)) return;
            cursor.erase("pause_turn");
            cursor.erase("inherited_pause");
            cursor["last_wake"] = id;
            cursor["wake_notice"] = id;
            save(desktop_cursor_path(thread), cursor);
            record_wake(chat, thread, id, true);
            return;
        }
        if (text_message && content.size() <= 12000 && (content == "/stop" || content.starts_with("/steer "))) {
            save(path, {{"state", "control_requested"}, {"chat_id", chat}, {"thread_id", thread},
                {"message_id", id}, {"kind", "remote_control"}});
            std::string answer;
            try {
                answer = remote_command(binding, id, content);
            } catch (const std::exception& error) {
                const std::string_view detail = error.what();
                answer = detail.find("already has an active writer") != std::string_view::npos
                    ? "Codex 桌面正在持有此会话，飞书未执行这条命令。请在桌面处理当前任务。"
                    : "任务控制未获确认。可在 Codex 桌面查看当前任务。";
                std::cerr << "Remote control: " << error.what() << '\n';
            }
            save(path, {{"state", "codex_completed"}, {"chat_id", chat}, {"thread_id", thread},
                {"message_id", id}, {"kind", "remote_control"}, {"final_answer", answer}});
            return;
        }
        const auto probe = binding.value("probe_text", "");
        if (!probe.empty() && (content != probe || !field(message, "reply_to").empty() ||
            !field(message, "root_id").empty() || (message.contains("mentions") && !message["mentions"].empty()))) return;
        queue_message(message, path, thread, false);
    }
    void accept_private(const Json& message, const fs::path& path) {
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty()) return;
        const auto chat = field(message, "chat_id");
        const auto sender = field(message, "sender_id");
        const auto content = field(message, "content");
        const auto id = field(message, "message_id");
        const auto binding_file = control / "private-binding.json";
        auto binding = read_object(binding_file);
        if (content.starts_with("绑定私聊 ")) {
            if (field(message, "message_type") != "text" && field(message, "message_type") != "post") return;
            if (!binding.empty()) {
                if (field(binding, "pair_message_id") != id || field(binding, "chat_id") != chat ||
                    field(binding, "recipient") != sender) return;
            } else {
                binding = read_object(control / "private-setup.json");
                const auto code = field(binding, "code");
                const auto thread = field(binding, "thread_id");
                if (code.empty() || thread.empty() || content != "绑定私聊 " + code ||
                    binding.value("expires_at", std::int64_t{0}) <= epoch_now()) return;
                const auto& groups = config_.at("groups");
                if (!fs::is_regular_file(local_path(field(binding, "transcript"))) ||
                    std::any_of(groups.begin(), groups.end(), [&](const auto& group) {
                        return field(group, "thread_id") == thread;
                    })) return;
                binding.erase("code");
                binding.erase("expires_at");
                binding["chat_id"] = chat;
                binding["recipient"] = sender;
                binding["pair_message_id"] = id;
                binding["auto_start_queued"] = true;
                save(binding_file, binding);
            }
            save(path, {{"state", "codex_completed"}, {"kind", "dm_binding_notice"}, {"route", "private"},
                {"chat_id", chat}, {"thread_id", binding.at("thread_id")}, {"message_id", id},
                {"final_answer", "私聊已绑定到 Codex 对话「" + field(binding, "title") + "」。请发送一条普通消息验证收发。"}});
            const auto overview = directory_ / ("overview-" + id + ".json");
            if (!fs::exists(overview)) {
                save(overview, {{"state", "codex_completed"}, {"kind", "dm_status"},
                    {"chat_id", chat}, {"message_id", id}, {"recipient", sender}});
            }
            return;
        }
        if (field(binding, "chat_id") != chat || field(binding, "recipient") != sender) return;
        queue_message(message, path, field(binding, "thread_id"), true);
    }
    void queue_message(const Json& message, const fs::path& path, const std::string& thread, bool private_chat) {
        const auto content = field(message, "content");
        const auto type = field(message, "message_type");
        if (type != "text" && type != "post" && type != "image" && type != "file") return;
        if ((type == "text" && content.empty()) || content.size() > 12000) return;
        const auto id = field(message, "message_id");
        const auto client_id = "coposter-" + id;
        const bool ordinary = !private_chat && field(message, "reply_to").empty() && field(message, "root_id").empty() &&
            (!message.contains("mentions") || message["mentions"].empty());
        save(path, {{"state", "received"}, {"chat_id", field(message, "chat_id")}, {"thread_id", thread},
            {"route", private_chat ? "private" : "group"},
            {"message_id", id}, {"client_message_id", client_id}, {"source", "feishu_bot_event"},
            {"message_type", type}, {"content", content}, {"received_at", epoch_now()}, {"ordinary_group_message", ordinary},
            {"arrival", std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()}});
    }
    void record_wake(const std::string& chat, const std::string& thread, const std::string& id, bool notify = false) {
        const auto path = directory_ / (id + ".json");
        if (!fs::exists(path)) {
            save(path, {{"state", "resume_consumed"}, {"chat_id", chat}, {"thread_id", thread}, {"message_id", id}});
        }
        if (!notify) return;
        const auto key = "wake-" + id;
        const auto notice = directory_ / (key + ".json");
        if (!fs::exists(notice)) {
            save(notice, {{"state", "codex_completed"}, {"kind", "wake_notice"}, {"chat_id", chat},
                {"thread_id", thread}, {"message_id", key}, {"wake_message_id", id},
                {"final_answer", "此 Codex 对话已恢复飞书消息传送。请发送下一条消息以继续沟通。"}});
        }
    }
    void deliver_pending() {
        std::lock_guard lock(mutex_);
        deliver_group();
        release_queue_workers();
    }
    static Json queue_head(RemoteCodex& worker, const std::string& thread) {
        const auto response = worker.call("thread/queue/list", {{"threadId", thread}, {"limit", 1}});
        const auto& items = response.at("data");
        return items.empty() ? Json::object() : items.at(0);
    }
    static std::string worker_status(RemoteCodex& worker, const std::string& thread) {
        const auto response = worker.call("thread/read", {{"threadId", thread}, {"includeTurns", false}});
        const auto& row = response.at("thread");
        if (field(row, "id") != thread) throw std::runtime_error("Codex returned a different queue worker thread");
        return field(row.at("status"), "type");
    }
    struct QueueWorker {
        std::shared_ptr<RemoteCodex> connection;
        std::int64_t check_at;
    };
    void wake_queued(const fs::path& path, Json& state, const Json& binding) {
        const auto thread = field(binding, "thread_id");
        const auto id = field(state, "queue_id");
        const auto client = field(state, "client_message_id");
        if (id.empty() || client.empty() || remote_enabled(thread) ||
            !binding.value("auto_start_queued", config_.value("auto_start_queued", false)) ||
            (field(binding, "recipient").empty() && !field(desktop_cursor(thread), "pause_turn").empty())) return;
        const auto now = epoch_now();
        if (!state.contains("wake_at")) {
            state["wake_at"] = now + 20;
            save(path, state);
            return;
        }
        if (state.at("wake_at").get<std::int64_t>() > now) return;
        state["wake_at"] = now + 30;
        save(path, state);
        const auto active = current_turn(local_path(field(binding, "transcript")));
        if (!active || !active->empty()) return;

        try {
            auto found = queue_workers_.find(thread);
            std::shared_ptr<RemoteCodex> candidate;
            if (found == queue_workers_.end()) {
                candidate = std::make_shared<RemoteCodex>(field(config_, "codex_cli"), field(config_, "codex_control_socket"));
                candidate->initialize();
            }
            auto& worker = candidate ? *candidate : *found->second.connection;
            const auto is_head = [&] {
                const auto head = queue_head(worker, thread);
                return field(head, "id") == id && field(head, "clientUserMessageId") == client;
            };
            if (!is_head()) return;
            if (candidate) {
                // A different live Desktop writer rejects resume. Keep the existing queue item in place.
                // Retain this client before resume in case the reply is lost after Codex starts work.
                found = queue_workers_.emplace(thread, QueueWorker{std::move(candidate), now + 15}).first;
                worker.attach(thread);
                std::cout << "QUEUE_WAKE_RESUMED " << thread << ' ' << id << std::endl;
            }
            if (worker_status(worker, thread) == "idle" && is_head()) {
                const auto result = worker.call("thread/queue/start", {{"threadId", thread}, {"queuedSubmissionId", id}});
                std::cout << "QUEUE_WAKE_STARTED " << thread << ' ' << field(result.at("turn"), "id") << std::endl;
            }
        } catch (const std::exception& error) {
            std::cerr << "Queue wake " << thread << ": " << error.what() << '\n';
        }
    }
    void release_queue_workers() {
        const auto now = epoch_now();
        for (auto it = queue_workers_.begin(); it != queue_workers_.end();) {
            auto& [thread, worker] = *it;
            if (worker.connection->closed()) {
                it = queue_workers_.erase(it);
                continue;
            }
            if (worker.check_at > now) { ++it; continue; }
            worker.check_at = now + 10;
            try {
                const auto status = worker_status(*worker.connection, thread);
                if (status == "notLoaded" || (status == "idle" && queue_head(*worker.connection, thread).empty())) {
                    it = queue_workers_.erase(it);
                    continue;
                }
            } catch (const std::exception& error) {
                std::cerr << "Queue worker check " << thread << ": " << error.what() << '\n';
            }
            ++it;
        }
    }
    void deliver_group(const std::string& only_chat = {}) {
        std::vector<fs::directory_entry> entries;
        for (const auto& entry : fs::directory_iterator(directory_)) {
            if (entry.path().extension() == ".json") entries.push_back(entry);
        }
        // Message IDs are opaque. Process new submissions in persisted arrival order.
        const auto arrival = [](const fs::directory_entry& entry) {
            const auto row = read_object(entry.path());
            return row.value("arrival", std::int64_t{0});
        };
        std::vector<std::pair<std::int64_t, fs::path>> jobs;
        for (const auto& entry : entries) {
            try {
                jobs.emplace_back(arrival(entry), entry.path());
            } catch (const std::exception& error) {
                std::cerr << "Delivery journal: " << error.what() << '\n';
            }
        }
        std::sort(jobs.begin(), jobs.end());
        for (const auto& [_, path] : jobs) {
            try {
                deliver(path, only_chat);
            } catch (const std::exception& error) {
                std::cerr << "Delivery: " << error.what() << '\n';
                try {
                    auto state = read_object(path);
                    const auto chat = field(state, "chat_id");
                    const auto rejected = dynamic_cast<const ExternalError*>(&error);
                    if (rejected && config_.at("groups").contains(chat)) {
                        if (rejected->code == dissolved_chat_code && detach_dissolved(chat, {{"chat_status", "dissolved"}})) continue;
                        if (rejected->code == outside_chat_code && detach_dissolved(chat, group_info(chat))) continue;
                    }
                    const auto status = field(state, "state");
                    if (status != "received" && status != "queue_requested" && status != "codex_completed" &&
                        status != "feishu_accepted") continue;
                    const auto now = epoch_now();
                    const int attempts = state.value("attempts", 0) + 1;
                    state["attempts"] = attempts;
                    if (!state.contains("first_failure_at")) state["first_failure_at"] = now;
                    state["last_failure_stage"] = status;
                    state["retry_at"] = now + std::min(300, 2 << std::min(attempts, 8));
                    save(path, state);
                } catch (const std::exception& journal_error) {
                    std::cerr << "Retry journal: " << journal_error.what() << '\n';
                }
            }
        }
    }
    void deliver_overview(const fs::path& path, Json& state) {
        const auto chat = field(state, "chat_id");
        const auto source = field(state, "message_id");
        if (field(state, "recipient") != field(config_, "allowed_sender") ||
            !std::regex_match(chat, std::regex("oc_[A-Za-z0-9_]+")) ||
            !std::regex_match(source, std::regex("om_[A-Za-z0-9_]+"))) {
            throw std::runtime_error("Invalid private status route");
        }
        const auto control = local_path(field(config_, "control_directory"));
        if (control.empty()) throw std::runtime_error("Private overview requires a control directory");
        const auto card_file = control / "private-overview.json";
        auto overview = read_object(card_file);
        const bool same_route = field(overview, "chat_id") == chat &&
            field(overview, "recipient") == field(state, "recipient");
        const auto card = overview_card(state.value("page", size_t{0}), state.value("expanded", false));
        const bool refresh_expired = state.value("refresh_expired", false);
        const auto previous_id = field(overview, "message_id");
        const std::regex message_id("om_[A-Za-z0-9_]+");
        const auto now = epoch_now();
        const bool existing = same_route && std::regex_match(previous_id, message_id);
        // A queued refresh is tied to the old card. A newer card can satisfy it without posting another one.
        if (refresh_expired && !existing) throw std::runtime_error("Private status card route changed");
        bool replace = refresh_expired ? previous_id == source : !existing || overview_expired(overview);
        if (!replace && !refresh_expired && field(overview, "source") != source) {
            try {
                update_card(previous_id, card);
            } catch (const ExternalError& error) {
                if (error.code != "230031") throw;
                replace = true;
            }
        }
        if (replace) {
            const auto sent = feishu({"im", refresh_expired ? "+messages-send" : "+messages-reply",
                refresh_expired ? "--user-id" : "--message-id", refresh_expired ? field(state, "recipient") : source, "--msg-type", "interactive",
                "--content", card.dump(), "--idempotency-key", source + "-overview"});
            const auto result_id = field(sent, "message_id");
            if (field(sent, "chat_id") != chat || !std::regex_match(result_id, message_id)) {
                throw std::runtime_error("Feishu status card did not match the private chat");
            }
            const auto data = feishu({"api", "GET", "/open-apis/im/v1/messages/" + result_id});
            const auto& item = data.at("items").at(0);
            if (field(item, "chat_id") != chat || field(item, "msg_type") != "interactive") {
                throw std::runtime_error("Feishu did not confirm the status card in the private chat");
            }
            const auto old_pin = existing && overview.value("pinned", false) ? previous_id :
                (same_route ? field(overview, "old_pin") : "");
            overview = {{"chat_id", chat}, {"recipient", state.at("recipient")}, {"message_id", result_id},
                {"created_at", now}, {"pinned", false}, {"old_pin", old_pin}};
        }
        if (!refresh_expired || replace) {
            overview["source"] = source;
            overview["last_updated"] = now;
            save(card_file, overview);
        }
        if (!overview.value("pinned", false)) {
            feishu({"api", "POST", "/open-apis/im/v1/pins",
                "--data", Json{{"message_id", overview.at("message_id")}}.dump()});
            overview["pinned"] = true;
            save(card_file, overview);
        }
        const auto old_pin = field(overview, "old_pin");
        if (old_pin != field(overview, "message_id") && std::regex_match(old_pin, message_id)) {
            feishu({"api", "DELETE", "/open-apis/im/v1/pins/" + old_pin});
            overview.erase("old_pin");
            save(card_file, overview);
        }
        state["state"] = "verified";
        state.erase("cards");
        state.erase("retry_at");
        state.erase("attempts");
        save(path, state);
        std::cout << "VERIFIED DM status overview, pinned=" << overview.value("pinned", false) << std::endl;
    }
    void deliver(const fs::path& path, const std::string& only_chat) {
        auto state = read_object(path);
        auto status = field(state, "state");
        if (routing_held(field(state, "thread_id"))) return;
        const auto control = local_path(field(config_, "control_directory"));
        if (!only_chat.empty() && field(state, "chat_id") != only_chat) return;
        if (status == "verified" && state.contains("progress_retry_at")) {
            update_progress(path, state, "已完成，结果已回传");
            return;
        }
        const bool retryable = status == "received" || status == "codex_completed" || status == "feishu_accepted";
        if (retryable && !control.empty()) {
            const auto retry = control / "retries" / path.filename();
            if (fs::exists(retry)) {
                state.erase("retry_at");
                state.erase("attempts");
                save(path, state);
                fs::remove(retry);
            }
        }
        if (retryable && only_chat.empty() && (state.value("attempts", 0) >= 8 ||
            state.value("retry_at", std::int64_t{0}) > epoch_now())) return;
        if (field(state, "kind") == "dm_status") {
            if (status == "codex_completed" || status == "feishu_accepted") deliver_overview(path, state);
            return;
        }
        if (status != "received" && status != "queued" && status != "queue_requested" &&
            status != "codex_completed" && status != "feishu_accepted") return;
        const auto chat = field(state, "chat_id");
        const bool private_chat = field(state, "route") == "private";
        const auto& groups = config_.at("groups");
        Json private_binding;
        if (private_chat) {
            if (control.empty()) return;
            private_binding = read_object(control / "private-binding.json");
            if (field(private_binding, "chat_id") != chat || field(private_binding, "recipient").empty() ||
                field(private_binding, "recipient") != field(config_, "allowed_sender")) return;
        } else if (!groups.contains(chat)) {
            return;
        }
        const auto& binding = private_chat ? private_binding : groups.at(chat);
        if (field(binding, "thread_id") != field(state, "thread_id")) throw std::runtime_error("Persisted route mismatch");
        if (status == "received") {
            const auto thread = field(binding, "thread_id");
            if (!private_chat && !field(desktop_cursor(thread), "pause_turn").empty()) {
                state["state"] = "suppressed";
                state.erase("content");
                save(path, state);
                return;
            }
            auto input = prepare_input(state);
            RemoteCodex* active_codex = nullptr;
            if (remote_enabled(thread)) {
                try {
                    auto& session = remote();
                    session.attach(thread);
                    active_codex = &session;
                } catch (const std::exception& error) {
                    std::cerr << "Remote attachment: " << error.what() << '\n';
                }
            }
            std::optional<Codex> codex;
            if (!active_codex) codex.emplace(field(config_, "codex_cli"));
            state["state"] = "queue_requested";
            state.erase("content");
            state.erase("retry_at");
            state.erase("attempts");
            save(path, state);
            const auto client = field(state, "client_message_id");
            if (active_codex) {
                const auto result = active_codex->call("thread/queue/add", {{"threadId", thread},
                    {"clientUserMessageId", client}, {"input", input}});
                const auto& submission = result.at("queuedSubmission");
                if (field(submission, "clientUserMessageId") != client || field(submission, "id").empty()) {
                    throw std::runtime_error("Codex did not acknowledge the client message ID");
                }
                state["queue_id"] = submission.at("id");
            } else {
                state["queue_id"] = codex->queue(thread, client, input);
            }
            state["state"] = status = "queued";
            save(path, state);
            std::cout << "QUEUED " << field(state, "message_id") << " " << thread << std::endl;
        }
        if (status != "queued" && status != "queue_requested" && status != "codex_completed" && status != "feishu_accepted") return;
        if (status == "queued" || status == "queue_requested") {
            const auto client_id = field(state, "client_message_id");
            const auto legacy_prompt = field(state, "prompt");
            if (client_id.empty() && legacy_prompt.empty()) return;
            bool running = false;
            auto [turn, answer] = completed_turn(local_path(field(binding, "transcript")),
                client_id, legacy_prompt, &running);
            if (turn.empty()) {
                if (status == "queue_requested" && !client_id.empty() &&
                    (running || state.value("reconcile_at", std::int64_t{0}) <= epoch_now())) {
                    try {
                        const auto native_id = running ? "" : Codex(field(config_, "codex_cli")).queued_id(
                            field(state, "thread_id"), client_id);
                        if (running || !native_id.empty()) {
                            state["state"] = "queued";
                            if (!native_id.empty()) state["queue_id"] = native_id;
                            state.erase("attempts");
                            state.erase("retry_at");
                        }
                    } catch (const std::exception& error) {
                        std::cerr << "Codex queue read-back: " << error.what() << '\n';
                    }
                    state["reconcile_at"] = epoch_now() + 60;
                    save(path, state);
                }
                const bool needs_approval = std::any_of(approvals_.begin(), approvals_.end(), [&](const auto& entry) {
                    return entry.second.thread == field(state, "thread_id") && entry.second.closing_text.empty();
                });
                if (!running && only_chat.empty() && field(state, "state") == "queued") {
                    wake_queued(path, state, binding);
                }
                update_progress(path, state, running ? (needs_approval ? "等待审批" : "执行中") : "排队中");
                return;
            }
            if (answer.empty()) {
                update_progress(path, state, "任务已结束，暂无最终答复");
                state.update(Json{{"state", "finished_without_answer"}, {"turn_id", turn}});
                save(path, state);
                return;
            }
            state.update(Json{{"state", "codex_completed"}, {"turn_id", turn}, {"final_answer", answer}});
            state.erase("retry_at");
            state.erase("attempts");
            save(path, state);
        }
        if (field(state, "state") == "codex_completed") {
            const auto cursor = desktop_cursor(field(binding, "thread_id"));
            const auto paused_for = field(cursor, "pause_turn");
            const auto kind = field(state, "kind");
            bool suppressed = kind == "pause_notice" ? paused_for != field(state, "turn_id")
                : kind != "status" && kind != "help" && !paused_for.empty();
            if (kind == "wake_notice" && field(cursor, "last_wake") != field(state, "wake_message_id")) suppressed = true;
            if (!private_chat && suppressed) {
                state["state"] = "suppressed";
                state.erase("final_answer");
                save(path, state);
                return;
            }
            const auto content = Json{{"text", state.at("final_answer")}}.dump();
            const auto result = feishu({"im", "+messages-send",
                private_chat ? "--user-id" : "--chat-id", private_chat ? field(binding, "recipient") : chat,
                "--msg-type", "text", "--content", content, "--idempotency-key", state.at("message_id").get<std::string>()});
            if (field(result, "chat_id") != chat) {
                throw std::runtime_error("Feishu send destination did not match the bound group");
            }
            state.update(Json{{"state", "feishu_accepted"}, {"result_id", result.at("message_id")}});
            state.erase("retry_at");
            state.erase("attempts");
            save(path, state);
        }
        const auto result = feishu({"api", "GET", "/open-apis/im/v1/messages/" + field(state, "result_id")});
        const auto& item = result.at("items").at(0);
        const auto body = Json::parse(item.at("body").at("content").get<std::string>());
        if (field(item, "chat_id") != chat || body.at("text") != state.at("final_answer")) {
            throw std::runtime_error("Feishu read-back did not match the expected group and output");
        }
        if (private_chat && !field(state, "turn_id").empty() && !fs::exists(control / "private-verified.json")) {
            save(control / "private-verified.json", {{"thread_id", binding.at("thread_id")}, {"time", epoch_now()}});
        }
        state["state"] = "verified";
        state.erase("retry_at");
        state.erase("attempts");
        save(path, state);
        if (!field(state, "client_message_id").empty()) update_progress(path, state, "已完成，结果已回传");
        std::cout << "VERIFIED " << field(state, "turn_id") << " " << field(state, "result_id") << std::endl;
    }
    Json config_;
    fs::path directory_;
    Json last_diagnostic_request_;
    std::shared_ptr<RemoteCodex> remote_;
    std::map<std::string, QueueWorker> queue_workers_;
    std::map<std::string, Approval> approvals_;
    std::random_device approval_random_;
    std::mutex mutex_;
};

static int coposter_main(int argc, const fs::path& config_file, const fs::path& option) {
    try {
#ifndef _WIN32
        std::signal(SIGPIPE, SIG_IGN);
#endif
        const bool sync = argc == 3 && option == "--sync-groups-once";
        const bool settings = argc == 3 && (option == "--settings" || option == "--settings-task");
        const bool service = argc == 3 && option == "--service";
        if (argc != 2 && !sync && !settings && !service) {
            throw std::runtime_error("Usage: coposter <configuration.json> [--sync-groups-once | --settings | --service]");
        }
#ifdef _WIN32
        WinHandle service_lease;
        if (service) {
            const auto lock = config_file.parent_path() / "run.lock";
            service_lease.reset(CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!service_lease) throw std::runtime_error("CoPoster service already owns this configuration or its lock is inaccessible");
        }
        if (service || option == "--settings-task") {
            redirect_task_logs(config_file, service ? "service" : "settings");
        }
#endif
        if (settings) { settings_ui(config_file); return 0; }
        auto config = read_object(config_file);
        Bridge bridge(std::move(config));
        if (sync) bridge.sync_groups();
        else if (!bridge.serve() && service) return 1;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    const fs::path config = argc > 1 ? argv[1] : L"";
    const fs::path option = argc > 2 ? argv[2] : L"";
    LocalFree(argv);
    return coposter_main(argc, config, option);
}
#else
int main(int argc, char** argv) {
    return coposter_main(argc, argc > 1 ? fs::path(argv[1]) : fs::path{},
                        argc > 2 ? fs::path(argv[2]) : fs::path{});
}
#endif
