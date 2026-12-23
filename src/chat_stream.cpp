#include "chat_stream.hpp"

#include "nlohmann/json.hpp"

using nlohmann::json;

namespace chatstream {

namespace {

constexpr const char* kWs = " \t\r\n";
const std::string kThinkOpen = "<think>";
const std::string kThinkClose = "</think>";

} // namespace

// --- SSE ---

void SseParser::feed(const char* bytes, std::size_t len, const OnData& on_data) {
    auto handle_line = [&] {
        if (line_.empty()) { // конец события
            if (has_data_) on_data(data_);
            data_.clear();
            has_data_ = false;
            return;
        }
        if (line_[0] == ':') return; // комментарий (`: ping`)
        auto colon = line_.find(':');
        std::string field = line_.substr(0, colon);
        if (field != "data") return;
        std::string value = colon == std::string::npos ? "" : line_.substr(colon + 1);
        if (!value.empty() && value[0] == ' ') value.erase(0, 1);
        if (has_data_) data_ += '\n';
        data_ += value;
        has_data_ = true;
    };
    for (std::size_t i = 0; i < len; ++i) {
        char c = bytes[i];
        if (c == '\n' && prev_cr_) { // вторая половина \r\n
            prev_cr_ = false;
            continue;
        }
        prev_cr_ = c == '\r';
        if (c == '\n' || c == '\r') {
            handle_line();
            line_.clear();
        } else {
            line_ += c;
        }
    }
}

// --- <think> ---

std::string ThinkFilter::push(const std::string& chunk) {
    std::string out;
    std::string in = chunk;
    for (;;) {
        switch (state_) {
        case State::Start: {
            buf_ += in;
            in.clear();
            auto first = buf_.find_first_not_of(kWs);
            if (first == std::string::npos) {
                buf_.clear();
                return out;
            }
            buf_.erase(0, first);
            if (buf_.size() < kThinkOpen.size() && kThinkOpen.compare(0, buf_.size(), buf_) == 0) return out; // может быть тегом
            if (buf_.compare(0, kThinkOpen.size(), kThinkOpen) == 0) {
                state_ = State::Thinking;
                buf_.erase(0, kThinkOpen.size());
            } else {
                state_ = State::Visible;
            }
            in = std::move(buf_);
            buf_.clear();
            continue;
        }
        case State::Thinking: {
            buf_ += in;
            in.clear();
            auto end = buf_.find(kThinkClose);
            if (end == std::string::npos) {
                // Рассуждения не выдаём; держим хвост на случай разорванного тега.
                if (buf_.size() > kThinkClose.size()) buf_.erase(0, buf_.size() - kThinkClose.size());
                return out;
            }
            in = buf_.substr(end + kThinkClose.size());
            buf_.clear();
            state_ = State::Start; // после </think> ведущие пробелы срезаются, как в strip_think
            continue;
        }
        case State::Visible: {
            std::string s = pending_ + in;
            pending_.clear();
            auto last = s.find_last_not_of(kWs);
            if (last == std::string::npos) {
                pending_ = std::move(s); // одни пробелы — выйдут, когда будет текст
                return out;
            }
            out += s.substr(0, last + 1);
            pending_ = s.substr(last + 1);
            return out;
        }
        }
    }
}

// --- Сборка ответа ---

void Assembler::on_data(const std::string& data) {
    if (data == "[DONE]") {
        done_ = true;
        return;
    }
    json j = json::parse(data, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || j.contains("error")) {
        bad_ = true;
        return;
    }
    if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) return;
    const json& choice = j["choices"][0];
    if (!choice.is_object()) return;
    if (choice.contains("delta") && choice["delta"].is_object()) {
        const json& delta = choice["delta"];
        if (delta.contains("content") && delta["content"].is_string()) {
            const std::string& text = delta["content"].get_ref<const std::string&>();
            content_ += text;
            std::string visible = filter_.push(text);
            if (!visible.empty()) on_text_(visible);
        }
    }
    if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) finished_ = true;
}

} // namespace chatstream
