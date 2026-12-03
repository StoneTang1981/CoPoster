#pragma once

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <random>

static Json read_object(const fs::path& path) {
    if (!fs::exists(path)) return Json::object();
    std::ifstream stream(path);
    return Json::parse(stream);
}

static std::int64_t epoch_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

static bool handoff_thread_id(const std::string& id) {
    static const std::regex pattern("[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}");
    return std::regex_match(id, pattern);
}

static Json visible_bindings(const Json& config, const fs::path& control) {
    auto bindings = read_object(control / "bindings.json");
    for (const auto& [chat, binding] : config.at("groups").items()) {
        const auto thread = field(binding, "thread_id");
        if (!bindings.contains(thread)) {
            bindings[thread] = {{"chat_id", chat}, {"thread_id", thread}};
        }
    }
    for (auto it = bindings.begin(); it != bindings.end();) {
        if (it.value().contains("handoff_target") || it.value().contains("unbound")) it = bindings.erase(it);
        else ++it;
    }
    return bindings;
}

static bool handoff_reserved(const Json& requests, const std::string& thread) {
    for (const auto& [_, request] : requests.items()) {
        if (field(request, "destination") == thread) return true;
    }
    return false;
}

static bool handoff_in_progress(const Json& request) {
    return !field(request, "destination").empty() || request.value("expires_at", std::int64_t{0}) > epoch_now();
}

static fs::path project_path(std::string path) {
#ifndef _WIN32
    if (path.size() > 2 && path[1] == ':') {
        char drive = path.front();
        if (drive >= 'A' && drive <= 'Z') drive += 'a' - 'A';
        std::replace(path.begin(), path.end(), '\\', '/');
        path = "/mnt/" + std::string(1, drive) + path.substr(2);
    }
#endif
    return fs::weakly_canonical(local_path(path));
}

static constexpr unsigned settings_port = 18763;
static Json automatic_projects(const Json& settings) {
    Json result = Json::object();
    const auto projects = settings.value("auto_projects", Json::object());
    for (const auto& [root, since] : projects.items()) {
        const auto path = path_text(project_path(root));
        // Preserve the earliest activation time if two aliases identify one project.
        if (!result.contains(path) || since < result[path]) result[path] = since;
    }
    return result;
}

static Json available_projects(const Json& config, const Json& settings) {
    std::map<std::string, std::string> options;
    const auto sessions = local_path(field(config, "sessions_directory"));
    if (!sessions.empty()) {
        std::ifstream file(sessions.parent_path() / ".codex-global-state.json");
        const auto desktop = Json::parse(file, nullptr, false);
        if (desktop.is_object()) {
            for (const auto& project : desktop.value("local-projects", Json::object())) {
                if (!project.is_object() || project.contains("chatGptBacking")) continue;
                const auto roots = project.value("rootPaths", Json::array());
                for (const auto& root : roots) {
                    if (!root.is_string()) continue;
                    std::error_code error;
                    const auto path = project_path(root.get<std::string>());
                    if (!path.is_absolute() || !fs::is_directory(path, error)) continue;
                    options.try_emplace(path_text(path), field(project, "name"));
                }
            }
        }
    }
    const auto automatic = automatic_projects(settings);
    for (const auto& [path, ignored] : automatic.items()) options.try_emplace(path, "");
    Json result = Json::array();
    for (const auto& [path, name] : options) {
        result.push_back({{"path", path}, {"name", name}, {"enabled", automatic.contains(path)}});
    }
    return result;
}

#ifdef _WIN32
using WebSocket = SOCKET;
static constexpr WebSocket invalid_socket = INVALID_SOCKET;
static void close_socket(WebSocket descriptor) { closesocket(descriptor); }
struct SocketRuntime {
    SocketRuntime() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("Cannot initialize Windows sockets");
    }
    ~SocketRuntime() { WSACleanup(); }
};
#else
using WebSocket = int;
static constexpr WebSocket invalid_socket = -1;
static void close_socket(WebSocket descriptor) { close(descriptor); }
#endif

static bool feishu_listener_ready(const fs::path& config_file, bool running) {
    if (!running) return false;
    std::ifstream log(config_file.parent_path() / "service.stderr.log");
    std::string line;
    while (std::getline(log, line)) {
        if (line.starts_with("[event] ready event_key=im.message.receive_v1")) return true;
    }
    return false;
}

static std::string http_header(const std::string& header, const std::string& name) {
    std::istringstream input(header);
    std::string line;
    while (std::getline(input, line)) {
        const auto separator = line.find(':');
        if (separator == std::string::npos) continue;
        auto key = line.substr(0, separator);
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (key != name) continue;
        const auto first = line.find_first_not_of(" \t", separator + 1);
        if (first == std::string::npos) return "";
        const auto last = line.find_last_not_of(" \t\r");
        return last >= first ? line.substr(first, last - first + 1) : "";
    }
    return "";
}

