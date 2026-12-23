// Разбор потокового ответа LLM (change docs-answer-stream): кадры SSE, <think> и сборка
// текста. Чистый код без сети. SseParser и ThinkFilter — по образцу wallet-ai.
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace chatstream {

// Собирает поля data событий SSE из кусков любой длины (\n, \r\n и \r; комментарии пропускает).
class SseParser {
public:
    using OnData = std::function<void(const std::string&)>;
    void feed(const char* bytes, std::size_t len, const OnData& on_data);

private:
    std::string line_, data_;
    bool has_data_ = false, prev_cr_ = false;
};

// Пропускает только видимый текст: без <think>…</think> в начале и пробелов по краям.
class ThinkFilter {
public:
    std::string push(const std::string& chunk);

private:
    enum class State { Start, Thinking, Visible };
    State state_ = State::Start;
    std::string buf_, pending_;
};

// Кадры OpenAI chat/completions со stream:true.
class Assembler {
public:
    explicit Assembler(std::function<void(const std::string&)> on_text) : on_text_(std::move(on_text)) {}
    void on_data(const std::string& data);
    const std::string& content() const { return content_; } // как прислала модель, с <think>
    bool done() const { return done_; }                     // [DONE]
    bool finished() const { return done_ || finished_; }    // есть [DONE] или finish_reason
    bool bad() const { return bad_; }                       // не JSON или ошибка внутри потока

private:
    std::function<void(const std::string&)> on_text_;
    ThinkFilter filter_;
    std::string content_;
    bool done_ = false, finished_ = false, bad_ = false;
};

} // namespace chatstream
