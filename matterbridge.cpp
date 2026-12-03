/*****************************************************************************
     Snes9x - Portable Super Nintendo Entertainment System (TM) emulator.
                This file is licensed under the Snes9x License.
   For further information, consult the LICENSE file in the root directory.
*****************************************************************************/

#include "matterbridge.h"
#include "chat.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#ifdef __WIN32__
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#else
#include <curl/curl.h>
#endif

namespace
{
using Clock = std::chrono::steady_clock;
constexpr size_t max_response = 1024 * 1024;
constexpr size_t max_queue = 64;

#ifdef __WIN32__
std::wstring to_wide(const std::string &text, UINT codepage, DWORD flags = 0)
{
    const int length = MultiByteToWideChar(codepage, flags, text.data(), (int)text.size(), nullptr, 0);
    std::wstring result(length, L'\0');
    if (length)
        MultiByteToWideChar(codepage, flags, text.data(), (int)text.size(), &result[0], length);
    return result;
}

std::string from_wide(const std::wstring &text, UINT codepage)
{
    const int length = WideCharToMultiByte(codepage, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    if (length)
        WideCharToMultiByte(codepage, 0, text.data(), (int)text.size(), &result[0], length, nullptr, nullptr);
    return result;
}

std::string chat_to_utf8(const std::string &text)
{
    // Windows chat uses the active code page. TCP peers on other ports may send UTF-8.
    return to_wide(text, CP_UTF8, MB_ERR_INVALID_CHARS).empty()
        ? from_wide(to_wide(text, CP_ACP), CP_UTF8) : text;
}
#else
const std::string &chat_to_utf8(const std::string &text)
{
    return text;
}
#endif

std::string bounded_chat(std::string text, size_t limit)
{
    for (char &c : text)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
            c = ' ';
#ifdef __WIN32__
    auto wide = to_wide(text, CP_UTF8);
    if (wide.size() > limit)
        wide.resize(limit);
    auto local = from_wide(wide, CP_ACP);
    while (local.size() > limit)
    {
        wide.pop_back();
        local = from_wide(wide, CP_ACP);
    }
    return local;
#else
    if (text.size() > limit)
    {
        while (limit && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80)
            --limit;
        text.resize(limit);
    }
    return text;
#endif
}

std::string json_string(const std::string &text)
{
    static const char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char c : text)
    {
        if (c == '\\' || c == '"')
            result += '\\';
        if (c < 0x20)
        {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        }
        else
            result += static_cast<char>(c);
    }
    return result + '"';
}

void append_utf8(std::string &result, unsigned codepoint)
{
    if (codepoint < 0x80)
        result += static_cast<char>(codepoint);
    else
    {
        if (codepoint < 0x800)
            result += static_cast<char>(0xc0 | (codepoint >> 6));
        else
        {
            if (codepoint < 0x10000)
                result += static_cast<char>(0xe0 | (codepoint >> 12));
            else
            {
                result += static_cast<char>(0xf0 | (codepoint >> 18));
                result += static_cast<char>(0x80 | ((codepoint >> 12) & 63));
            }
            result += static_cast<char>(0x80 | ((codepoint >> 6) & 63));
        }
        result += static_cast<char>(0x80 | (codepoint & 63));
    }
}

struct ApiMessage
{
    std::string text, username, gateway, event, protocol, account;
};

// Read the string fields of Matterbridge's message objects and skip other JSON values.
class MessageReader
{
public:
    explicit MessageReader(const std::string &body) : cursor(body.c_str()), end(cursor + body.size()) {}

    bool read(const std::string &gateway, std::deque<std::string> &lines)
    {
        if (take('['))
        {
            if (!take(']'))
            {
                do
                {
                    ApiMessage msg;
                    if (!object(0, &msg))
                        return false;
                    if (msg.gateway != gateway || msg.protocol == "api" ||
                        msg.account.compare(0, 4, "api.") == 0 ||
                        (!msg.event.empty() && msg.event != "user_action"))
                        continue;
                    auto name = bounded_chat(std::move(msg.username), 63);
                    std::string line = CHAT_MATTERBRIDGE_PREFIX + (name.empty() ? std::string("Remote") : name) + ": ";
                    auto text = bounded_chat(std::move(msg.text), CHAT_INPUT_MAX_LEN - line.size());
                    if (lines.size() < max_queue && text.find_first_not_of(' ') != std::string::npos)
                        lines.push_back(line + text);
                } while (take(','));
                if (!take(']'))
                    return false;
            }
        }
        else if (!literal("null")) // An empty Matterbridge ring may serialize as null.
            return false;
        peek();
        return cursor == end;
    }

private:
    const char *cursor;
    const char *end;

