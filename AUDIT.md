# Аудит ps5-discord-ng (ветка с просмотром стримов)

Дата: 27.12.2026  
База: `90978b2` + незакоммиченные изменения; версия `26.12.27j`.
Фокус: почему не работает просмотр Go Live друзей; дополнительно проверен весь изменённый код и связанные подсистемы.

> Проверка выполнялась по исходникам, на хосте в WSL и на синтетических медиафайлах. Реального запуска на PS5 с Discord-аккаунтом не было, поэтому live-поведение Discord нельзя считать доказанным. Ниже отдельно отмечено, что проверено инструментами, а что требует проверки на консоли.

## 27j: высокий FPS изображения PiP

Лог `discord-ng (16).log` снят с **26.12.27i (0c10fea)**. Он подтверждает:

- Edge264 с 4 потоками работает: `software H.264 decoder ready (edge264, 4 threads)`;
- поток 1152x720, первые кадры нормальные (`yavg=41`), `queue overflow` — 0;
- нативный JPEG уходит в PiP (`PS5 decoder is feeding the PiP`), HTTP-картинка
  отдаётся (`serving first JPEG over HTTP`).

Проблема теперь в оверлее, а не в декодере: в 27i оставался лимит 5 fps
(`last_jpeg` 180 мс, опрос `/api/pip` 200 мс) и одна `Image`-картинка, которая
очищалась на время загрузки следующей. Отсюда «покадрово» и чёрные вспышки.

В 27j:

- лимит нативного JPEG снижен с 180 до 15 мс; частота определяется источником
  (до ~60 fps);
- `/api/pip?meta=1` возвращает только `{"seq":...}`; в горячем цикле больше нет
  base64 и второго HTTP-запроса за картинкой;
- PiP вынесен в отдельный компонент `DngPipWindow` с двумя `Image`-слотами:
  старый кадр остаётся видимым, новый загружается в неактивный слот и
  переключается по `onLoad`; состояние оверлея больше не перерисовывается на
  каждом кадре;
- опрос метаданных идёт каждые 15 мс, при отставании загрузки промежуточные
  кадры отбрасываются (остаётся последний);
- в лог добавлена средняя частота отдаваемых JPEG (каждые 120 кадров):
  `[pip] HTTP JPEG frames=... avg_fps=...`;
- в меню Go Live скрыт пункт `Watch: <name>` для уже смотряемого потока;
  `Stop watching` и стримы других участников остаются.

Ограничение: это всё ещё путь через RNPS `Image`, а не нативный видеорендер.
Фактический fps зависит от скорости загрузки/декодирования картинок в ShellUI;
гарантировать 24 или 60 fps по исходникам нельзя. Если на консоли всё ещё меньше
24 fps, следующий шаг — не ещё один лимит, а нативный видеослой
(VideoDec2/текстура/видеоплеер) или как минимум ускоренный JPEG-энкодер.

Проверено на хосте: сборка `OK -> out/ps5-discord-ng.elf (7243824 bytes)`,
`out/build-27j.log`; `PRELUDE_AC` и `PRELUDE_OV` прошли `node --check`
(14247 и 14114 байт). На PS5 27j ещё не проверялся.

## 27i: разбор лога 27g

Лог `discord-ng (15).log` снят с **26.12.27g (49ffd8a)**. Он подтверждает две вещи:

- чёрный PiP не был проблемой Edge264: в 27g декодер выбирался
  (`[native] software H.264 decoder (edge264) selected`), а в 1218.431 и
  1265.904 появлялись строки `[native] PS5 decoder is feeding the PiP`
  (23226 и 14877 байт). Значит, JPEG-кадры на сервере были; чёрный прямоугольник
  давал 404 на `/api/pip.jpg?seq=...` из 27h;
- начиная с 1299.724 в третьей сессии пошли **136 строк**
  `[native] H.264 queue overflow; waiting for keyframe` (до 1491), при этом
  нативного `PS5 decoder is feeding the PiP` в этой сессии нет. В 1327 кадры
  в PiP уже шли от браузерного релея (seq=259). Это отдельная проблема:
  Edge264 с 2 потоками либо не успевает за качеством потока, либо зависает на
  нём. По одному логу это не различить.

В 27i:

- Edge264 переведён с 2 на 4 потока; на хосте многопоточный многогоризонтальный
  тест даёт заметный прирост (2 потока 330 fps, 4 потока 509 fps на
  1080p60 High с 4 slices);
- добавлен лог первого AU сессии (`edge264 input WxH idr=...`) и первых трёх
  кадров для каждой сессии; по новому логу будет видно разрешение потока и то,
  успевает ли декодер;
- версия — `26.12.27i`.

Проверено: сборка `OK -> out/ps5-discord-ng.elf (7243696 bytes)` в
`out/build-27i.log`; host-тест Edge264 с 4 потоками, реальной JPEG-конвертацией
и flush на 1080p60 High/4-slice завершается без ошибок.

