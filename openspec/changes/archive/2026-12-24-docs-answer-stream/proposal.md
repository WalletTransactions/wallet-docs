# Proposal

## Why
Ответ справки готовится несколько секунд (замер через wallet-mcp 2026-11-13: p50 6,0 с, p95 8,1 с), и всё это время человек видит только «Ищу ответ…». Чат кошелька уже показывает текст по мере генерации, справка — нет.

## What Changes
- `POST /api/docs/ask` с `Accept: text/event-stream` отдаёт ответ потоком: куски текста, затем итог с источниками.
- Без этого заголовка ответ прежний, JSON целиком: wallet-mcp и старые клиенты не меняются.
- Если клиент закрыл соединение, генерация прерывается и освобождает GPU.

## Capabilities

### New Capabilities

### Modified Capabilities
- `docs-answering`: добавляется потоковый ответ на вопрос.

## Impact
- `src/llm.*`, `src/http_api.cpp`, `src/answer.*`, `openapi.yaml`, `README.md`, тесты.
- wallet-gateway: change `proxy-post-sse-stream` — без него поток придёт клиенту одним куском в конце.
- Клиенты: change `docs-answer-stream` в wallet-web и android-wallet.