    char peek()
    {
        while (*cursor && strchr(" \t\r\n", *cursor))
            ++cursor;
        return *cursor;
    }

    bool take(char c)
    {
        if (peek() != c)
            return false;
        ++cursor;
        return true;
    }

    bool literal(const char *word)
    {
        peek();
        const auto size = strlen(word);
        if (strncmp(cursor, word, size))
            return false;
        cursor += size;
        return true;
    }

    bool hex4(unsigned &value)
    {
        value = 0;
        for (int i = 0; i < 4; ++i)
        {
            const char c = *cursor;
            if (c >= '0' && c <= '9')
                value = 16 * value + c - '0';
            else if (c >= 'a' && c <= 'f')
                value = 16 * value + c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                value = 16 * value + c - 'A' + 10;
            else
                return false;
            ++cursor;
        }
        return true;
    }

    bool string(std::string &result)
    {
        if (!take('"'))
            return false;
        while (static_cast<unsigned char>(*cursor) >= 0x20)
        {
            const char c = *cursor++;
            if (c == '"')
                return true;
            if (c != '\\')
                result += c;
            else
            {
                if (!*cursor)
                    return false;
                switch (*cursor++)
                {
                    case '"': result += '"'; break;
                    case '/': result += '/'; break;
                    case '\\': result += '\\'; break;
                    case 'b': result += '\b'; break;
                    case 'f': result += '\f'; break;
                    case 'n': result += '\n'; break;
                    case 'r': result += '\r'; break;
                    case 't': result += '\t'; break;
                    case 'u':
                    {
                        unsigned codepoint;
                        if (!hex4(codepoint))
                            return false;
                        if (codepoint >= 0xd800 && codepoint <= 0xdbff)
                        {
                            unsigned low;
                            if (*cursor != '\\' || cursor[1] != 'u')
                                return false;
                            cursor += 2;
                            if (!hex4(low) || low < 0xdc00 || low > 0xdfff)
                                return false;
                            codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + low - 0xdc00;
                        }
                        else if (codepoint >= 0xdc00 && codepoint <= 0xdfff)
                            return false;
                        append_utf8(result, codepoint);
                        break;
                    }
                    default: return false;
                }
            }
        }
        return false;
    }

    bool object(int depth, ApiMessage *message = nullptr)
    {
        if (depth > 32 || !take('{'))
            return false;
        if (take('}'))
            return true;
        do
        {
            std::string key;
            if (!string(key) || !take(':'))
                return false;
            std::string *field = nullptr;
            if (message)
            {
                if (key == "text") field = &message->text;
                else if (key == "username") field = &message->username;
                else if (key == "gateway") field = &message->gateway;
                else if (key == "event") field = &message->event;
                else if (key == "protocol") field = &message->protocol;
                else if (key == "account") field = &message->account;
            }
            if (field && peek() == '"')
            {
                field->clear();
                if (!string(*field))
                    return false;
            }
            else if (!skip(depth + 1))
                return false;
        } while (take(','));
        return take('}');
    }

    bool skip(int depth)
    {
        if (depth > 32)
            return false;
        switch (peek())
        {
            case '{': return object(depth);
            case '[':
                ++cursor;
                if (take(']'))
                    return true;
                do
                    if (!skip(depth + 1))
                        return false;
                while (take(','));
                return take(']');
            case '"':
            {
                std::string unused;
                return string(unused);
            }
            case 'n': return literal("null");
            case 't': return literal("true");
            case 'f': return literal("false");
            default: return number();
        }
    }

    bool digits()
    {
        const char *start = cursor;
        while (*cursor >= '0' && *cursor <= '9')
            ++cursor;
        return cursor != start;
    }