Если после 27i снова будут queue overflow без нативных кадров, следующий шаг —
не просто ещё потоки, а watchdog/сброс зависшего Edge264 или замена софт-декодера.

## 27h: причина чёрного PiP, полный экран и live-склейка в вебе

После 27g пользователь сообщил, что PiP на консоли всё ещё чёрный. Причина
найдена в HTTP-маршруте: `handle_client()` сравнивает `path` целиком, включая
query-строку. Запрос `GET /api/pip.jpg?seq=...` не совпадал с
`strcmp(path, "/api/pip.jpg")`, поэтому картинка получала 404, а RN Image
показывал чёрный прямоугольник. В 27h:

- маршрут `/api/pip.jpg` теперь проверяет префикс и следующий символ `\0`/`?`;
- на все ответы `send_http()` добавлен `Cache-Control: no-store`;
- в overlay добавлен fallback на `data:image/jpeg;base64,...` через `onError`,
  если HTTP-загрузка картинки всё же не удастся; в лог пишется
  `[pip] serving first JPEG over HTTP`;
- добавлен полноэкранный режим: **Stream Window Size → Full Screen**
  (`pip_size=full`). PiP-варианты остались; в full screen overlay рисует
  картинку на весь экран. Программный Edge264-путь отправляет для full screen
  JPEG 1280×720, для PiP — 640×360;
- в веб-просмотрщике убраны встроенные `controls`/полоса перемотки и
  pointer-events у `<video>`. При зависании страница сама перескакивает к
  свежему краю буфера (через 3 с без прогресса), а не ждёт заполнения старого
  разрыва; при необходимости удаляется застрявшая аудиодорожка. `video.play()`
  больше не блокирует установку watchdog/listeners;
- Hermes cave увеличен с 0x8000 до 0xC000, чтобы новые строки overlay
  помещались;
- в лог добавлены первые три строки `[native] edge264 frame ... yavg=...` для
  проверки, что декодер выдаёт не чёрные кадры;
- версия — `26.12.27h`; ветка GitHub переименована в
  `feature/stream-viewing`.

Проверено: сборка `OK -> out/ps5-discord-ng.elf (7243648 bytes)`; headless
Chrome — видео-only и audio-вариант `watch.html` играют, `data-time` растёт,
у `<video>` нет `controls`; обе встроенные JS-строки (`PRELUDE_AC` 14202 байта,
`PRELUDE_OV` 12486 байт) прошли `node --check`. На PS5 27h ещё не проверялся.

## 27e → 27g: нативный просмотр без direct memory

Лог `discord-ng (11).log` (билд 27e) подтвердил, что исправление IP discovery
работает: первый UDP-сокет истёк по таймауту, новый сокет получил ответ, watch
дошёл до RTP, `SESSION_DESCRIPTION` и DAVE. Браузер начал присылать кадры в PiP.
При этом:

- `direct memory pool=0 KiB`; 1080p VideoDec2 требует GPU-workspace 112340 KiB,
  `sceKernelAllocateDirectMemory` возвращает `0x80020023` — аппаратный декодер
  в payload-процессе по-прежнему невозможен;
- браузерный MSE через несколько секунд вставал (кадры в PiP при этом шли);
- PiP оставался чёрным, хотя `/api/pip` получал JPEG (подозрение на `data:`
  URL в RNPS Image).

В 27f/27g сделано:

- добавлен Edge264 (`third_party/edge264`, BSD-3-Clause) — программный H.264
  декодер на CPU. При direct memory < 128 MiB native watch выбирает его и не
  вызывает AGC/VideoDec2; сигнализация RTP/DAVE, Opus и `libSceAudioOut`
  остались прежними;
- в `stream_native.cpp` каждый NAL копируется в отдельный буфер, который
  освобождается через unref callback Edge264 — worker-потоки не читают
  освобождённую память;
- PiP overlay загружает JPEG по HTTP `/api/pip.jpg?seq=...` вместо
  `data:image/jpeg;base64,...`;
- в браузере убран принудительный seek на live-edge из `updateend` и добавлен
  watchdog: если видео не двигается 4 секунды и в audio SourceBuffer нет данных
  в текущей позиции, аудиодорожка удаляется, видео продолжает играть;
- 27g: перед `edge264_free()` добавлен `edge264_flush()`. Без него host-тест с
  реальной JPEG-конвертацией кадра Edge264 падал на завершении сессии;
- версия — `26.12.27g`.

Проверено на хосте:

- сборка payload: `OK -> out/ps5-discord-ng.elf (7243448 bytes)`, лог
  `out/build-27g.log`;
- Edge264 на 1080p60 High (B-frames, 600 кадров): ~2,2–2,3 с на 2–4 потоках
  (260–270 fps); это не замер PS5;
- per-NAL путь с копированием и unref callback: декодирование без ошибок
  (в тесте до финального flush получено 583 кадра);
