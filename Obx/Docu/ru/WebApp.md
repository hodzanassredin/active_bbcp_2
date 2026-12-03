# Обзор на примерах: ObxWebApp

Мини-веб-приложение на `WebChain` и `WebReply` (руководство — `Web/Docu/ru/Web.md`, ADR 0091): маршруты с параметрами, группа с
цепочкой «журнал + проверка заголовка», JSON, HTML и редирект по обратной печати маршрута. Интерфейсы `WebChain` и `WebReply` не
согласованы и могут измениться.

| Путь | Ответ |
|---|---|
| `/` | страница-оглавление (HTML); ссылки напечатаны по маршрутам |
| `/json` | `{"message":"Hello, World!"}` |
| `/go/{id:i}` | редирект 302 на маршрут `user` с тем же `id` |
| `/api/users/{id:i}` | JSON `{"id":7,"name":"user"}` |
| `/api/greet/{name}` | HTML `<h1>Hello, имя</h1>`, имя раскодировано и экранировано |
| `/api/log` | последние строки журнала (JSON-массив) |

Группа `/api` имеет пайплайн из двух звеньев: `Journal` пишет строку запроса при входе, а статус ответа — в `After`; `Auth` пропускает
запросы с заголовком `X-Token: secret`, остальным отвечает 401 (`done`).

Запуск (ядро active) и проверка:

```
echo 'ObxWebApp.Run' | tools/run64.sh --active
curl -i http://127.0.0.1:8080/go/3
curl -i -H 'X-Token: secret' http://127.0.0.1:8080/api/users/7
```

Тест — `Obx_devWebApp` (`tools/test.sh --kernel active Obx_devWebApp`).
