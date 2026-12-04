#pragma once
#include <system_error>
#include <utility>
#include <io.h>

static std::string resolve_codex_cli(const std::string& configured) {
    const auto executable = local_path(configured);
    const auto resources = executable.parent_path();
    const auto app = resources.parent_path();
    const auto package = app.parent_path().filename().wstring();
    if (_wcsicmp(executable.filename().c_str(), L"codex.exe") != 0 ||
        _wcsicmp(resources.filename().c_str(), L"resources") != 0 || _wcsicmp(app.filename().c_str(), L"app") != 0 ||
        !package.starts_with(L"OpenAI.Codex_") || !package.ends_with(L"_2p2nqsd0c76g0")) return configured;

    // Microsoft Store paths include the version. Query registrations for this user before starting a Codex process.
    constexpr auto family = L"OpenAI.Codex_2p2nqsd0c76g0";
    constexpr auto filters = PACKAGE_FILTER_HEAD | PACKAGE_FILTER_DIRECT;
    UINT32 count = 0, length = 0;
    if (FindPackagesByPackageFamily(family, filters, &count, nullptr, &length, nullptr, nullptr) != ERROR_INSUFFICIENT_BUFFER) {
        return configured;
    }
    std::vector<wchar_t> names_buffer(length);
    std::vector<PWSTR> names(count);
    if (FindPackagesByPackageFamily(family, filters, &count, names.data(), &length, names_buffer.data(), nullptr) != ERROR_SUCCESS) {
        return configured;
    }
    const wchar_t* newest = nullptr;
    fs::path candidate;
    for (UINT32 i = 0; i < count; ++i) {
        if (newest && CompareStringEx(LOCALE_NAME_INVARIANT, SORT_DIGITSASNUMBERS, names[i], -1, newest, -1,
                nullptr, nullptr, 0) != CSTR_GREATER_THAN) continue;
        UINT32 path_length = 0;
        if (GetPackagePathByFullName(names[i], &path_length, nullptr) != ERROR_INSUFFICIENT_BUFFER) continue;
        std::vector<wchar_t> path(path_length);
        if (GetPackagePathByFullName(names[i], &path_length, path.data()) != ERROR_SUCCESS) continue;
        const auto installed = fs::path(path.data()) / L"app" / L"resources" / L"codex.exe";
        std::error_code error;
        if (fs::is_regular_file(installed, error)) {
            newest = names[i];
            candidate = installed;
        }
    }
    return candidate.empty() ? configured : path_text(candidate);
}

class WinHandle {
public:
    explicit WinHandle(HANDLE handle = nullptr) : handle_(handle) {}
    ~WinHandle() { reset(); }
    WinHandle(WinHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    WinHandle& operator=(WinHandle&& other) noexcept {
        if (this != &other) reset(std::exchange(other.handle_, nullptr));
        return *this;
    }
    HANDLE get() const { return handle_; }
    explicit operator bool() const { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE handle = nullptr) {
        if (*this) CloseHandle(handle_);
        handle_ = handle;
    }
private:
    HANDLE handle_;
};

static std::wstring quote_argument(const std::wstring& value) {
    std::wstring quoted = L"\"";
    size_t slashes = 0;
    for (auto c : value) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        quoted.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        quoted += c;
        slashes = 0;
    }
    quoted.append(slashes * 2, L'\\');
    return quoted + L'"';
}

static std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!length) throw std::runtime_error("Invalid UTF-8 process argument");
    std::wstring result(length, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length);
    return result;
}

static void redirect_task_logs(const fs::path& config, const std::string& kind) {
    const auto directory = config.parent_path();
    const auto output = directory / (kind + ".stdout.log");
    const auto errors = directory / (kind + ".stderr.log");
    if (!_wfreopen(output.c_str(), L"wb", stdout) || !_wfreopen(errors.c_str(), L"wb", stderr)) {
        throw std::runtime_error("Cannot open task logs");
    }
    SetStdHandle(STD_OUTPUT_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout))));
    SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr))));
}