- реальный кадр Edge264 (`1920x1080`, stride 1920) конвертируется в корректный
  JPEG; после добавления flush в конце сессии тест с конвертацией завершается
  без падения;
- `stream_yuv420_jpeg`: обычная planar и row-interleaved раскладка Edge264
  дают валидный JPEG (SOI/EOI, 17 252 байта).

На PS5 ещё не проверено: реальная скорость Edge264, загрузка CPU и отсутствие
падений при длительном watch. В логе должны быть строки
`[native] software H.264 decoder (edge264) selected` и
`[native] software H.264 decoder ready (edge264, 2 threads)`; ошибки —
`[native] edge264 ...`.

## После логов с 27a

Присланные логи сняты **до** исправленного билда: в них есть строка
`[rtp] rx transport ct=16 aad=16 ...`, которой в новом коде уже нет. В
`discord-ng.prev.log` виден полный успешный signaling-путь watch (STREAM_CREATE,
STREAM_SERVER_UPDATE, OP12, SESSION_DESCRIPTION, DAVE commit, первый RTP-пакет)
и обрыв лога сразу после него, без `[watch] session ended`. Это похоже не на
ошибку отрисовки, а на завершение payload целиком. Для 27b добавлены:

- подавление `SIGPIPE` на весь процесс и `SO_NOSIGPIPE` на WebSocket-сокете
  (закрытие соединения больше не должно убивать весь payload);
- `try/catch` вокруг разбора сообщений stream voice gateway (одно неожиданное
  поле JSON не должно вызывать `std::terminate` из потока);
- запись `FATAL SIGNAL: SIGSEGV/SIGBUS/SIGABRT/SIGILL/SIGFPE` прямо в
  `discord-ng.log` перед завершением;
- более осторожные параметры `libSceVideodec2` (level 5.1 для ≤1080p, 5.2 для
  1440p/4K; DPB 16/8/6; `optimize_progressive_video=false` для H.264) и
  пошаговые `[native]`-логи запроса/создания декодера;
- версия поднята до `26.12.27b`, чтобы отличать билд в логе.

Если 27b всё ещё завершится, в логе должна появиться строка `FATAL SIGNAL`.
Именно она покажет, осталась ли проблема в нативном декодере или это была
сетевая/исключительная аварийная ситуация.

## Логи 27b: подтверждённая точка зависания

В логе `discord-ng.prev (1).log` последняя строка уже нового билда:

```text
[native] querying videodec compute memory
```

Строки `FATAL SIGNAL` нет, то есть это не стандартный SIGSEGV/SIGABRT,
который перехватывает аварийный обработчик. Процесс (и вместе с ним панель)
перестаёт работать при первом вызове VideoDec2 —
`sceVideodec2QueryComputeMemoryInfo`.