    bool number()
    {
        if (*cursor == '-')
            ++cursor;
        if (*cursor == '0')
            ++cursor;
        else if (!digits())
            return false;
        if (*cursor == '.')
        {
            ++cursor;
            if (!digits())
                return false;
        }
        if (*cursor == 'e' || *cursor == 'E')
        {
            ++cursor;
            if (*cursor == '+' || *cursor == '-')
                ++cursor;
            return digits();
        }
        return true;
    }
};

#ifdef __WIN32__
struct HttpHandle
{
    HINTERNET handle;
    ~HttpHandle() { if (handle) WinHttpCloseHandle(handle); }
    operator HINTERNET() const { return handle; }
};

std::string http_request(const MatterbridgeConfig &config, const char *path,
                         const std::string *post, std::string &response)
{
    std::wstring url = to_wide(config.url + path, CP_UTF8);
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
        return "Invalid Matterbridge API URL.";

    HttpHandle session{WinHttpOpen(L"Snes9x++", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session || !WinHttpSetTimeouts(session, 2000, 2000, 2000, post ? 6000 : 2000))
        return "Could not initialize Matterbridge HTTP.";
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    HttpHandle server{WinHttpConnect(session, host.c_str(), parts.nPort, 0)};
    if (!server)
        return "Could not connect to the Matterbridge API.";
    const std::wstring route(parts.lpszUrlPath, parts.dwUrlPathLength);
    HttpHandle request{WinHttpOpenRequest(server, post ? L"POST" : L"GET", route.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
        return "Could not initialize the Matterbridge request.";

    std::wstring headers = post ? L"Content-Type: application/json\r\n" : L"";
    if (!config.token.empty())
        headers += L"Authorization: Bearer " + to_wide(config.token, CP_UTF8) + L"\r\n";
    const DWORD post_size = post ? static_cast<DWORD>(post->size()) : 0;
    if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
                            post ? const_cast<char *>(post->data()) : nullptr, post_size, post_size, 0) ||
        !WinHttpReceiveResponse(request, nullptr))
        return "Matterbridge API request failed. Windows error " + std::to_string(GetLastError()) + ".";

    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return "Could not read the Matterbridge HTTP response.";
    if (status < 200 || status >= 300)
        return "Matterbridge API returned HTTP " + std::to_string(status) + ".";
    if (!post)
    {
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        char buffer[4096];
        DWORD count;
        do
        {
            if (!WinHttpReadData(request, buffer, sizeof(buffer), &count) ||
                count > max_response - response.size() || Clock::now() > deadline)
                return "Could not read the Matterbridge message buffer.";
            response.append(buffer, count);
        } while (count);
    }
    return {};
}
#else
size_t receive_http(char *data, size_t size, size_t count, void *context)
{
    auto &response = *static_cast<std::string *>(context);
    const auto bytes = size * count;
    if (bytes > max_response - response.size())
        return 0;
    response.append(data, bytes);
    return bytes;
}

std::string http_request(const MatterbridgeConfig &config, const char *path,
                         const std::string *post, std::string &response)
{
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    auto *request = initialized == CURLE_OK ? curl_easy_init() : nullptr;
    if (!request)
        return "Could not initialize Matterbridge HTTP.";

    curl_slist *headers = nullptr;
    if (!config.token.empty())
        headers = curl_slist_append(nullptr, ("Authorization: Bearer " + config.token).c_str());
    bool headers_ok = config.token.empty() || headers;
    if (post)
    {
        auto *json_headers = curl_slist_append(headers, "Content-Type: application/json");
        if (json_headers)
            headers = json_headers;
        headers_ok = headers_ok && json_headers;
        curl_easy_setopt(request, CURLOPT_POSTFIELDS, post->c_str());
        curl_easy_setopt(request, CURLOPT_POSTFIELDSIZE, static_cast<long>(post->size()));
    }

    curl_easy_setopt(request, CURLOPT_URL, (config.url + path).c_str());
    curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(request, CURLOPT_USERAGENT, "Snes9x++");
    curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, post ? 6000L : 3000L);
    curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_http);
    curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
    const auto result = headers_ok ? curl_easy_perform(request) : CURLE_OUT_OF_MEMORY;
    long status = 0;
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(request);
    curl_slist_free_all(headers);
    if (result != CURLE_OK)
        return std::string("Matterbridge API request failed. ") + curl_easy_strerror(result);
    if (status < 200 || status >= 300)
        return "Matterbridge API returned HTTP " + std::to_string(status) + ".";
    return {};
}
#endif

struct Bridge
{
    std::mutex mutex;
    std::condition_variable wake;
    MatterbridgeMode mode = MatterbridgeMode::Off;
    MatterbridgeConfig config;
    unsigned generation = 0;
    bool closing = false;
    std::thread worker;
    std::deque<std::pair<std::string, std::string>> outgoing;
    std::deque<std::string> incoming;
    std::string status = "Disabled.";
    std::string send_error;

