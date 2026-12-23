// Потоковый ответ (docs-answer-stream): разбор кадров, фильтр маркеров, HTTP-клиент LLM.
#include <atomic>
#include <thread>

#include "answer.hpp"
#include "chat_stream.hpp"
#include "httplib.h"
#include "llm.hpp"
#include "test_framework.hpp"

namespace {

using nlohmann::json;

std::string frame(const std::string& text) {
    return "data: " + json{{"choices", {{{"delta", {{"content", text}}}}}}}.dump() + "\n\n";
}
const std::string kFinish = "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n";
const std::string kDone = "data: [DONE]\n\n";

std::vector<store::Hit> hits(std::size_t n) {
    std::vector<store::Hit> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        out[i].repo = "wallet-web";
        out[i].capability = "c";
        out[i].heading = "h" + std::to_string(i + 1);
    }
    return out;
}

// Склейка фильтра при разбиении текста на куски по size байт.
std::string filtered(const std::string& s, std::size_t size) {
    answer::MarkerFilter f;
    std::string out;
    for (std::size_t i = 0; i < s.size(); i += size) out += f.push(s.substr(i, size));
    return out + f.finish();
}

std::string trimmed(const std::string& s) { return llm::strip_think(s); }

// Заглушка LM Studio: отдаёт кадры с паузой; считает отправленные.
struct Stub {
    httplib::Server svr;
    std::thread t;
    int port = 0;
    std::atomic<int> sent{0};
    json seen;

    Stub(std::vector<std::string> frames, int delay_ms = 0, int status = 200) {
        svr.Post("/v1/chat/completions", [this, frames, delay_ms, status](const httplib::Request& req, httplib::Response& res) {
            seen = json::parse(req.body);
            if (status != 200) {
                res.status = status;
                return;
            }
            res.set_chunked_content_provider("text/event-stream", [this, frames, delay_ms](std::size_t, httplib::DataSink& sink) {
                for (const auto& f : frames) {
                    if (!sink.write(f.data(), f.size())) return false;
                    ++sent;
                    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
                }
                sink.done();
                return true;
            });
        });
        port = svr.bind_to_any_port("127.0.0.1");
        t = std::thread([this] { svr.listen_after_bind(); });
        svr.wait_until_ready();
    }
    ~Stub() {
        svr.stop();
        t.join();
    }
    llm::ChatOpen open() {
        chat = llm::make_http_chat({"http://127.0.0.1:" + std::to_string(port) + "/v1", "m", "", 5000, "none"});
        return chat->open("sys", "user");
    }
    std::unique_ptr<llm::Chat> chat;
};

} // namespace

TEST(sse_parser_any_split) {
    const std::string in = ": ping\r\n\r\nevent: x\ndata: a\ndata: б\n\ndata:c\r\n\r\ndata: tail";
    for (std::size_t size = 1; size <= in.size(); ++size) {
        chatstream::SseParser p;
        std::vector<std::string> got;
        for (std::size_t i = 0; i < in.size(); i += size) {
            std::string part = in.substr(i, size);
            p.feed(part.data(), part.size(), [&](const std::string& d) { got.push_back(d); });
        }
        REQUIRE(got.size() == 2); // незавершённый хвост — не событие
        CHECK_EQ(got[0], "a\nб");
        CHECK_EQ(got[1], "c");
    }
}

TEST(assembler_think_error_and_finish) {
    std::string text;
    chatstream::Assembler a([&](const std::string& t) { text += t; });
    for (const char* t : {"<thi", "nk>план [1]</th", "ink>\n\nОтвет", " готов"}) {
        a.on_data(json{{"choices", {{{"delta", {{"content", t}}}}}}}.dump());
    }
    CHECK_EQ(text, "Ответ готов");
    CHECK(!a.finished());
    a.on_data("[DONE]");
    CHECK(a.finished());
    CHECK_EQ(llm::strip_think(a.content()), "Ответ готов");

    chatstream::Assembler bad([](const std::string&) {});
    bad.on_data("{\"error\":{\"message\":\"model unloaded\"}}");
    CHECK(bad.bad());
}

TEST(marker_filter_equals_cite) {
    for (const std::string& s : std::vector<std::string>{
             "Синхронизация идёт раз в час [2].", "Да [1] [2], нет [1, 3] и ещё [2]текст", "[1] В начале и в конце [3]",
             "Кнопка [Настройки] и [1", "массив [1,2,x] [] [12345678] a[0]", "Список:\n  - раз [1]\n  - два  [2] !",
             "Без ссылок  с пробелами", "[1, 2, 3, 1, 2, 3, 1, 2, 3] конец"}) {
        std::string expected = trimmed(answer::cite(s, hits(3)).answer);
        for (std::size_t size = 1; size <= s.size(); ++size) CHECK_EQ(trimmed(filtered(s, size)), expected);
    }
}

TEST(marker_filter_never_leaks_split_marker) {
    answer::MarkerFilter f;
    CHECK_EQ(f.push("раз в час ["), "раз в час");
    CHECK_EQ(f.push("2"), "");
    CHECK_EQ(f.push("]."), ".");
    CHECK_EQ(f.push(" [Нас"), " [Нас"); // не маркер — не задерживается
}

TEST(http_chat_stream_ok) {
    Stub stub({frame("Раз "), frame("два"), kFinish, kDone});
    auto o = stub.open();
    REQUIRE(o.stream != nullptr);
    std::string text;
    auto r = o.stream->read([&](const std::string& t) { text += t; return true; });
    REQUIRE(r.ok);
    CHECK_EQ(r.content, "Раз два");
    CHECK_EQ(text, "Раз два");
    CHECK_EQ(stub.seen["stream"], true);
    CHECK_EQ(stub.seen["reasoning_effort"], "none");
}

TEST(http_chat_stream_truncated_and_error) {
    Stub cut({frame("Раз ")});
    auto o = cut.open();
    REQUIRE(o.stream != nullptr);
    auto r = o.stream->read([](const std::string&) { return true; });
    CHECK(!r.ok);
    CHECK_EQ(r.error, "truncated");

    Stub err({frame("Раз "), "event: error\ndata: {\"error\":{\"message\":\"x\"}}\n\n"});
    auto e = err.open();
    REQUIRE(e.stream != nullptr);
    CHECK_EQ(e.stream->read([](const std::string&) { return true; }).error, "bad_response");
}

TEST(http_chat_stream_refused) {
    Stub stub({}, 0, 500);
    auto o = stub.open();
    CHECK(o.stream == nullptr);
    CHECK_EQ(o.error, "http_500");
    auto off = llm::make_http_chat({"http://127.0.0.1:1/v1", "m", "", 2000, ""})->open("s", "u");
    CHECK(off.stream == nullptr);
    CHECK(!off.error.empty());
}

TEST(http_chat_stream_stop_closes_connection) {
    Stub stub(std::vector<std::string>(40, frame("слово ")), 50);
    {
        auto o = stub.open();
        REQUIRE(o.stream != nullptr);
        CHECK_EQ(o.stream->read([](const std::string& t) { return t.empty(); }).error, "stopped");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(stub.sent < 15); // из 40: сервер увидел закрытое соединение
}