Причина по независимым реализациям: вызов VideoDec2 до инициализации AGC/GPU
контекста. ProsperoTV получил тот же класс ошибки при запросе памяти
VideoDec2 до инициализации AGC (исправление — сначала инициализировать AGC,
потом запрашивать VideoDec2; см.
[исправление ProsperoTV](https://github.com/ThatGuyKalvin/ProsperoTV/commit/fb12d4326fbd69080a9215ab5592f28365fe93a9));
EVO и bare-metal AGC-рантайм вызывают
`sceAgcInit` до VideoDec2. В payload AGC вообще не инициализировался.

В 27c добавлено:

- `dlopen("libSceAgc.sprx")`, вызов `sceAgcInit(8)` (публичный
  one-argument ABI; двухаргументный `sceAgcInit_0090` — отдельная
  legacy-обёртка) и проверка
  `sceAgcGetRegisterDefaults()` **до** первого обращения к VideoDec2;
- запрос `sceVideodec2QueryComputeMemoryInfo` перенесён с видео-потока на
  главный поток на startup, уже после AGC; результат сохраняется и
  используется при создании compute queue;
- если AGC недоступен или не инициализировался — нативный H.264-декодер
  отключается (браузер и релей PiP продолжают работать), запрос VideoDec2
  не выполняется;
- возможность аварийно отключить нативный декодер пустым файлом
  `/data/discord-ng/disable_native_watch`.
- защита от повторного зависания: перед AGC/VideoDec2 и созданием очереди
  пишется `/data/discord-ng/native_watch.pending`. Если прошлый запуск не
  дошёл до конца, следующий запуск сам создаёт `disable_native_watch` и
  оставляет браузерный просмотр рабочим.

## Краткий вывод

Основные блокеры находятся **не в браузерном MSE-плеере**. Страница `web/watch.html` и fMP4-генератор проходят тест в headless Chrome на корректных MP4-сегментах. Проблема была на уровне протокола получения потока:

1. **Неверная расшифровка Discord RTP-size AEAD при наличии RTP header extensions.** Это наиболее вероятная причина чёрного видео/ошибки «No video keyframe»: расшифровка формально могла срабатывать, но собранный H.264 access unit содержал лишние байты extension body/неверные границы NAL.
2. **Просмотрщик не объявлял себя receive-only клиентом.** Настоящий клиент в IDENTIFY отправляет simulcast-описание `screen`, а после SESSION_DESCRIPTION — `voice op 12` с нулевыми video/rtx SSRC и пустым `streams`. Без этого потоковый сервер может не начинать отдачу/не считать подписку на видео корректной.
3. **Просмотрщик всегда выбирал `aead_aes256_gcm_rtpsize`.** Discord обязателен `aead_xchacha20_poly1305_rtpsize`; AES — предпочтителен, но не гарантирован. Теперь режим выбирается по `READY.modes`/`SESSION_DESCRIPTION.mode`, оба режима поддержаны.
4. **Собственный Go Live отправлял DAVE под неправильным MLS group id.** Использовался `rtc_channel_id`; для стрима группа равна `rtc_server_id - 1` (подтверждено официальной документацией и несколькими независимыми клиентами). Это могло ломать декодирование ваших стримов у других, даже если сам стрим «поднимался».

## Что исправлено

| Приоритет | Область | Что сделано |
|---|---|---|
| Критично | `stream/stream_rtp.c`, `.h` | RTP-size AEAD теперь соответствует Discord: AAD = fixed header + CSRC + 4-байтовая extension preamble; extension elements входят в ciphertext и после расшифровки удаляются, X-бит очищается. Убрана эвристика «пробных» вариантов. |
| Критично | `stream/stream_rtp.c`, `.h` | Добавлена поддержка `aead_xchacha20_poly1305_rtpsize` (24-байтовый nonce) и выбор режима через `stream_rtp_set_key_mode()`. RTCP/PLI также используют выбранный режим. |
| Критично | `stream/stream_view.cpp` | В IDENTIFY добавлен `streams: [{"type":"screen","rid":"100","quality":100}]`; после SESSION_DESCRIPTION отправляется receive-only `op 12` (`video_ssrc=0`, `rtx_ssrc=0`, пустой `streams`) и начальный RTCPReceiverReport, затем `op 15 any:100`. |
| Критично | `stream/stream_gw.cpp` | Собственный Go Live теперь инициализирует DAVE с `rtc_server_id - 1`, а не с `rtc_channel_id`. |
| Критично | `stream/stream_gw.cpp`, `caves/discord_cave.c` | Запись watch-слотов через bridge больше не затирает `self_user_id`; это устраняло классификацию чужих `STREAM_CREATE` как собственных. |
| Высокий | `stream/stream_gw.cpp`, `caves/discord_cave.c` | В bridge-режиме теперь зеркалируются `STREAM_DELETE` и `STREAM_UPDATE` для watch-ключа (включая `reason`/`paused`). Отказ watch (`stream_full` и т.п.) больше не теряется до 20-секундного таймаута, а показывается понятная причина. |
| Высокий | `stream/stream_gw.cpp`, `stream/stream_view.cpp` | При `STREAM_DELETE` до готовности watch выставляется ошибка с причиной; состояние «ended» тоже отдаёт сохранённый текст ошибки. |
| Высокий | `caves/discord_cave.c`, `src/main.c` | Изменён layout cave (`DSCNGDD2`): новые поля watch-delete/update, сдвинуты web-properties. Старый cave `DSCNGDD1` не переиспользуется; в лог пишется требование полной перезагрузки. Добавлена проверка `ld_base` при повторном подключении к cave. |
| Высокий | `caves/shellui_cave.c` | При таймауте готовности gateway нативный клиент больше не получает **пустой** Discord-токен: используется настоящий токен (прежнее поведение), а ожидание остаётся как защита от гонки IDENTIFY. |
| Высокий | `stream/stream_view.cpp` | Новый watch больше не переиспользует активные HTTP-обработчики старого watch: очередь закрывается, старт ждёт выхода старых обработчиков; при занятости возвращается `-2`/`busy`, а не разрушается новый сеанс. |
| Высокий | `stream/stream_view.cpp`, `web/watch.html` | Добавлены таймауты ожидания SESSION_DESCRIPTION (15 с на сервере, 25 с на странице), проверка `sid` (старая вкладка не подхватывает чужой сеанс), корректный retry при `busy`/`retry`, проверка отмены при уходе со страницы. |
| Средний | `src/hermes_ui.c` | Кнопка Watch в нативном меню теперь повторяет `watch/start` при `busy`/`retry` (до 20 попыток), как это уже делает браузерная страница. |
| Средний | `stream/stream_http.c` | Поиск query-параметров стал точным: `enabled=` больше не совпадает с `pip_enabled=`. Исправлен частичный `send()` ответов HTTP. |
| Средний | `stream/stream_mp4.c` | В `avcC` добавлено обязательное расширение High-profile (chroma/bit depth/SPSExt) для `profile_idc` 100/110/122/144; добавлена проверка длины SPS/PPS. |
| Средний | `stream/stream_native.cpp` | Удалена гонка, когда старый in-flight IDR сбрасывал флаг ожидания ключевого кадра после переполнения очереди. Флаг теперь сбрасывается только при постановке нового IDR в очередь. |
| Средний | `src/build_payload.sh` | Сборочный каталог создаётся через `mktemp -d`; две параллельные сборки больше не удаляют объекты друг друга. |
| Низкий | `stream/stream_native.cpp` | `g_audio_enabled` переведена в `std::atomic<bool>` (чтение из HTTP-потока). |
| Тесты | `probes/rtp_selftest.c` | Добавлен хостовый self-test транспорта RTP: AES-256-GCM и XChaCha20-Poly1305, без/с CSRC, без/с RTP extension. |
| Критично | `src/main.c`, `stream/stream_ws.c` | Глобально игнорируется `SIGPIPE` (плюс `SO_NOSIGPIPE`), добавлена аварийная запись фатальных сигналов в лог. |
| высокий | `stream/stream_native.cpp` | Конфигурация VideoDec2 приведена к проверенным значениям; добавлены пошаговые логи перед запросами к декодеру. |
| Средний | `stream/stream_view.cpp` | Разбор stream voice gateway защищён `try/catch` от исключений nlohmann/json. |
| Критично | `stream/stream_native.cpp` | Перед VideoDec2 инициализируется AGC (`sceAgcInit(8)` + `sceAgcGetRegisterDefaults`), запрос памяти VideoDec2 перенесён на главный поток. Без успешной AGC нативный декодер отключается. Добавлена авто-блокировка нативного декодера после незавершённой инициализации. |

## Звук и уведомления

**Звук собственного Go Live.** Захватывается звук игры через `libSceAvcap2`:
для 720p/1080p используется профиль 5 (ShareScreen) — это игровой звук, для
1440p/4K — путь Remote Play. На Home-экране аудио нет по дизайну
(`OpenAudio` возвращает busy, пока игра не запущена). Голос Discord в обычный
Go Live не примешивается; отдельная опция **Voice in Clips** относится к
записи клипов PS5. Если стрим идёт без звука, в логе нужно искать
`[avcap] audio:` / `[audio] pump started`.

**Звук при просмотре чужого стрима.** Запуск из нативного меню PS5
(`native_audio=1`) декодирует Opus в `libopus` и играет через `libSceAudioOut`.
Запуск из браузера (`native_audio=0`) оставляет звук в браузере; PS5 при этом
показывает только PiP. Это не ошибка захвата, а выбранная схема, чтобы не было
двойного звука.

**Уведомление о начале стрима.** Сейчас `dng_notify()` использует
`sceKernelSendNotificationRequest` как обычный системный тост без app identity
(первый аргумент 0), поэтому консоль может показывать его как **Debug**.
Нативные уведомления о начале звонка формирует Game Base / PartyDaemon / RNPS
через собственный notification pipeline; этот путь не подключается простым
вызовом ядерного тоста. Для точного «как звонок» нужно отдельно
интегрироваться в нативный notification слой ShellUI/Game Base. Это пока не
менялось, чтобы не сломать существующие уведомления.

## Логи 27c: AGC сработал, дальше — память декодера и браузер

Строки 27c:

```text
[native] AGC init=0 defaults=800c44680
[native] videodec compute memory query=0 size=4805376
[native] H.264 decoder is unavailable
[native] direct memory 112352 KiB type 12: allocate 0x80020023
```

AGC-исправление подтверждено: зависания больше нет, запрос VideoDec2
выполняется, compute queue создаётся. Но нативный H.264-декодер не может
получить **112 352 KiB direct memory**: `0x80020023` — это `EAGAIN`
(«нет свободного блока»). Это первая аллокация после query — GPU-workspace
декодера (для 1080p H.264 это ~110 MiB; независимые аппаратные замеры дают
110 MiB для 1080p и 201 MiB для 4K:
[PHASE0](https://github.com/phantomptr/ps5upload/blob/6111c31e8763fef48ed9938f27fdc2eaee49e99b/apps/play/docs/PHASE0.md)).
Уменьшение 16 выходных frame buffer'ов и 8 input slots до эталонных 3/3
нужно, но **не убирает** этот 110 MiB запрос.

Загрузчик payload-процесса (например, `elfldr`) вызывает `sys_budget_set(0)`,
то есть оставляет системный бюджет direct memory
([elfldr.c](https://github.com/ps5-payload-dev/elfldr/blob/master/elfldr.c)).
Если в этом бюджете нет 110 MiB, нативный VideoDec2 в payload-процессе
не запустится. В 27d:

- 3 выходных frame buffer вместо 16, 3 input slots вместо 8;
- GPU/frame/input буферы мапятся с защитой `0x32`, как в эталонном
  VideoDec2-рантайме (shared и compute queue — `0x33`);
- в лог добавлены размер пула direct memory, размеры `gpu/shared/frame` от
  `QueryDecoderMemoryInfo` и отдельные строки перед каждой аллокацией;
- после первой ошибки открытия декодера больше нет повторов дважды в секунду:
  поток прекращает запрашивать keyframe у native-ветки до следующего сеанса.

Для браузера лог 27c показал: preview и MSE-видео поступают, но страница
всегда добавляла `audio/mp4` SourceBuffer. Проверка в headless Chromium
воспроизводит зависание `video.play()`, если в audio SourceBuffer нет
медиаданных; вариант только с видео на той же странице (mock-сервер,
`noaudio=1`) проигрывается. В 27d:

- сервер сообщает реальную готовность аудио (`info.audio`) только после
  первого Opus-фрагмента, а не всегда `true`;
- страница ждёт аудио до 1,5 с после готовности видео; если аудио нет —
  запускает video-only, не создавая пустой audio SourceBuffer;
- если аудиопоток всё-таки оборвался, audio SourceBuffer удаляется, чтобы
  видео не блокировалось;
- в overlay добавлена кнопка **Watch without sound**, которая перезапускает
  просмотр с `noaudio=1` (на случай, если audio-track мешает конкретному
  браузеру).

## Логи 27d: direct memory подтверждён, затем UDP IP discovery

27d подтвердил обе гипотезы по памяти:

```text
[native] direct memory pool=0 KiB
[native] decoder memory: cpu=45395 KiB gpu=112340 KiB shared=11889 KiB frame=3268 KiB
[native] allocating decoder gpu 112340 KiB
[native] direct memory 112352 KiB type 12: allocate 0x80020023
```

То есть 112 352 KiB — это именно GPU-workspace 1080p H.264, а не наши
frame buffer'ы. `sceKernelGetDirectMemorySize()` в payload-процессе
возвращает 0; уменьшение очередей не решает проблему. Нативный PiP в таком
процессе потребует другого источника direct memory/другой архитектуры, а не
только уменьшения буферов.

После первого успешного watch-сеанса следующие три браузерных сеанса
завершились так:

```text
[rtp] UDP ready -> <ip>:50021 ...
[rtp] IP discovery timed out
[watch] session ended (error): UDP IP discovery failed
```

Первый IP discovery в том же процессе прошёл. Причины могут быть в
UDP/NAT/SFU или в том, что старый voice-сеанс не был корректно закрыт.
В 27e:

- IP discovery теперь отправляет запросы примерно раз в секунду в течение
  6 секунд, вычитывает все пришедшие UDP-пакеты (а не один на попытку) и
  логирует неожиданные пакеты;
- при неудаче открывается **новый UDP-сокет** и IP discovery повторяется ещё
  до 6 секунд; в лог пишется локальный UDP-порт;
- на этапе IP discovery сокет только `bind()`-ится, но не `connect()`-ится:
  запрос уходит через `sendto`, ответ принимается `recvfrom` даже с другого
  порта; только после успешного discovery сокет подключается к SFU для
  media. Раньше connected-UDP молча отбрасывал такой ответ;
- WebSocket при завершении watch отправляет нормальный Close frame
  (код 1000), чтобы SFU быстрее освободил старый voice-сеанс;
- таймаут SESSION_DESCRIPTION увеличен с 15 до 20 секунд (с учётом ретраев);
- на странице ошибки просмотра появилась кнопка **Try again**.

## Что проверено

- Полная сборка payload: `bash src/build_payload.sh` → `out/ps5-discord-ng.elf` `26.12.27e (90978b2)`, 7 089 272 байта (лог: `out/build-27e.log`).
- `probes/rtp_selftest.c`: 4 сценария (AES/XChaCha, CSRC, extension) — **OK**.
- `probes/rtp_discovery_selftest.c`: локальный UDP-пир роняет первый запрос, шлёт мусорные датаграммы и отвечает на повтор **с другого порта** — **OK** (проверены ретрай, drain, unconnected-приём и разбор ответа).
- `probes/mp4_selftest.c` + `ffprobe`: H.264 Main/High и Opus-in-MP4, 60 fps, валидные потоки — **OK**.
- Headless Chrome (Chromium) на странице `web/watch.html` с mock-сервером: MSE-плеер собирает init и фрагменты, видео декодируется; проверка проводилась на синтетическом fMP4. Базовый MSE-путь исправен.
- Headless Chrome, страница `web/watch.html` с `noaudio=1` и mock-сервером: видео-only реально проигрывается (`data-time` растёт, затем корректно приходит `Stream ended`).
- Headless Chrome: при добавленном audio SourceBuffer без медиаданных `video.play()` остаётся в ожидании (видео стоит на `currentTime=0`, `readyState=1`). Это воспроизводимая причина «бесконечной загрузки» на тихом/битом аудиопотоке.
- Headless Chrome в этом окружении не стартует даже эталонный audio-only Opus/AAC (нет audio-выхода), поэтому живой звук в браузере нужно проверять на реальном Chrome/Edge; сам Opus-in-MP4 контейнер проверен `ffprobe`.
- Проверка ABI `libSceVideodec2` по независимым реализациям: размеры и смещения `VdecConfig`/`VdecMemory`/`VdecInput`/`VdecOutput` совпадают.
- Отдельно проверено по спецификации DAVE: для H.264 **non-VCL NAL (SPS/PPS) остаются открытыми**, поэтому извлекать SPS/PPS до DAVE-decrypt корректно; это не является ошибкой текущего кода.

## Что осталось (не исправлено, требует решения/проверки)

1. **Нет приёма RTX/NACK и буферизации переупорядоченных пакетов.** Сейчас любая потеря или перестановка RTP-пакета помечает кадр как повреждённый и заставляет ждать следующий keyframe; NACK и обработка RTX-пакетов не реализованы. На стабильном LAN это не мешает после устранения основных багов, но на Wi-Fi это главный оставшийся источник фризов/чёрного видео. Это следующий приоритет для надёжности просмотра.
2. **Пауза и смена RTP-сервера не применяются к уже идущему watch.** `STREAM_UPDATE paused` зеркалируется и логируется, но viewer не ставит таймеры на паузу; при `STREAM_SERVER_UPDATE` с новым endpoint/пустым endpoint текущий UDP-сеанс не переподключается. Watch может умереть по 20-секундному watchdog при паузе стримера.
3. **Нет fallback при неготовом daemon bridge.** Если Game Base voice принадлежит демону, а cave ещё не установлен, watch ждёт до 15 с и завершается с «Voice bridge warming up». Прямой fallback через gateway payload не реализован.
4. **Gating готовности gateway не сбрасывается при обрыве/4004.** Для нативного клиента может быть передан старый токен до переустановки cave; флаг `gw_ready` не привязан к поколению токена.
5. **A/V-тайминги упрощены:** RTP timestamp используется как DTS (нет B-frame compensation), длительность первого видеофрагмента по умолчанию 3000 тиков (при 60 fps это 33 мс), длительность Opus жёстко 960 сэмплов. Для типичных Discord-потоков без B-frame это работает, но не является универсальным.
6. **Нативный декодер:** VideoDec2 в payload-процессе по-прежнему недоступен (`direct memory pool=0`, GPU-workspace 112340 KiB, ошибка `0x80020023`). В 27f–27j для этого случая добавлен программный Edge264; аппаратный путь остался для процессов с direct memory ≥128 MiB. Производительность Edge264 на PS5 и возможные ошибки декодирования ещё требуют реального лога.
7. **MP4-писатель:** ошибки `realloc` не имеют «липкого» флага ошибки; при OOM возможен частично записанный init. Нет обновления init при смене SPS/разрешения на лету.
8. **Множественные стримы одновременно не поддерживаются** (Discord допускает несколько watch): API/очереди/UI рассчитаны на один активный watch.
9. **Кодек:** просмотрщик предлагает только H.264; AV1/H.265 не поддерживаются. Для большинства Go Live-источников SFU переключит отправителя на H.264, но это не универсально.
10. **Собственный Go Live-отправитель не добавляет RTP header extensions** (transport-wide seq id 5, playout delay id 6, screen content id 7, RID id 11), которые используют Discord-клиенты/Yapfast. Если ваш стрим принимается на сервере и сейчас, это не блокер; если официальный клиент не видит ваш стрим — это следующий кандидат на проверку.
11. **Мелочи:** возможные короткие записи в `send_http` при переполнении вызывающего буфера; `stream_jpeg` при нечётной ширине может выйти за chroma-строку; часть probe-скриптов использует фиксированные длительности.
12. **Нет live-проверки на PS5.** Для подтверждения нужен лог `discord-ng.log` с реального запуска.

## Что проверить на консоли

1. **Полностью перезагрузить PS5** (не только «Reload PS5 UI»): cave имеет новый layout `DSCNGDD2`. Если в логе есть `previous payload layout — full reboot required`, значит старый cave ещё жив и нужна перезагрузка.
2. Запустить именно новый ELF версии **26.12.27j**, дождаться `READY`/`Go Live gateway READY`, войти в голосовой канал Game Base.
   На консоли с direct memory 0 в начале лога должны быть строки
   `[native] direct memory pool=0 KiB` и
   `[native] software H.264 decoder (edge264) selected; module207=...`.
   Строк `initializing AGC before VideoDec2`/`videodec compute memory query`
   быть не должно. При старте watch ожидается
   `[native] software H.264 decoder ready (edge264, 4 threads)`.
   Если в логе `[native] ... native watch disabled`, нативный путь отключён
   (например, файлом `disable_native_watch`) и остаётся только браузер.
3. Сначала проверить нативный путь: Game Base → Discord → **Go Live & Streams**
   → **Watch: Name**, подождать несколько секунд. Браузер для этого не нужен.
   В **Voice Overlay → Stream Window Size** проверить **Full Screen** и затем
   **Large** (PiP); переключение должно менять размер картинки на PS5-экране.
   В том же меню Go Live при активном просмотре не должно быть пункта
   `Watch: <этот же стрим>`; должны остаться `Stop watching` и стримы других
   участников.
   Если картинки нет, в логах искать строки `software H.264 decoder`,
   `[native] edge264 ...` и `[watch] video ...`; дополнительно можно открыть
   `http://<ps5-ip>:8099/` → **Watch streams** для полноэкранной диагностики.
   В браузере страница сама выберет вариант со звуком или video-only; при
   проблеме нажать **Watch without sound**. Если появилась ошибка
   **Cannot watch**, нажать **Try again**; при `UDP IP discovery failed`
   повторить после небольшой паузы.
4. В `discord-ng.log` искать строки:
   - `[watch] voice READY ...`
   - `[watch] SESSION_DESCRIPTION mode=... dave_v=...`
   - `[watch] DAVE group=...`
   - `[gw] STREAM_CREATE ...`
   - `[watch] OP12 video_ssrc=...`
   - `[dave] ...`
   - `[native] software H.264 decoder ready (edge264, 4 threads)` (27j на
     консоли с direct memory 0; на аппаратном пути — логи AGC/VideoDec2)
   - `[native] edge264 input WxH idr=...` (разрешение первого AU сессии)
   - `[native] PS5 decoder is feeding the PiP ...`
   - `[pip] serving first JPEG over HTTP ...`
   - `[pip] HTTP JPEG frames=... avg_fps=...` (средняя частота кадров,
     реально запрошенных PiP-окном; это оценка доставляемых кадров)
   - `[native] edge264 frame 1/2/3: ... yavg=...` (yavg около 16 — почти
     чёрный кадр; нормальное видео обычно заметно выше)
   - отсутствие/наличие `[native] H.264 queue overflow; waiting for keyframe`
   При ошибке — последнюю строку `[watch] ...` и `[gw] STREAM_DELETE ...` из лога.
5. Если чёрное видео осталось, в первую очередь смотреть, есть ли `OP12 video_ssrc` и `DAVE group`, и какие `SESSION_DESCRIPTION`/`STREAM_DELETE` пришли от Discord. Для 27j отдельно проверить `[pip] serving first JPEG over HTTP`, `[pip] HTTP JPEG frames=... avg_fps=...`, `[native] edge264 frame ... yavg` и `[native] H.264 queue overflow`; если HTTP-запросов картинки нет — проблема в RN Image/оверлее, если yavg низкий — в декодировании кадра, если идут queue overflow без `PS5 decoder is feeding` — декодер не успевает или завис.
6. Если новый билд снова уронит панель, в конце лога искать `FATAL SIGNAL: SIGSEGV/SIGABRT/...`. Если такой строки нет, пришлите последние 30 строк лога и время, когда перестала отвечать панель.
7. Если хочется гарантированно исключить нативный декодер: создать пустой файл
   `/data/discord-ng/disable_native_watch` и перезапустить payload. Тогда
   использоваться будет только браузерный просмотр (и JPEG-релей PiP), включая
   программный Edge264.
8. Защита `native_watch.pending`/`disable_native_watch` относится к
   аппаратному AGC/VideoDec2. На консоли с direct memory 0 в 27j этот путь
   вообще не вызывается, поэтому программный декодер не должен блокироваться
   старым guard-файлом: stale `native_watch.pending` при выборе Edge264
   удаляется. Явный `disable_native_watch` по-прежнему отключает и софт, и
   железо.
9. На аппаратном пути в логе остаются строки `[native] direct memory
   pool=...`, `[native] decoder memory: cpu=... gpu=... shared=... frame=...`
   и `[native] allocating decoder gpu/shared/frame buffers/input slots`.
   На программном пути искать `[native] software H.264 decoder ready` и
   `[native] edge264 ...`; строк memory/gpu там не будет.
10. При `UDP IP discovery failed` в логе искать строки `[rtp] UDP ready ...
    local=...`, `[rtp] IP discovery ignored UDP packet ...` и
    `[rtp] IP discovery socket error ...`. Если одновременно Discord-демон
    пишет `Reconnection started`/`Transport failed to send packet`, проблема
    скорее в UDP/NAT/сети, а не в протоколе watch.

## Изменённые файлы

Основные: `stream/stream_rtp.c/.h`, `stream/stream_view.cpp`, `stream/stream_gw.cpp`, `caves/discord_cave.c`, `caves/shellui_cave.c`, `src/main.c`, `src/hermes_ui.c`, `stream/stream_http.c`, `stream/stream_mp4.c`, `stream/stream_native.cpp`, `web/watch.html`, `src/build_payload.sh`, `probes/rtp_selftest.c`.

Отчёт намеренно отделяет подтверждённые исправления от гипотез и ограничений: после этих изменений сборка готова к проверке на PS5, но без вашего реального лога/аккаунта нельзя гарантировать, что не осталось серверного или сетевого фактора.