    ~Bridge()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            closing = true;
            wake.notify_one();
        }
        if (worker.joinable())
            worker.join();
    }

    void reset(MatterbridgeMode next)
    {
        mode = next;
        ++generation;
        outgoing.clear();
        incoming.clear();
        send_error.clear();
        status = mode == MatterbridgeMode::Off ? "Disabled." : "Connecting to Matterbridge...";
        wake.notify_one();
    }

    void run()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (!closing)
        {
            wake.wait(lock, [this] { return closing || mode != MatterbridgeMode::Off; });
            if (closing)
                break;

            const auto active_config = config;
            const auto active_generation = generation;
            auto next_poll = Clock::now();
            bool initial_poll = true;

            while (!closing && active_generation == generation)
            {
                if (Clock::now() >= next_poll)
                {
                    lock.unlock();
                    std::string body;
                    auto error = http_request(active_config, "/api/messages", nullptr, body);
                    std::deque<std::string> lines;
                    if (error.empty() && !MessageReader(body).read(active_config.gateway, lines))
                        error = "Matterbridge returned an invalid message buffer.";
                    lock.lock();

                    if (closing || active_generation != generation)
                        break;
                    if (error.empty())
                    {
                        // The API buffer may contain messages from a previous room.
                        if (!initial_poll)
                            for (auto &line : lines)
                            {
                                if (incoming.size() >= max_queue)
                                    break;
                                incoming.push_back(std::move(line));
                            }
                        initial_poll = false;
                        status = "Connected to Matterbridge.";
                    }
                    else
                        status = std::move(error);
                    next_poll = Clock::now() + std::chrono::seconds(1);
                }
                else if (!outgoing.empty())
                {
                    auto message = std::move(outgoing.front());
                    outgoing.pop_front();
                    lock.unlock();
                    const std::string payload = "{\"username\":" + json_string(chat_to_utf8(message.first)) +
                        ",\"text\":" + json_string(chat_to_utf8(message.second)) +
                        ",\"gateway\":" + json_string(active_config.gateway) + "}";
                    std::string response;
                    auto error = http_request(active_config, "/api/message", &payload, response);
                    lock.lock();
                    if (active_generation == generation)
                        send_error = error.empty() ? "" : "Could not confirm chat delivery. " + error;
                }
                else
                    wake.wait_until(lock, next_poll);
            }
        }
    }
};

Bridge bridge;
}

bool S9xMatterbridgeConfigure(const MatterbridgeConfig &config, MatterbridgeMode mode)
{
    const auto separator = config.url.find("://");
    if (mode == MatterbridgeMode::Off ||
        (config.url.compare(0, 7, "http://") != 0 && config.url.compare(0, 8, "https://") != 0) ||
        config.url.size() <= separator + 3 || config.url[separator + 3] == '/' ||
        config.url.find_first_of(" ?#@\\\t\r\n") != std::string::npos ||
        config.gateway.find_first_not_of(" \t\r\n") == std::string::npos ||
        std::any_of(config.token.begin(), config.token.end(),
            [](unsigned char c) { return c <= ' ' || c >= 0x7f; }))
        return false;

    auto normalized = config;
    while (normalized.url.back() == '/')
        normalized.url.pop_back();
    std::lock_guard<std::mutex> lock(bridge.mutex);
    if (bridge.mode == mode && bridge.config.url == normalized.url &&
        bridge.config.token == config.token && bridge.config.gateway == config.gateway)
        return true;

    if (!bridge.worker.joinable())
    {
        try
        {
            bridge.worker = std::thread(&Bridge::run, &bridge);
        }
        catch (const std::system_error &)
        {
            return false;
        }
    }
    bridge.config = std::move(normalized);
    bridge.reset(mode);
    return true;
}

void S9xMatterbridgeStop(MatterbridgeMode mode)
{
    std::lock_guard<std::mutex> lock(bridge.mutex);
    if (bridge.mode == mode)
    {
        bridge.config.token.clear();
        bridge.reset(MatterbridgeMode::Off);
    }
}

bool S9xMatterbridgeEnabled(MatterbridgeMode mode)
{
    std::lock_guard<std::mutex> lock(bridge.mutex);
    return mode != MatterbridgeMode::Off && bridge.mode == mode;
}

std::string S9xMatterbridgeStatus()
{
    std::lock_guard<std::mutex> lock(bridge.mutex);
    return bridge.send_error.empty() ? bridge.status : bridge.status + " " + bridge.send_error;
}

void S9xMatterbridgeSend(MatterbridgeMode mode, const char *name, const char *text)
{
    if (!text || !*text)
        return;
    std::lock_guard<std::mutex> lock(bridge.mutex);
    if (bridge.mode == mode && bridge.outgoing.size() < max_queue)
    {
        bridge.outgoing.emplace_back(name && *name ? name : "Player", text);
        bridge.wake.notify_one();
    }
}

bool S9xMatterbridgeReceive(MatterbridgeMode mode, std::string &line)
{
    std::lock_guard<std::mutex> lock(bridge.mutex);
    if (bridge.mode != mode || bridge.incoming.empty())
        return false;
    line = std::move(bridge.incoming.front());
    bridge.incoming.pop_front();
    return true;
}