static std::string settings_page(const std::string& token) {
    return R"HTML(<!doctype html>
<html lang="zh-CN"><meta charset="UTF-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CoPoster 设置</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#f3f5f9;color:#191f2c;font:15px system-ui,sans-serif}
main{max-width:760px;margin:auto;padding:48px 24px}h1{font-size:33px;margin:0 0 28px}
section{background:white;border:1px solid #e0e4ed;border-radius:14px;margin:14px 0;padding:22px}
h2{font-size:18px;margin:0 0 14px}label{display:block;margin:12px 0 6px}select,input:not([type=checkbox]){width:100%;padding:10px;border:1px solid #c0c7d5;border-radius:7px}
button{padding:9px 16px;margin-top:12px;border:0;border-radius:7px;background:#2048b0;color:white;cursor:pointer}
button:disabled{opacity:.55;cursor:default}nav{display:flex;flex-wrap:wrap;gap:16px}nav a{color:#2048b0}
#notice{min-height:24px;color:#334466}#service{margin-right:12px}ul{padding-left:20px}code{overflow-wrap:anywhere}
</style>
<main><h1>CoPoster 设置</h1>
<nav aria-label="设置导航"><a href="#service-settings">常驻服务</a><a href="#feishu-private">飞书私聊设置</a><a href="#project-settings">按项目自动建群</a></nav>
<section id="service-settings"><h2>常驻服务</h2><span id="service"></span><button id="start">启动服务</button>
<button id="diagnose">运行诊断</button><div id="diagnostics" hidden><p id="health"></p><ul id="checks"></ul></div></section>
<section id="feishu-private"><h2>飞书私聊设置</h2>
<p id="private-status" role="status">正在读取私聊绑定状态…</p>
<code id="private-command" hidden></code>
<ol>
<li>确认 CodexPoster 应用已发布私聊消息权限和 <code>im.message.receive_v1</code> 订阅，并启动常驻服务。</li>
<li>在 Codex 里选择一个尚未绑定飞书群的本地对话。新对话先发送一条桌面消息并等它答复，再填写会话 ID。</li>
<li>把生成的绑定命令发给飞书里的 CodexPoster 私聊。收到绑定回执后，再发一条普通消息验证收发。</li>
</ol>
<form id="private-setup"><label for="private-thread">专用 Codex 会话 ID</label>
<input id="private-thread" required autocomplete="off"><button>生成绑定命令</button></form></section>
<section id="project-settings"><h2>按项目自动建群</h2><form id="project">
<label for="path">Codex 项目</label><select id="path" required><option value="">正在读取项目…</option></select>
<label><input id="enabled" type="checkbox" disabled> 自动建群</label>
<button id="save-project" disabled>保存项目设置</button></form><ul id="projects"></ul></section>
<section><h2>手动绑定</h2><form id="manual">
<label for="thread">Codex 会话 ID</label><input id="thread" required>
<label for="group">已有飞书私有群 ID（留空则新建）</label><input id="group">
<button>绑定会话</button></form><ul id="bindings"></ul></section>
<section><h2>接续正式交接</h2>
<p>交接前预约原群。Codex 确认交接成功后，填入新会话 ID 并提交迁移。</p>
<form id="handoff">
<label for="handoff-source">原 Codex 会话 ID</label><input id="handoff-source" required>
<label for="handoff-destination">交接完成后的新会话 ID</label><input id="handoff-destination">
<button type="submit" value="prepare_handoff">预约交接</button>
<button type="submit" value="confirm_handoff">确认交接成功并迁移</button>
<button type="submit" value="cancel_handoff">取消预约或迁移</button>
</form><ul id="handoffs"></ul></section>
<p id="notice" role="status"></p></main>
<script>
const token=')HTML" + token + R"HTML(';
const $=id=>document.getElementById(id);
function displayPath(p){const m=p.match(/^\/mnt\/([a-z])\/(.*)$/);return m?m[1].toUpperCase()+':'+String.fromCharCode(92)+m[2].split('/').join(String.fromCharCode(92)):p;}
function list(el, items){el.replaceChildren(...items.map(text=>{const li=document.createElement('li');li.textContent=text;return li;}));}
let projectOptions=[], projectEdited=false;
function updateProjectCheckbox(){
 const selected=projectOptions.find(p=>p.path===$('path').value);
 $('enabled').disabled=$('save-project').disabled=!selected;
 if(!projectEdited||!selected) $('enabled').checked=!!selected?.enabled;
}
function listProjects(options){
 const select=$('path'), selected=select.value;
 const signature=JSON.stringify(options);
 if(select.dataset.options!==signature){
  select.dataset.options=signature;
  select.replaceChildren(new Option(options.length?'请选择 Codex 项目':'未找到本地 Codex 项目',''),
   ...options.map(p=>new Option(p.name?p.name+' · '+displayPath(p.path):displayPath(p.path),p.path)));
  if(options.some(p=>p.path===selected)) select.value=selected;
  else projectEdited=false;
 }
 projectOptions=options;
 updateProjectCheckbox();
 list($('projects'),options.filter(p=>p.enabled).map(p=>(p.name||displayPath(p.path))+' · 自动建群'));
}
function listBindings(s){
 $('bindings').replaceChildren(...Object.values(s.bindings||{}).map(b=>{
  const li=document.createElement('li'), job=(s.deletions||{})[b.thread_id];
  li.textContent=(b.title||b.thread_id)+' · '+b.chat_id;
  const unbind=document.createElement('button');unbind.textContent='解除绑定';
  unbind.onclick=()=>{if(window.confirm('解除这条飞书群绑定？Codex 对话和历史将保留。'))
   save({action:'unbind',thread:b.thread_id,chat:b.chat_id,generation:b.cursor_route||''});};
  li.append(' ',unbind);
  if(b.disconnected_at){
   li.append(' · 飞书群已解散');
   const field=document.createElement('input'), button=document.createElement('button');
   field.placeholder='新私有群 ID，留空创建群';field.setAttribute('aria-label','重连目标群 ID');
   const recovery=(s.settings.reconnect||{})[b.thread_id];
   field.value=recovery?.old_chat===b.chat_id?(recovery.chat||''):'';
   button.textContent='手动重连';
   button.onclick=()=>save({action:'reconnect',thread:b.thread_id,old_chat:b.chat_id,chat:field.value.trim()});
   li.append(' ',field,' ',button);
   if(recovery?.old_chat===b.chat_id)li.append(' · '+((s.binding_failures||{})[b.thread_id]?.message||'等待重连'));
   return li;
  }
  const option=document.createElement('label'), progress=document.createElement('input');
  progress.type='checkbox';progress.checked=!!(s.settings.progress_cards||{})[b.thread_id];
  progress.onchange=()=>save({action:'progress',thread:b.thread_id,enabled:progress.checked});
  option.append(progress,' 显示单张飞书进度卡');li.append(option);
  const remoteOption=document.createElement('label'), remote=document.createElement('input');
  remote.type='checkbox';remote.checked=!!(s.settings.remote_controls||{})[b.thread_id];
  remote.onchange=()=>save({action:'remote_controls',thread:b.thread_id,enabled:remote.checked});
  remoteOption.append(remote,s.card_actions?' 启用飞书任务控制与审批':' 启用飞书任务控制（审批回调未启用）');li.append(remoteOption);
  if(job){const state=document.createElement('span');state.textContent=' · '+(job.error||job.status);li.append(state);}
  if(!job||job.status==='failed'){
   const button=document.createElement('button');
   button.textContent=job&&job.codex_deleted?'重试解散群':'删除对话并解散群';
   button.onclick=()=>{if(window.confirm('永久删除 Codex 对话并解散其飞书群？飞书群聊天记录将无法保留。'))save({action:'delete_binding',thread:b.thread_id});};
   li.append(button);
  }
  return li;
 }));
}
async function load(){
 const r=await fetch('/state');const s=await r.json();
 $('service').textContent=s.running?'运行中':'未检测到运行';
 listProjects(s.projects||[]);
 if(!$('bindings').contains(document.activeElement)||document.activeElement.type!=='text')listBindings(s);
 list($('handoffs'),Object.entries(s.handoff_requests||{}).map(([id,job])=>
   id+' · '+((s.handoff_results||{})[id]?.message||
     (job.destination?'等待迁移':'已预约，等待交接完成'))));
 const p=s.private_setup||{}, info=$('private-status'), command=$('private-command');
 if(p.bound){
  $('private-setup').hidden=true;
  command.hidden=true;
  info.textContent='已绑定 '+p.title+(p.verified?' · 收发验证通过':' · 请在私聊发送一条普通消息以验证收发');
 }else{
  $('private-setup').hidden=false;
  command.hidden=!p.command;
  command.textContent=p.command||'';
  info.textContent=p.command?'请在 15 分钟内发送此命令。':'等待选择专用 Codex 对话';
 }
}
async function save(data){
 const r=await fetch('/action',{method:'POST',headers:{'Content-Type':'application/json','X-CoPoster-Token':token},body:JSON.stringify(data)});
 const s=await r.json();$('notice').textContent=s.message;
 if(r.ok&&data.action==='project') projectEdited=false;
 if(data.action==='pair_private'&&!r.ok){$('private-status').textContent=s.message;return;}
 await load();
}
async function loadDiagnostics(){
 const response=await fetch('/diagnostics');const d=await response.json();
 if(!response.ok){$('health').textContent=d.message;return;}
 $('health').textContent=(d.listener_ready?'飞书监听已就绪':'飞书监听未确认')+
   (d.probe.time?' · 群读取检查 '+new Date(d.probe.time*1000).toLocaleTimeString():' · 等待群读取检查');
 const bindings=Object.values(d.bindings);
 const jobs=Object.entries(d.jobs);
 $('checks').replaceChildren(...bindings.map(b=>{
  const li=document.createElement('li'), check=(d.probe.groups||{})[b.thread_id];
  const recent=jobs.filter(([id,j])=>j.thread_id===b.thread_id);
  li.textContent=(b.title||b.thread_id)+' · '+(b.disconnected_at?'飞书群已解散':check?(check.transcript_readable?'会话可读':'会话不可读')+
    ' · '+(check.feishu_group_readable?'飞书群可读':(check.feishu_error||'飞书群读取失败'))+
    (check.paused?' · 传送暂停':''):'等待检查');
  if(b.ordinary_seen)li.append(' · 已收到普通群消息');
  else li.append(' · 普通群消息权限待实际收件确认');
  const labels={received:'已收到',queue_requested:'Codex 受理待确认',queued:'已交给 Codex',
    codex_completed:'结果待发送',feishu_accepted:'飞书已受理',verified:'飞书已回查',
    suppressed:'已暂停丢弃',resume_consumed:'已用于恢复',group_disconnected:'群已解散，停止投递',group_unbound:'已解除绑定，停止投递'};
  for(const [id,j] of recent.slice(0,3)){
   const row=document.createElement('div');
   row.textContent=(labels[j.state]||j.state)+(j.attempts?' · 失败 '+j.attempts+' 次':'');
   if(j.attempts&&['received','codex_completed','feishu_accepted'].includes(j.state)){
    const retry=document.createElement('button');retry.textContent='重试';
    retry.onclick=async()=>{await save({action:'retry_delivery',id});await loadDiagnostics();};
    row.append(' ',retry);
   }
   li.append(row);
  }
  return li;
 }),...Object.entries(d.binding_failures).filter(([thread])=>!d.bindings[thread]).map(([thread,failure])=>{
  const li=document.createElement('li');li.textContent=thread+' · 建群或绑定失败 · '+failure.message;return li;
 }));
}
$('start').onclick=()=>save({action:'start'});
$('diagnose').onclick=async()=>{
 $('diagnostics').hidden=false;
 await save({action:'diagnose'});await loadDiagnostics();
};
$('project').onsubmit=e=>{e.preventDefault();save({action:'project',path:$('path').value,enabled:$('enabled').checked});};
$('path').onchange=()=>{projectEdited=false;updateProjectCheckbox();};
$('enabled').onchange=()=>{projectEdited=true;};
$('manual').onsubmit=e=>{e.preventDefault();save({action:'bind',thread:$('thread').value,chat:$('group').value});};
$('private-setup').onsubmit=e=>{e.preventDefault();save({action:'pair_private',thread:$('private-thread').value.trim()});};
$('handoff').onsubmit=e=>{e.preventDefault();save({action:e.submitter.value,
 source:$('handoff-source').value.trim(),destination:$('handoff-destination').value.trim()});};
load();setInterval(load,5000);setInterval(()=>{if(!$('diagnostics').hidden)loadDiagnostics();},5000);
</script></html>)HTML";
}

static void settings_ui(const fs::path& config_file) {
    const auto config = read_object(config_file);
    const auto control = local_path(field(config, "control_directory"));
    if (control.empty()) throw std::runtime_error("control_directory is required");
    fs::create_directories(control);
    const auto settings_file = control / "settings.json";
    std::random_device random;
    const auto token = std::to_string(random()) + std::to_string(random()) + std::to_string(random());
    const auto port = config.value("settings_port", settings_port);
    if (port == 0 || port > 65535) throw std::runtime_error("Invalid settings port");
    const auto settings_host = "127.0.0.1:" + std::to_string(port);
#ifdef _WIN32
    const SocketRuntime socket_runtime;
#endif
    const WebSocket listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == invalid_socket) throw std::runtime_error("Cannot open settings socket");
    const int reuse = 1;
#ifdef _WIN32
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    endpoint.sin_port = htons(static_cast<unsigned short>(port));
    if (bind(listener, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) || listen(listener, 8)) {
        close_socket(listener);
        throw std::runtime_error("Cannot listen on the local settings port");
    }
    std::cout << "Settings: http://" << settings_host << std::endl;
    for (;;) {
        const WebSocket client = accept(listener, nullptr, nullptr);
        if (client == invalid_socket) continue;
#ifdef _WIN32
        const DWORD timeout = 2000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
        const timeval timeout{2, 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
        std::string response, type = "application/json; charset=UTF-8";
        int status = 200;
        try {
            std::string request;
            char buffer[4096];
            size_t end = std::string::npos, length = 0;
            while (request.size() < 16000) {
                auto count = recv(client, buffer, sizeof(buffer), 0);
                if (count <= 0) break;
                request.append(buffer, count);
                end = request.find("\r\n\r\n");
                if (end == std::string::npos) continue;
                const auto content_length = http_header(request.substr(0, end), "content-length");
                if (!content_length.empty()) length = std::stoul(content_length);
                if (length > 8000) throw std::runtime_error("Request too large");
                if (request.size() >= end + 4 + length) break;
            }
            const auto header = request.substr(0, end);
            if (end == std::string::npos || http_header(header, "host") != settings_host) {
                throw std::runtime_error("Invalid local request");
            }
            if (request.starts_with("GET / HTTP/")) {
                type = "text/html; charset=UTF-8";
                response = settings_page(token);
            } else if (request.starts_with("GET /health HTTP/")) {
                const auto heartbeat = read_object(control / "heartbeat.json").value("time", std::int64_t{0});
                const bool running = epoch_now() - heartbeat < 20;
                response = Json{{"running", running},
#ifdef _WIN32
                    {"platform", "windows"},
#else
                    {"platform", "linux"},
#endif
                    {"listener_ready",
                    feishu_listener_ready(config_file, running)}}.dump();
            } else if (request.starts_with("GET /state HTTP/")) {
                auto bindings = visible_bindings(config, control);
                auto deletions = Json::object();
                const auto jobs = control / "deletions";
                if (fs::is_directory(jobs)) {
                    for (const auto& job : fs::directory_iterator(jobs)) {
                        if (job.path().extension() != ".json") continue;
                        const auto record = read_object(job.path());
                        const auto thread = field(record, "thread_id");
                        deletions[thread] = record;
                        if (field(record, "status") == "finished") bindings.erase(thread);
                    }
                }
                const auto heartbeat = read_object(control / "heartbeat.json").value("time", std::int64_t{0});
                const auto live_config = read_object(config_file);
                const auto private_binding = read_object(control / "private-binding.json");
                const auto pairing = read_object(control / "private-setup.json");
                const auto verified = read_object(control / "private-verified.json");
                Json private_setup{{"bound", !private_binding.empty()}};
                if (!private_binding.empty()) {
                    private_setup["title"] = field(private_binding, "title");
                    private_setup["verified"] = field(verified, "thread_id") == field(private_binding, "thread_id");
                } else if (pairing.value("expires_at", std::int64_t{0}) > epoch_now()) {
                    private_setup["command"] = "绑定私聊 " + field(pairing, "code");
                }
                const auto settings = read_object(settings_file);
                response = Json{{"settings", settings}, {"bindings", bindings}, {"projects", available_projects(live_config, settings)},
                    {"handoff_requests", settings.value("handoff_requests", Json::object())},
                    {"handoff_results", read_object(control / "handoff-results.json")},
                    {"binding_failures", read_object(control / "binding-failures.json")},
                    {"deletions", deletions}, {"running", epoch_now() - heartbeat < 20},
                    {"card_actions", live_config.value("enable_card_actions", false)}, {"private_setup", private_setup}}.dump();
            } else if (request.starts_with("GET /diagnostics HTTP/")) {
                auto bindings = visible_bindings(config, control);
                const auto probe = read_object(control / "diagnostic-result.json");
                const auto deletions = control / "deletions";
                if (fs::is_directory(deletions)) {
                    for (const auto& entry : fs::directory_iterator(deletions)) {
                        if (entry.path().extension() != ".json") continue;
                        const auto record = read_object(entry.path());
                        if (field(record, "status") == "finished") bindings.erase(field(record, "thread_id"));
                    }
                }
                auto jobs = nlohmann::ordered_json::object();
                const auto directory = local_path(field(config, "state_directory"));
                std::vector<std::pair<fs::file_time_type, fs::path>> recent;
                for (const auto& entry : fs::directory_iterator(directory)) {
                    if (entry.path().extension() == ".json") recent.emplace_back(entry.last_write_time(), entry.path());
                }
                std::sort(recent.rbegin(), recent.rend());
                std::set<std::string> ordinary_seen;
                const auto routes = read_object(control / "bindings.json");
                for (const auto& [_, path] : recent) {
                    const auto job = read_object(path);
                    auto thread = field(job, "thread_id");
                    const auto state = field(job, "state");
                    if (state == "group_disconnected") {
                        for (size_t hop = 0; !bindings.contains(thread) && hop < routes.size(); ++hop) {
                            thread = field(routes.value(thread, Json::object()), "handoff_target");
                            if (thread.empty()) break;
                        }
                    }
                    if (!bindings.contains(thread) || state.empty()) continue;
                    if (job.value("ordinary_group_message", false) && field(bindings.at(thread), "chat_id") == field(job, "chat_id")) ordinary_seen.insert(thread);
                    if (jobs.size() >= 200) continue;
                    jobs[path_text(path.stem())] = {{"thread_id", thread}, {"state", state},
                        {"attempts", job.value("attempts", 0)}, {"first_failure_at", job.value("first_failure_at", 0)}};
                }
                for (const auto& thread : ordinary_seen) bindings[thread]["ordinary_seen"] = true;
                const auto heartbeat = read_object(control / "heartbeat.json").value("time", std::int64_t{0});
                response = nlohmann::ordered_json{{"bindings", bindings}, {"jobs", jobs}, {"probe", probe},
                    {"binding_failures", read_object(control / "binding-failures.json")},
                    {"listener_ready", feishu_listener_ready(config_file, epoch_now() - heartbeat < 20)}}.dump();
            } else if (request.starts_with("POST /action HTTP/")) {
                if (http_header(header, "origin") != "http://" + std::string(settings_host) ||
                    http_header(header, "x-coposter-token") != token) {
                    throw std::runtime_error("Invalid settings token");
                }
                auto data = Json::parse(request.substr(end + 4, length));
                auto settings = read_object(settings_file);
                const auto action = field(data, "action");
                if (action == "start") {
#ifdef _WIN32
                    run({"schtasks.exe", "/Run", "/TN", "CoPoster"});
#else
                    run({"/mnt/c/Windows/System32/schtasks.exe", "/Run", "/TN", "CoPoster"});
#endif
                    response = Json{{"message", "已提交启动请求"}}.dump();
                } else if (action == "diagnose") {
                    save(control / "diagnostic-request.json", {{"time", epoch_now()}, {"request", random()}});
                    response = Json{{"message", "诊断请求已提交，结果会自动刷新"}}.dump();
                } else if (action == "progress" || action == "remote_controls") {
                    const auto thread = field(data, "thread");
                    if (!std::regex_match(thread, std::regex("[0-9a-fA-F-]{36}"))) throw std::runtime_error("会话 ID 无效");
                    const auto option = action == "progress" ? "progress_cards" : "remote_controls";
                    settings[option][thread] = data.at("enabled").get<bool>();
                    save(settings_file, settings);
                    response = Json{{"message", "会话设置已保存"}}.dump();
                } else if (action == "retry_delivery") {
                    const auto id = field(data, "id");
                    if (!std::regex_match(id, std::regex("(om_|desk-|pause-|wake-)[A-Za-z0-9_-]+"))) {
                        throw std::runtime_error("消息 ID 无效");
                    }
                    const auto file = id + ".json";
                    const auto job = read_object(local_path(field(config, "state_directory")) / file);
                    const auto phase = field(job, "state");
                    if (phase != "received" && phase != "codex_completed" && phase != "feishu_accepted") {
                        throw std::runtime_error("当前阶段无法安全重试");
                    }
                    const auto retries = control / "retries";
                    fs::create_directories(retries);
                    save(retries / file, {{"time", epoch_now()}});
                    response = Json{{"message", "已提交消息重试请求"}}.dump();
                } else if (action == "project") {
                    const auto path = field(data, "path");
                    const auto options = available_projects(config, settings);
                    if (std::none_of(options.begin(), options.end(), [&](const auto& project) {
                        return field(project, "path") == path;
                    })) throw std::runtime_error("请从列表选择 Codex 项目");
                    settings["auto_projects"] = automatic_projects(settings);
                    auto& projects = settings["auto_projects"];
                    if (data.at("enabled").get<bool>()) {
                        if (!projects.contains(path)) projects[path] = epoch_now();
                    } else {
                        projects.erase(path);
                    }
                    save(settings_file, settings);
                    response = Json{{"message", "项目设置已保存"}}.dump();
                } else if (action == "prepare_handoff" || action == "confirm_handoff" || action == "cancel_handoff") {
                    const auto source = field(data, "source");
                    const auto destination = field(data, "destination");
                    if (!handoff_thread_id(source)) throw std::runtime_error("原会话 ID 无效");
                    auto requests = settings.value("handoff_requests", Json::object());
                    if (action == "cancel_handoff") {
                        requests.erase(source);
                        response = Json{{"message", "已取消尚未执行的交接迁移"}}.dump();
                    } else {
                        const auto bindings = visible_bindings(config, control);
                        const auto original = read_object(control / "bindings.json").value(source, Json::object());
                        if (action == "confirm_handoff" && handoff_thread_id(destination) &&
                            field(original, "handoff_target") == destination) {
                            response = Json{{"message", original.contains("disconnected_at") ?
                                "交接已完成，原群已解散，请为新会话手动重连" : "交接已完成，原群由新会话继续使用"}}.dump();
                        } else if (!bindings.contains(source)) {
                            throw std::runtime_error("原会话没有飞书群绑定");
                        } else if (action == "prepare_handoff") {
                            if (!field(requests.value(source, Json::object()), "destination").empty()) {
                                throw std::runtime_error("已有待处理的交接迁移");
                            }
                            requests[source] = {{"expires_at", epoch_now() + 900}};
                            response = Json{{"message", "已预约原群，等待正式交接完成"}}.dump();
                        } else {
                            if (!handoff_thread_id(destination) || source == destination) throw std::runtime_error("新会话 ID 无效");
                            const auto existing = field(requests.value(source, Json::object()), "destination");
                            if (!existing.empty() && existing != destination) throw std::runtime_error("原会话已有待处理的迁移");
                            requests.erase(source);
                            if (bindings.contains(destination) || handoff_reserved(requests, destination)) {
                                throw std::runtime_error("新会话已绑定群或已有待处理的迁移");
                            }
                            requests[source] = {{"destination", destination}, {"operation_id", field(data, "operation_id")}};
                            response = Json{{"message", "已确认交接，服务会在队列清空后迁移原群"}}.dump();
                        }
                    }
                    settings["handoff_requests"] = std::move(requests);
                    save(settings_file, settings);
                } else if (action == "pair_private") {
                    const auto thread = field(data, "thread");
                    if (!std::regex_match(thread, std::regex("[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}"))) {
                        throw std::runtime_error("Codex 会话 ID 无效");
                    }
                    if (!read_object(control / "private-binding.json").empty()) throw std::runtime_error("已经绑定了一个私聊对话");
                    const auto groups = config.at("groups");
                    if (handoff_reserved(settings.value("handoff_requests", Json::object()), thread) ||
                        read_object(control / "bindings.json").contains(thread) ||
                        settings.value("manual", Json::object()).contains(thread) ||
                        std::any_of(groups.begin(), groups.end(), [&](const auto& group) {
                            return field(group, "thread_id") == thread;
                        })) throw std::runtime_error("请选择尚未绑定飞书群的专用对话");
                    const auto sessions = local_path(field(config, "sessions_directory"));
                    if (!fs::is_directory(sessions)) throw std::runtime_error("找不到本地 Codex 会话目录");
                    for (const auto& entry : fs::recursive_directory_iterator(sessions, fs::directory_options::skip_permission_denied)) {
                        if (!entry.is_regular_file() || !path_text(entry.path().filename()).ends_with("-" + thread + ".jsonl")) continue;
                        std::ifstream stream(entry.path());
                        std::string first;
                        std::getline(stream, first);
                        const auto meta = Json::parse(first).at("payload");
                        if (field(meta, "id") != thread || field(meta, "cwd").empty()) continue;
                        Codex codex(field(config, "codex_cli"));
                        if (!codex.persisted_threads(Json::array({thread}), false).contains(thread)) {
                            throw std::runtime_error("请先在 Codex 中恢复这个本地对话");
                        }
                        auto title = codex.read(thread);
                        if (title.empty()) title = "Codex 私聊";
                        save(control / "private-setup.json", {{"thread_id", thread}, {"title", title},
                            {"transcript", path_text(entry.path())}, {"recorded_cwd", field(meta, "cwd")},
                            {"code", std::to_string(100000 + random() % 900000)}, {"expires_at", epoch_now() + 900}});
                        response = Json{{"message", "绑定命令已生成。请把它发送给 CodexPoster 私聊。"}}.dump();
                        break;
                    }
                    if (response.empty()) throw std::runtime_error("找不到该本地对话。请先完成一轮桌面对话，再重试。");
                } else if (action == "bind") {
                    const auto thread = field(data, "thread");
                    const auto chat = field(data, "chat");
                    if (!std::regex_match(thread, std::regex("[0-9a-fA-F-]{36}")) ||
                        (!chat.empty() && !std::regex_match(chat, std::regex("oc_[A-Za-z0-9]+")))) {
                        throw std::runtime_error("会话或群 ID 无效");
                    }
                    const auto pairing = read_object(control / "private-setup.json");
                    const auto binding = read_object(control / "bindings.json").value(thread, Json::object());
                    if (!binding.contains("unbound") && handoff_reserved(settings.value("handoff_requests", Json::object()), thread)) {
                        throw std::runtime_error("该对话正在等待交接迁移");
                    }
                    if (binding.contains("handoff_target")) {
                        throw std::runtime_error("该对话的飞书群已交接给新会话");
                    }
                    if (binding.contains("disconnected_at")) {
                        throw std::runtime_error("请使用该对话旁的手动重连按钮");
                    }
                    if ((pairing.value("expires_at", std::int64_t{0}) > epoch_now() && field(pairing, "thread_id") == thread) ||
                        field(read_object(control / "private-binding.json"), "thread_id") == thread) {
                        throw std::runtime_error("该对话用于 CodexPoster 私聊");
                    }
                    if (binding.contains("unbound")) {
                        settings["reconnect"][thread] = {{"old_chat", field(binding, "chat_id")}, {"chat", chat},
                            {"unbind_version", binding.at("unbound").at("version")}};
                    } else settings["manual"][thread] = chat;
                    save(settings_file, settings);
                    response = Json{{"message", "绑定请求已保存，常驻服务会处理"}}.dump();
                } else if (action == "unbind") {
                    const auto thread = field(data, "thread");
                    const auto chat = field(data, "chat");
                    const auto bindings = visible_bindings(config, control);
                    const auto binding = bindings.value(thread, Json::object());
                    if (!handoff_thread_id(thread) || binding.empty() || field(binding, "chat_id") != chat ||
                        field(binding, "cursor_route") != field(data, "generation")) {
                        throw std::runtime_error("群绑定已变更，请刷新设置页");
                    }
                    if (handoff_in_progress(settings.value("handoff_requests", Json::object()).value(thread, Json::object()))) {
                        throw std::runtime_error("请先完成或取消该会话的交接迁移");
                    }
                    const auto requests = control / "unbind-requests";
                    fs::create_directories(requests);
                    save(requests / (thread + ".json"), {{"thread", thread}, {"chat", chat},
                        {"generation", field(binding, "cursor_route")}});
                    response = Json{{"message", "已提交解除绑定请求"}}.dump();
                } else if (action == "reconnect") {
                    const auto thread = field(data, "thread");
                    const auto chat = field(data, "chat");
                    const auto old_chat = field(data, "old_chat");
                    const std::regex chat_id("oc_[A-Za-z0-9]+");
                    if (!handoff_thread_id(thread) || !std::regex_match(old_chat, chat_id) ||
                        (!chat.empty() && (!std::regex_match(chat, chat_id) || chat == old_chat))) {
                        throw std::runtime_error("重连会话或群 ID 无效");
                    }
                    const auto binding = read_object(control / "bindings.json").value(thread, Json::object());
                    if (!binding.contains("disconnected_at") || binding.contains("handoff_target") || field(binding, "chat_id") != old_chat) {
                        throw std::runtime_error("该对话的绑定已变更，请刷新设置页");
                    }
                    if (handoff_in_progress(settings.value("handoff_requests", Json::object()).value(thread, Json::object()))) {
                        throw std::runtime_error("交接处理中，请在新会话下重连");
                    }
                    const auto previous = settings.value("reconnect", Json::object()).value(thread, Json::object());
                    if (field(previous, "old_chat") != old_chat || field(previous, "chat") != chat || previous.contains("unbind_version")) {
                        settings["reconnect"][thread] = {{"old_chat", old_chat}, {"chat", chat}};
                        save(settings_file, settings);
                    }
                    response = Json{{"message", "已提交重连请求，常驻服务会在本轮结束后处理"}}.dump();
                } else if (action == "delete_binding") {
                    const auto thread = field(data, "thread");
                    if (!std::regex_match(thread, std::regex("[0-9a-fA-F-]{36}"))) {
                        throw std::runtime_error("会话 ID 无效");
                    }
                    if (handoff_in_progress(settings.value("handoff_requests", Json::object()).value(thread, Json::object()))) {
                        throw std::runtime_error("请先完成或取消该会话的交接迁移");
                    }
                    auto bindings = visible_bindings(config, control);
                    auto chat = bindings.contains(thread) ? field(bindings.at(thread), "chat_id") : "";
                    if (chat.empty()) throw std::runtime_error("会话没有绑定飞书群");
                    if (bindings.at(thread).contains("disconnected_at")) throw std::runtime_error("飞书群已解散，请在 Codex 桌面管理该对话");
                    const auto jobs = control / "deletions";
                    fs::create_directories(jobs);
                    const auto path = jobs / (thread + ".json");
                    auto job = read_object(path);
                    if (!job.empty() && field(job, "status") != "failed") {
                        throw std::runtime_error("已有删除请求");
                    }
                    if (job.empty()) job = {{"thread_id", thread}, {"chat_id", chat}};
                    if (field(job, "chat_id") != chat) throw std::runtime_error("群绑定已变更");
                    job["status"] = "queued";
                    job.erase("error");
                    save(path, job);
                    response = Json{{"message", "已提交删除与解散请求"}}.dump();
                } else {
                    throw std::runtime_error("Unknown settings action");
                }
            } else {
                status = 404;
                response = R"({"message":"Not found"})";
            }
        } catch (const std::exception& error) {
            status = 400;
            response = Json{{"message", error.what()}}.dump();
        }
        const auto wire = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Error") +
            "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(response.size()) +
            "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n" + response;
        size_t sent = 0;
        while (sent < wire.size()) {
#ifdef _WIN32
            const auto count = send(client, wire.data() + sent, static_cast<int>(wire.size() - sent), 0);
#else
            const auto count = send(client, wire.data() + sent, wire.size() - sent, MSG_NOSIGNAL);
#endif
            if (count <= 0) break;
            sent += count;
        }
        close_socket(client);
    }
}