class Process {
public:
    explicit Process(std::vector<std::string> arguments, bool writable = false, bool capture_errors = false) {
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        HANDLE read_handle = nullptr, write_handle = nullptr;
        if (!CreatePipe(&read_handle, &write_handle, &attributes, 0)) error("Cannot open process output pipe");
        output_.reset(read_handle);
        WinHandle output_child(write_handle);
        if (!SetHandleInformation(output_.get(), HANDLE_FLAG_INHERIT, 0)) error("Cannot protect output pipe");

        WinHandle input_child;
        if (writable) {
            if (!CreatePipe(&read_handle, &write_handle, &attributes, 0)) error("Cannot open process input pipe");
            input_child.reset(read_handle);
            input_.reset(write_handle);
            if (!SetHandleInformation(input_.get(), HANDLE_FLAG_INHERIT, 0)) error("Cannot protect input pipe");
        } else {
            input_child.reset(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                OPEN_EXISTING, 0, nullptr));
        }
        HANDLE duplicate = nullptr;
        WinHandle stderr_child;
        const auto error_handle = capture_errors ? output_child.get() : GetStdHandle(STD_ERROR_HANDLE);
        if (DuplicateHandle(GetCurrentProcess(), error_handle, GetCurrentProcess(),
                            &duplicate, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
            stderr_child.reset(duplicate);
        } else {
            stderr_child.reset(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                OPEN_EXISTING, 0, nullptr));
        }
        if (!input_child || !stderr_child) error("Cannot open child standard handles");
        HANDLE inherited[]{input_child.get(), output_child.get(), stderr_child.get()};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto* list = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) error("Cannot create process handle list");
        struct AttributeCleanup {
            PPROC_THREAD_ATTRIBUTE_LIST list;
            ~AttributeCleanup() { DeleteProcThreadAttributeList(list); }
        } cleanup{list};
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                       sizeof(inherited), nullptr, nullptr)) error("Cannot select child handles");

        const auto executable = local_path(arguments.at(0)).wstring();
        auto command = quote_argument(executable);
        for (size_t i = 1; i < arguments.size(); ++i) command += L" " + quote_argument(wide(arguments[i]));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = inherited[0];
        startup.StartupInfo.hStdOutput = inherited[1];
        startup.StartupInfo.hStdError = inherited[2];
        startup.lpAttributeList = list;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                            &startup.StartupInfo, &process)) error("Cannot start " + arguments[0]);
        process_.reset(process.hProcess);
        const WinHandle thread(process.hThread);
    }
    ~Process() { if (process_) finish(); }
    bool read(std::string& line) {
        for (;;) {
            const auto end = pending_.find('\n');
            if (end != std::string::npos) {
                line = pending_.substr(0, end + 1);
                pending_.erase(0, end + 1);
                return true;
            }
            char buffer[8192];
            DWORD count = 0;
            if (!ReadFile(output_.get(), buffer, sizeof(buffer), &count, nullptr) || count == 0) {
                if (pending_.empty()) return false;
                line = std::exchange(pending_, {});
                return true;
            }
            pending_.append(buffer, count);
        }
    }
    void send(const Json& message) {
        const auto bytes = message.dump() + "\n";
        for (size_t offset = 0; offset < bytes.size();) {
            DWORD count = 0;
            const auto length = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 65536));
            if (!WriteFile(input_.get(), bytes.data() + offset, length, &count, nullptr) || count == 0) {
                error("Codex protocol input closed");
            }
            offset += count;
        }
    }
    int finish() {
        input_.reset();
        output_.reset();
        DWORD code = 1;
        if (WaitForSingleObject(process_.get(), INFINITE) == WAIT_OBJECT_0) GetExitCodeProcess(process_.get(), &code);
        process_.reset();
        return static_cast<int>(code);
    }
    void close_input() { input_.reset(); }
    void terminate() { if (process_) TerminateProcess(process_.get(), 1); }
private:
    [[noreturn]] static void error(const std::string& message) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), message);
    }
    WinHandle process_, input_, output_;
    std::string pending_;
};
