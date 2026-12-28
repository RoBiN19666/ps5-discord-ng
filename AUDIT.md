# Аудит ps5-discord-ng (ветка с просмотром стримов)

Дата: 28.12.2026
База: `beba7ba` (upstream `main`), merge `3b58896` + изменения 29l; версия `26.12.29l`.
Фокус: почему не работает просмотр Go Live друзей; дополнительно проверен весь изменённый код и связанные подсистемы.

> Проверка выполнялась по исходникам, на хосте в WSL и на синтетических медиафайлах. Реального запуска на PS5 с Discord-аккаунтом не было, поэтому live-поведение Discord нельзя считать доказанным. Ниже отдельно отмечено, что проверено инструментами, а что требует проверки на консоли.

## 28p–29c: уведомления, self-viewer, FPS и меню

- **29d–29g:** HBC-дамп подтвердил встроенные типы `ActionCardDiscordInfo` /
  `ActionCardScreenShare`; временный дамп удалён. Для `Open Discord` теперь
  передаются `discordChannelId`/`discordVoiceChatChannelId` (без них карточка
  открывалась с ошибкой загрузки). Браузерный video-only поток стартует сам:
  раньше страница показывала «Tap to play»/«Buffering…» до нажатия.
  `[http] watch` для notification-Watch по-прежнему запускает нативный просмотр;
  сам браузер может остаться (LncUtil app id NPXS40169 = -1), поэтому его
  закрывают вручную.
- **29h:** после ShellUI-only reload из web-панели (21:56 в логе) prelude
  `NPXS40297` (Voice Overlay/PiP) не переустановился, хотя Watch шёл и кадры в
  PiP подавались (`[native] PS5 decoder is feeding the PiP`). Причина — reload
  переустановил только `NPXS40036`; PiP-приложение загрузилось до установки
  hook. Кнопки **Reload PS5 UI** убраны из web-панели; для обновлений нужен
  полный ребут. Это устраняет найденную регрессию, но не делает ShellUI-only
reload безопасным.

- **29i:** вместо двух ползунков pan в веб-панели показывается серый макет
  экрана PS5 (16:9) с зелёной рамкой видимой области; рамку можно
  перетаскивать мышью/пальцем, X/Y и размер рамки пересчитываются из
  `pip_zoom` и `pip_pan_x/y`. Диапазон pan ограничен `±(zoom-100)` в web,
  `/api/overlay`, `overlay.cfg` и native prelude, чтобы при 100–200% не
  выезжать за пределы изображения. Reset view возвращает 100% и 0/0.

- **29j:** убраны **Stream volume** и **Mute stream** из веб-панели и
  **Volume** / **Mute: On/Off** из нативного меню **Stream viewing**: в
  проверенных стримах аудио-пакеты не приходили (`apkts=0`), поэтому настройки
  ничего не меняли. Серверные поля volume/muted оставлены для локальных
  элементов браузерного плеера и совместимости API.

- **29k:** PS-кнопка не скрывала Full Screen при запуске стрима прямо из
  уведомления: action-card prelude `NPXS40036` не загружался, поэтому
  AppState-сигнал `ac appstate` отсутствовал, а `sceSystemServiceGetStatus`
  на Home возвращал `isSystemUiOverlaid=0`. В `presence_system_ui_overlaid`
  добавлен fallback `sceShellCoreUtilIsImposeScreenOverlaid()==1`; в логе
  `[ui64] impose=1` уже переключался при нажатиях PS. После 29k Full Screen
  должен скрываться при открытии Control Center и без открытия Discord-карточки.

- **29l:** короткие интерфейсные звуки join/leave/stream_start/stream_end
  удалены: на консоли они не работали; плеер `stream_sfx.cpp`, PCM-ассеты,
  `/api/sfx/test`, пункт **Interface Sounds** / **Sounds** и тестовая кнопка
  убраны. Уведомления и встроенная иконка Discord сохранены; поле `sfx` в
  `overlay.cfg` оставлено для совместимости формата.

- Нативная попытка 28e–29b через `psgm:play?id=NPXS40036/40003` и
  `ActionCardLink → ActionCardScreenShare` не открыла карточку на прошивке;
  пользователь видел «приложение не найдено»/неудачу. В 29c Watch снова идёт
  через рабочий HTTP-переход `/api/notify/watch`, который запускает нативный
  просмотр; страница пытается закрыться, но PS5 browser игнорирует
  `window.close()`, а `sceLncUtilGetAppId("NPXS40169")` возвращает -1, поэтому
  автоматически закрыть браузер через LncUtil не удалось.
- Для self-viewer подсчёта расширена native bridge cave (поле
  `self_viewer_count`, STREAM_UPDATE viewer_ids). После ребута 29b в логе
  появились `[bridge] self STREAM_UPDATE seen seq=2 viewers=0 viewer_ids=2`,
  но при подключении второго участника новые viewer_ids не пришли. В тесте
  звонка с двумя участниками счётчик остался 0; это ограничение событий
  Discord/PS5 для call-стрима, не UI-таймер. Подпись `(your stream)` убрана
  в 29b; сам показ нулевого счётчика пока оставлен.
- 10 FPS для native PiP/full включается маркером `/data/discord-ng/pip_fps`
  (значение 10; по умолчанию 5). Прежние высокие частоты откатывались после
  нестабильности ShellUI; 28a убрала коррелировавший заголовок PiP.
- В 29c убран Zoom из меню захода на стрим; зум/панорама остались в
  веб-панели. Для full-screen просмотра нативный оверлей не принимает ввод
  геймпада, поэтому управлять зумом/панорамой можно только с телефона/ПК через
  веб-панель.
- При просмотре чужого стрима в логе `native_audio=1, audio=1`, но
  `apkts=0` — в самом потоке не было аудио-пакетов; это не настройка
  выключенного звука на PS5.

## 28k–28o: панорама в web, безопасный reload и запуск overlay

**28k** добавил кнопки Zoom/Pan в Stream Viewing, из-за чего `PRELUDE_AC`
вырос до 21901 B, а `PRELUDE_OV` сдвинулся на 0x7000. После загрузки во
время Tricky Towers автоматический перезапуск ShellUI выполнился, но новый
ShellUI не поднялся — консоль осталась с чёрным экраном и потребовала
полного ребута. Это подтвердило, что авто-перезапуск ShellUI нельзя
оставлять включённым в обновлении prelude.

**28l** вернул AC prelude к 19954 B и layout 0x6000, оставив панораму только
в web-панели. **28m** сделал автоперезапуск ShellUI opt-in: по умолчанию он
не выполняется, нужен маркер `/data/discord-ng/auto_reload_ui`. Ручной
`POST /api/reload_shellui` на 28m отработал штатно (pid 59 -> 97),
`Reinstalled into SceShellUI pid 97 OK`. **28n** добавляет native endpoint
`/api/overlay/launch` (`sceShellCoreUtilLaunchByUri` с
`psgm:play?id=NPXS40297`), но без активного голосового overlay приложение
NPXS40297 не загрузилось и prelude не запросило: launch rc=0, патча
`NPXS40297`/`ov prelude` в логе нет.

**28o** добавляет диагностические `/api/overlay/launch` и
`/api/notify/testlaunch` (создаёт watch-token и вызывает
`psgm:play?id=NPXS40036&dng_t=...&dng_mode=...`). Проверка на 28o:
launch вернул rc=0, но action-cards prelude не загрузился: в логе нет
`NPXS40036`/`nm link`/`ac appstate`, `system_ui` остался false. Прямой
`psgm:play` launch сам по себе не открыл Control Center в этом состоянии;
для проверки нужен реальный notification action или живой голосовой
контекст. Это не доказывает, что notification action не работает, но и не
подтверждает автозапуск.

Проверено на 28o:

- `pip_pan_x/pip_pan_y` сохраняются в overlay config, отдаются в
  `/api/overlay`; POST принимает отрицательные значения и клампит -100..100;
- web-панель содержит X/Y-ползунки и **Reset view**, `check_js` проходит
  (panel JS 18838 B);
- `node scripts/check_js.mjs` — 5 embedded JS OK; `notify_json_selftest` ok;
- сборка 28o: `OK -> out/ps5-discord-ng.elf (8401288 bytes)`, версия
  `26.12.28o`.

Не проверено: фактическое движение изображения в overlay (NPXS40297 не
загружен без голосового участника/стрима), PS-меню поверх реального Full
Screen, нативной автозапуск Watch после уведомления. F6/F12 остаются
частично закрытыми: изоляции Edge264 в отдельном процессе и fuzz-стабильности
декодера по-прежнему нет.

## 28j: Control Center AppState и нативная Linking

После 28i удалось получить рабочий признак открытого PS-меню:

- action-cards app (Control Center) prelude логирует `RN.AppState`;
- при открытом PS-меню action-cards app `active`, после закрытия —
  `background/inactive`;
- `/api/clientlog` разбирает `ac appstate ...` в `g_ac_app_active`;
  `/api/overlay` и `/api/pip?meta` при `g_ac_app_active` отдают
  `system_ui=true`. Live-проверка: при открытом PS-меню API вернул
  `system_ui=true`, после закрытия — `false`.
- Это должно скрывать full при открытом Control Center даже без pad.

Также в action-cards prelude найден React Native deep-link модуль:
`VshNMApplicationLinkingPSModule` (`linking source cache`). При открытии
меню вручную initial URL был `other`; для Watch-кнопки уведомления ещё
нужен live-стрим или тестовый notification, чтобы проверить, приходит ли
`dng_t`/`dng_mode` и запускается ли просмотр без браузера.

Ограничения:

- NPXS40297 overlay app не загрузился ни после ShellUI reload, ни при
  запуске Tricky Towers; тестовый full-кадр не отобразился. Нужен
  активный участник/стрим или отдельный запуск overlay-приложения;
- pad из payload недоступен (user service ошибка), `GetAppTitleId` для
  0x2007/0x6007 возвращает ошибку, `sceSystemServiceReceiveEvent` —
  ошибку; LncUtil-путь перезапуска Control Center не подтверждён;
- `ui64` status остаётся 0x20010, AppState самого overlay-приложения —
  inactive; для PS-меню используется именно AppState Control Center.

В 28j добавлены: AC AppState-логи и серверный разбор, endpoint
`/api/actioncards/restart` (отказывается, если title не подтверждён),
diagnostic-логи LncUtil/PSButton.

Сборка 28j: `OK -> out/ps5-discord-ng.elf (8401024 bytes)`, версия
`26.12.28j`; `check_js` и `notify_json_selftest` прошли.

## 28h: PS-button events и фактическая проверка AppState/UI-status

Live-проверка 28g после ребута:

- `sceUserServiceGetInitialUser` по-прежнему возвращает ошибку
  (`rc=-2137784316`, user=-1), а `scePadOpen` не открывается ни для
  0..7, ни для `0x10000000..0x10000007`; значит, из payload-процесса
  обычный pad-ввод недоступен;
- ручной **Reload PS5 UI** через `/api/reload_shellui` сработал:
  новый ShellUI pid=108, `DYNAMICALLY PATCHED NPXS40297`,
  `[client] ov prelude`, AppState-лог появился; авто-перезапуск при
  загрузке 28f ранее не завершился;
- AppState у overlay-приложения: `uninitialized -> active -> inactive`
  и дальше остаётся inactive; на нажатие PS новых событий нет;
- `[ui64]` status=0x20010 (далее 0x20011/0x20000 только при перезапуске
  ShellUI), impose=1/ошибка; при открытом PS-меню изменений нет;
- action-cards app prelude после ручного reload не загрузился
  (`DYNAMICALLY PATCHED NPXS40036`/`[client] nm link` отсутствуют),
  поэтому LinkingManager и нативный Watch пока не проверены;
- из-за недоступного pad и неработающих описанных сигналов PS-меню
  по-прежнему может перекрываться full-screen.

В 28h добавлен зонд `sceSystemServiceReceiveEvent`: если система отдаёт
события PS-кнопки (типы `0x20000001`/`0x20000002`), `pad_monitor`
логирует `[psbtn]` и переключает меню-флаг по первому типу. Это
единственный оставшийся системный путь без pad-доступа; live-проверка
требует загрузки 28h и нажатия PS.

Сборка 28h: `OK -> out/ps5-discord-ng.elf (8400432 bytes)`, версия
`26.12.28h`; `check_js` и `notify_json_selftest` прошли.

## 28f/28g: пад-ввод, LinkingManager и UI-status зонды

Первая live-проверка 28e/28f показала:

- `sceUserServiceGetInitialUser` из payload возвращает ошибку
  (`rc=-2137784316`, user=-1), поэтому `scePadOpen(0..7)` не открывает
  контроллер;
- PS5 user id из user service — `0x10000000`-диапазон, а не 0..7;
- в action-cards app нет `RN.Linking` (`[client] linking unavailable`),
  поэтому нативный Watch-путь 28e не мог прочитать deep link;
- после 28f автоперезапуск ShellUI **не завершился**:
  `Executed coalesced SceShellUI restart (pid=184)` записан, но
  `SceShellUI reloaded`/`Reinstalled` не появились; вероятно, нужен
  ребут консоли;
- NPXS40297 overlay HBC не был patch-нут в этой сессии (приложение уже
  работало со старой JS-версией); новые изменения overlay-JS без
  перезапуска/ребута не применяются.

В 28g:

- `pad_monitor` дополнительно перебирает user id
  `0x10000000 + 0..7`; логирует init/initial-user/pad-open и начинает
  опрос через 10 с после запуска, чтобы не мешать coalesced-перезапуску
  ShellUI;
- добавлены зонды `sceShellCoreUtilGetUIStatus` и
  `sceShellCoreUtilIsImposeScreenOverlaid` (`[ui64]`), чтобы проверить,
  можно ли использовать UI-status как признак открытого Control Center;
- `system_ui` в `/api/overlay` и `/api/pip?meta` теперь принудительно
  равен 1, пока `pad_monitor_ps_menu_open()` считает меню открытым. Это
  позволяет **старому** overlay-JS прятать full по PS-кнопке без его
  перезагрузки;
- в PRELUDE_AC добавлен поиск `RN.Linking`, `NativeModules.LinkingManager`,
  webpack-cache и slot-модулей с `getInitialURL`/`addEventListener`,
  плюс `NativeEventEmitter`/`DeviceEventEmitter` для события `url`.
  Диагностика пишет только факт/режим, без токена;
- `DngStream` (28e) уже в action-cards prelude; меню Voice Overlay
  сокращено до голосовых настроек.

Ещё не проверено live:

- откроется ли pad при user id `0x10000000..` из payload-процесса;
- появится ли `LinkingManager` в action-cards app и придёт ли deep link
  с `dng_t`/`dng_mode`;
- стартует ли Watch после нажатия в уведомлении без браузера;
- меняется ли `[ui64]` при нажатии PS;
- применение нового overlay-JS: в этой сессии NPXS40297 не
  перезагрузился, требуется ребут/перезапуск overlay-приложения.

Сборка 28g: `OK -> out/ps5-discord-ng.elf (8400320 bytes)`, версия
`26.12.28g`; `check_js` и `notify_json_selftest` прошли.

## 28e: PS-меню поверх full, нативные Watch-кнопки, отдельное меню стрима

Пользователь проверил 28d и сообщил:

- Full Screen закрывает меню PS5; кнопкой PS меню не открывается над стримом,
  и full нельзя закрыть;
- Watch/Watch in PiP в уведомлении всё ещё открывают браузер;
- настройки стрима находятся в Voice Overlay; кнопки меню не помещаются;
- нужен полноценный зум/панорамирование в открытом full-screen.

В 28e:

- **PS-меню:** добавлен `src/pad_monitor.c` (read-only `scePadRead`). Он ловит
  физическую кнопку PS (bit `0x10000`) и публикует счётчик в
  `/api/overlay` и `/api/pip?meta` как `pad_ps_seq`. `DngPipWindow` на
  каждом нажатии PS инвертирует локальное состояние и скрывает full на
  время меню; повторное нажатие PS возвращает full. Это не зависит от
  `isSystemUiOverlaid`, который на Home не срабатывал.
- **Настройки стрима:** создан отдельный **Stream Viewing** CTA/меню
  (`DngStream`) с Window, Size, Zoom, Corner, Volume, Mute и Stop watching.
  Stream-пункты убраны из Voice Overlay; подписи в меню сокращены
  (`Overlay`, `Self`, `Chat`, `Sounds`, `Quality`, `Home`, `Clips`, ...).
  В веб-панели остался тот же набор настроек.
- **Уведомления:** Watch stream/Watch in PiP теперь используют
  `psgm:play?id=NPXS40036&dng_t=<token>&dng_mode=full|pip` вместо
  `http://127.0.0.1`-ссылки. Инъекция в action-cards app читает
  `RN.Linking` (`getInitialURL`/`url` event) и сама вызывает локальный
  `/api/notify/watch`, поэтому новый путь не открывает браузер.
  `/api/notify/watch` сохранён для старых уведомлений и как fallback.
  Добавлены `/api/notify/resend` и кнопка **Test stream notification** в
  веб-панели, чтобы проверить уведомление без нового стрима.
  Для диагностики добавлен `/api/clientlog`; он пишет факт получения
  Linking/AppState, без токенов.
- **Диагностика AppState:** overlay логирует `RN.AppState` при старте и
  изменениях, чтобы понять, можно ли использовать его как дополнительный
  признак открытого PS-меню.

Ещё не сделано/не проверено на момент сборки:

- физическая кнопка PS может не попадать в `scePadRead` на конкретной
  прошивке; это проверится по `[pad]`/`pad_ps_seq` после загрузки;
- действие `psgm:play` с query и `RN.Linking` ещё не проверено live:
  нужен свежий notification (кнопка Test или новый стрим);
- интерактивное панорамирование/зум в самом full-канале (28e пока
  сохраняет только настройку 100–200% из 28d);
- кнопки Stream Viewing в ряду CTA могут потребовать дополнительной
  подгонки после визуальной проверки.

Сборка 28e: `OK -> out/ps5-discord-ng.elf (8400064 bytes)`, версия
`26.12.28e`; `check_js` и `notify_json_selftest` прошли.

## 28d: Full Screen без обрезки + зум

Пользователь уточнил: в Full Screen не нужно обрезать края; допустимы
чёрные полосы, но нужна возможность зума.

- Full Screen в 28d снова использует `contain` и чёрный фон. При 100% кадр
  целиком вписан в экран, края не обрезаются; по бокам/сверху остаются
  чёрные полосы, если аспект не совпадает с экраном.
- Добавлена настройка `pip_zoom`: 100 / 110 / 125 / 150 / 175 / 200%.
  С 29c нативный Zoom убран из меню **Stream viewing**; настройка осталась в
  веб-панели **Full screen zoom**. 100% — fit; выше — масштабирование
  `transform:scale` с обрезкой краёв внутри full-screen окна.
- Зум применяется только в Full Screen; Small/Medium/Large остаются
  aspect-fit окнами без обрезки. Значение сохраняется в `overlay.cfg`
  (11-е поле; старые 10-полевые конфиги читаются с дефолтом 100).
- API `/api/overlay` теперь отдаёт `pip_zoom`; `POST` принимает `pip_zoom`
  с ограничением 100–200.

Сборка 28d: `OK -> out/ps5-discord-ng.elf (8399320 bytes)`, версия
`26.12.28d`; `check_js` и `notify_json_selftest` прошли.

Live-проверка 28d:

- 28d загружен, автоперезапуск ShellUI установил новый prelude
  (`SceShellUI reloaded (new pid=171)`, `Reinstalled into SceShellUI pid 171`).
- После прогрева стрим 1152×720 пошёл в Full Screen, `/api/pip?meta` вернул
  `1152×720`, `pip_active=true`, `native_pip=true`; ShellUI стабилен.
- `/api/overlay?pip_zoom=125` вернул `pip_zoom=125`, значение записалось
  в `overlay.cfg` (последнее поле), затем восстановлено на `100`.
  Визуальная проверка fit-полос и zoom — за пользователем.

## 28c: Full Screen, мигание PiP и кнопки в уведомлении стрима

Пользователь проверил 28a и сообщил:

- **Full Screen ничего не делает**: окно остаётся Large в углу. Причина:
  `full=wantFull&&sysKnown&&sysSeen&&!sysOver`; `system_ui_seen` остаётся
  false до первого открытия Game Base/Control Center, поэтому full
  навсегда откатывался в Large. В 28c условие `sysSeen` убрано;
  full включается, когда `system_ui_known && !system_ui_overlaid`. При
  нажатии PS статус system UI по-прежнему скрывает full.
- **Full Screen должен быть на весь экран**: в 28c он снова занимает весь
  экран, картинка `cover` (при отличии аспекта обрезает края, без полос),
  а не aspect-fit-окно. Голосовой overlay Discord теперь рисуется поверх
  потока (`zIndex=20`), чтобы интерфейс не пропадал под full.
- **Окно стрима иногда исчезало и возвращалось при подлагивании**:
  `PIP_FRESH_MS` был 3 с, а watch закрывается только через 5 с без видео;
  при коротком лаге окно успевало скрыться. В 28c свежесть PiP поднята до
  **6 с**.
- **Уведомление Watch открывало браузер и запускало не full, а текущий
  PiP**; отдельной кнопки для PiP не было. В 28c:
  - добавлены две one-shot ссылки/кнопки: **Watch stream** (`mode=full`) и
    **Watch in PiP** (`mode=pip`);
  - `/api/notify/watch` перед запуском выставляет `pip_size=full` или
    `small` и `pip_enabled=1`, затем стартует native-просмотр;
  - страница-трамплин сама вызывает `window.close()` через 1,5 с (если
    браузер разрешит), кнопка Close остаётся.

Ограничение: нативный notification API даёт только DeepLink/ActionCardLink;
DeepLink на локальный URL открывает браузер как транспорт. Убрать браузер
полностью без отдельного зарегистрированного URI-обработчика/приложения
нельзя; теперь он запускает нужный режим и сам закрывается.

Live-проверка 28c:

- 28c загружен, автоперезапуск ShellUI установил новый prelude
  (`SceShellUI reloaded (new pid=150)`, `Reinstalled into SceShellUI pid 150`).
- Первый watch после рестарта не получил ответа Discord; повторный прошёл:
  стрим 768×480, Edge264, `pip_size=full`. `/api/pip?meta=1` вернул
  `width=1152,height=720`, то есть в Full Screen теперь реально
  используется full-размер, а не fallback Large (иначе было бы 576×360).
  `pip_active=true`, `native_pip=true`, ShellUI стабилен.
- Визуальное подтверждение full-screen и z-order голосового overlay —
  за пользователем.
- Кнопки уведомления Watch/PiP live ещё не проверялись: токен и
  уведомление создаются только при новом старте стрима; JSON-тест
  `notify_json_selftest` подтвердил три действия и URL с `mode=full/pip`.
- Увеличение `PIP_FRESH_MS` до 6 с не проверялось отдельным лагом; это
  устраняет окно скрытия 3–5 с, но не бесконечный обрыв.

- Сборка 28c: `OK -> out/ps5-discord-ng.elf (8399288 bytes)`, версия
  `26.12.28c`.

## 28b: PiP без чёрных полос — окно по соотношению сторон стрима

Пользователь заметил чёрные полосы у PiP-окна. Причина: и JPEG, и
box в оверлее были жёстко 16:9
(`pip_jpeg_dimensions`: 320×180 / 480×270 / 640×360 / 1280×720,
`psz` в `DngPipWindow`), а стрим шёл 1152×720 (16:10), поэтому
`stream_yuv420_jpeg()` дорисовывал чёрные поля в сам JPEG.

В 28b:

- `pip_jpeg_dimensions()` теперь вписывает **исходное соотношение сторон**
  стрима в выбранный предел (для 1152×720: small 288×180, medium 432×270,
  large 576×360, full 1152×720);
- `stream_pip` парсит размеры JPEG и отдаёт `width`/`height` в
  `/api/pip?meta=1`;
- `DngPipWindow` пересчитывает размер окна по этому соотношению; для
  small/medium/large окно вписывается в прежний предел, для Full Screen —
  вписывается в экран и центрируется, а не растягивается в 16:9 с полосами
  (если `RN.Dimensions` недоступны, остаётся fallback `cover`);
- браузерный **Show on PS5** больше не рисует `640×360` с чёрными полями:
  canvas-кадр тоже принимает соотношение сторон видео;
- если payload обновил PRELUDE_AC/PRELUDE_OV в уже установленном hook,
  `hermes_ui_was_updated()` теперь ставит coalesced-перезапуск SceShellUI.
  Это устраняет ситуацию 28a, когда новый overlay-JS не применялся до
  падения/ручного **Reload PS5 UI**.

Компромисс 28b для Full Screen (aspect-fit с фоном по краям) в 28c заменён:
пользователь ожидает настоящий full screen, поэтому теперь Full Screen
заполняет экран с `cover`-обрезкой по краям, а windowed-размеры остаются
aspect-fit.

Live-проверка 28b:

- 28b загружен; автоперезапуск ShellUI сработал
  (`Updated Hermes UI prelude — queued coalesced SceShellUI restart`,
  `SceShellUI reloaded (new pid=145)`, новый prelude установлен).
- После перезапуска первый watch не получил ответа от Discord (bridge ещё
  прогревался/стрим перезапускался), следующий watch прошёл:
  1152×720, Edge264, `pip_active=true`, `native_pip=true`.
- `/api/pip?meta=1` для режима **large** вернул `width=576, height=360`
  (16:10), то есть JPEG больше не содержит 16:9-полей; окно large
  пересчитывается в те же 576×360.
- Синтетический кадр 640×400 через `/api/pip/upload` также вернул
  `width=640,height=400` и `pip_active=true`.
- Визуальное подтверждение отсутствия полос — за пользователем; в логах
  ShellUI после нового prelude стабилен.

- Сборка 28b: `OK -> out/ps5-discord-ng.elf (8399288 bytes)`, версия
  `26.12.28b`.

## 28a: PiP LIVE-заголовок как причина крашей SceShellUI

27z всё-таки дал живой PiP: на стриме `robin19666` в call-канале
Edge264 декодировал 1152×720, `[native] PS5 decoder is feeding the PiP`,
`watch/info ready=true`, overlay `pip_active=true`. Но через ~18 секунд
после начала подачи кадров SceShellUI снова упал:

- `[3461.444] SceShellUI crashed/restarted (new pid=133)`;
- `[3487.990] SHELLUI SAFE MODE: disabled native PiP and interactive stream
  notifications (pid=135)`.

Сравнение логов на той же консоли:

- 27n/27o (PiP без LIVE-заголовка): кадры шли ~33 секунды, крашей ShellUI
  нет;
- 27t (лог 20/21) и 27z: ShellUI падает через 16–18 секунд после первого
  кадра PiP, причём всегда на одном и том же интервале.

`git diff 478903d d059955 -- src/hermes_ui.c` показал, что в PiP между
стабильной 27q и крашащей 27s добавились ровно две вещи: `pipName`
state с обновлением имени каждые 200 мс и LIVE-заголовок с `IconPS`/`Text`.
Уведомление проверено отдельно по таймингам: оно уходило за 50–60 секунд до
падения, тогда как PiP всегда давал падение через 16–18 секунд.

В 28a:

- LIVE-заголовок и `pipName`-состояние удалены из `DngPipWindow` (остался
  только старый full-screen hint);
- добавлен диагностический маркер
  `/data/discord-ng/disable_native_notifications`: при его наличии
  `stream_notify_stream_started()` не отправляет нативное уведомление, что
  позволяет отделить уведомление от PiP без пересборки.

Live-проверка 28a:

- 28a загружен, PiP снова включён через `/api/overlay?pip_enabled=1`
  (после safe mode там было `0`).
- Первый watch на 28a (sid=1) начал подавать кадры в 4108.177, но ShellUI
  упал в 4126.985. Это был **ещё старый 27z-JS**: при установке уже
  существующего overlay payload обновил PRELUDE_OV в cave
  (`refreshed PRELUDE_OV (15661 B)`), но не перезапустил ShellUI и не
  переоценил функцию. Только после падения и переустановки в 4131.943
  новый 28a-prelude стал активным.
- Чистый тест после этого (sid=2): watch начат в 4263, Edge264 выдал кадр,
  `PS5 decoder is feeding the PiP` в 4271.210. До 4386+ (более 115 секунд)
  ShellUI **не падал**, `pip_active=true`, `native_pip=true`, watch активен.
  Это подтверждает, что краши давал именно LIVE-заголовок/`pipName`, а не
  Edge264 и не сам JPEG-PiP.
- Замечание для будущих сборок: изменение PRELUDE_AC/PRELUDE_OV применяется
  к работающему ShellUI только после его перезапуска (Web-кнопка
  **Reload PS5 UI** или переустановка после рестарта).
- Новый стрим с **новым** нативным уведомлением в этом чистом тесте не
  проверялся (стрим уже шёл). Маркер
  `disable_native_notifications` готов для A/B, если при следующем новом
  стриме ShellUI снова упадёт.

- Сборка 28a: `OK -> out/ps5-discord-ng.elf (8399088 bytes)`, версия
  `26.12.28a`.

## 27z: Go Live после перезапуска payload — удаление старого self-стрима

После запуска 27y пользователь нажал Go Live. В логе:

- `[http] POST /api/toggle -> start preset=0 rc=0 in_voice=1 gw=1`;
- `[gw] sending OP 18 STREAM_CREATE (guild= chan=<id> bridge=1)`;
- через 15 секунд — `[gw] connect timed out after 15s -> resetting to idle`;
- диагностика bridge в этот момент показывала `sc=2 ssu=1` — в
  SceDiscordDaemon оставался STREAM_CREATE/STREAM_SERVER_UPDATE от
  предыдущего запуска payload. Discord не отвечает на новый STREAM_CREATE,
  пока старый self-стрим не удалён, а новый процесс не знал его ключ.

В 27z:

- ключ self-стрима сохраняется в `/data/discord-ng/pending_stream.key` при
  получении STREAM_CREATE (через gateway и через daemon bridge);
- при STREAM_DELETE self он удаляется;
- при следующем `stream_gw_request_start` ключ читается, и перед новым
  STREAM_CREATE отправляется OP 19 STREAM_DELETE старого стрима (через
  bridge, если bridge готов), затем после паузы — новый STREAM_CREATE.

**Текущее состояние:** старый поток от прерванного 27y-запуска ещё не
проверялся новой сборкой; ключ можно восстановить из текущего call как
`call:<channel_id>:<user_id>`. Для проверки нужно загрузить 27z и нажать
Go Live; в логе должны появиться `[gw] pending self stream key ... -> cleanup
first`, затем OP 19 и повторный OP 18.

- Сборка 27z: `OK -> out/ps5-discord-ng.elf (8399024 bytes)`, версия
  `26.12.27z`.
- 27z загружен в `/data/discord-ng/ps5-discord-ng-27z.elf`; для старого
  call-стрима создан `/data/discord-ng/pending_stream.key` с ключом
  `call:<channel_id>:<user_id>`. 27z включает и исправление 27y (Edge264 по
  умолчанию), и очистку старого Go Live; для проверки нужно нажать Go Live.
- С разрешения пользователя 27z всё-таки запущен («загрузить 27z, Go Live не
  запускать»). Лог: `direct memory pool=0 KiB`,
  `software H.264 decoder (edge264) selected; hardware_opt_in=0`. На момент
  проверки `in_voice=false`, `game_title=""`, Go Live `idle`;
  `/data/discord-ng/pending_stream.key` сохранён. Очистка старого Go Live и
  PiP на 27z ещё не проверялись live — пользователь не запускал Go Live и не
  стартовал стрим друга.

## 27y: возврат нативного PiP и защита веб-просмотра от зависания

В live-логах 27x (`discord-ng (22).log` / `(23).log`) на PS5:

- `direct memory pool=12736512 KiB` — в этот раз процессу был доступен
  большой пул direct memory, поэтому `stream_native_init()` выбрал
  аппаратный `libSceVideodec2`.
- При начале просмотра чужих стримов:
  `[native] allocating videodec compute queue (4816896 bytes)`, после чего
  **нет** ни `videodec compute queue ready`, ни `opening H.264 decoder`, но
  каждые ~0.7 с идёт `[native] H.264 queue overflow; waiting for keyframe`.
  Видеопоток остался навсегда внутри `sceVideodec2AllocateComputeQueue`,
  поэтому PiP-окно не появлялось (очередь AU переполнялась).
- `native_watch.pending` остался в `/data/discord-ng`; старый guard на
  следующем запуске мог включить `disable_native_watch` и оставить пользователя
  только с браузером.
- Веб-просмотр в это время висел на «Connecting…»: старый native-watch
  зависал в teardown (поток видео не завершался), а запрос браузера на
  остановку/перезапуск не мог освободить сессию; клиентский fetch при этом
  ждал без таймаута.

Исправления 27y:

- По умолчанию выбирается **Edge264** (software) даже при наличии direct
  memory; для возврата на VideoDec2 нужен явный файл
  `/data/discord-ng/enable_native_hw`.
- При software-пути старый `native_watch.pending` очищается; старый
  `disable_native_watch` теперь означает только отказ от hardware-пути, а не
  отключение нативного PiP (PiP по-прежнему выключается тумблером в оверлее).
- В `web/watch.html` добавлены таймауты: `/api/watch/start` — 8 с,
  `/api/watch/info` — 5 с, поэтому зависший native-watch не оставляет
  страницу навсегда на «Connecting…».

**Само по себе это ещё не live-подтверждение:** пользователю нужно загрузить
27y и проверить PiP на стриме друга; звуки Discord-интерфейса пользователь
просил отложить (`test join sound` на 27x был без звука; route-log:
`[sfx] interface route output=0 channel=2 volume=-1 reroutes=6`).

- Сборка 27y: `OK -> out/ps5-discord-ng.elf (8398864 bytes)`, версия
  `26.12.27y`.
- На момент публикации 27y консоль снова работала на `27t` и вела активный
  Go Live, поэтому payload не перезапускался. Файл
  `/data/discord-ng/ps5-discord-ng-27y.elf` был загружен; нужна live-проверка
  PiP и веб-просмотра на 27y.
- По разрешению пользователя 27y был запущен через `ps5-tools` (elfldr).
  Лог подтвердил:
  `software H.264 decoder (edge264) selected; hardware_opt_in=0` при
  `direct memory pool=12736512 KiB`, то есть аппаратный путь 27x больше не
  выбирается. Старый `native_watch.pending` остался в `/data/discord-ng`
  (27y его не пересоздаёт) и был удалён через `ps5-tools`. Попытка нативного
  просмотра стрима из общего списка вернула
  `Stream unavailable (unauthorized)` (пользователь не в том voice-канале),
  поэтому это ещё не проверка PiP; нужен стрим друга в текущем звонке.

## 27x: диагностика AudioOut route/volume

- В `stream_sfx.cpp` и `stream_native.cpp` после открытия порта добавлен
  `sceAudioOutGetPortState`: в лог пишутся output-биты, channel, volume и
  reroutes. Это позволит отличить «порт открыт, но звук уходит в другой
  output» от «порт открыт, но данные не доходят».
- Добавлен host-тест `probes/sfx_selftest.cpp`: с подменённым AudioOut он
  проверяет контракт порта (main, 256 кадров, 48 кГц, S16 stereo), установку
  громкости L/R 0 дБ, 64-байтное выравнивание выходного буфера, запрос
  route-state, cooldown и отключение. CI job `sfx`.
- `27w` уже добавлены `sceAudioOutSetVolume`, 64-байтное выравнивание
  буферов, удержание SFX-порта до конца звука и кнопка Test join sound.
- Консоль на момент проверки — `26.12.27t`, идёт активный Go Live; payload не
  перезапускался. `27w`/`27x` загружены в `/data/discord-ng/` только как
  файлы; live-проверка звука ещё не выполнена. Для загрузки нужен запуск
  нового ELF (или разрешение на перезапуск, когда Go Live остановлен).
- Сборка 27x: `OK -> out/ps5-discord-ng.elf (8398864 bytes)`, версия
  `26.12.27x`.
- Пользователь загрузил на консоль `27x (ff9154b)`. Лог запуска:
  `direct memory pool=12736512 KiB`, `videodec compute memory query=0 size=4805376`,
  то есть на этот раз аппаратный VideoDec2-путь доступен (в 27t было
  `direct memory pool=0`). При первом `CALL_CREATE`:
  `[sfx] interface route output=0 channel=2 volume=-1 reroutes=6` до вывода
  сэмплов; тестовый `POST /api/sfx/test?cue=join` вернул `{"ok":true}`.
  Слышимость этого теста пока не подтверждена пользователем.
- Через ~6 с после старта 27x, во время выхода из GTA VI, был один
  `SceShellUI crashed/restarted (new pid=153)`; payload переустановил хуки
  (`Reinstalled into SceShellUI pid 153 OK`), safe mode не срабатывал
  (одного рестарта недостаточно). Это не та серия падений, что была в 27t
  во время PiP.

## 27w: Discord-звуки — проверка на живой консоли и исправление вывода

Консоль `192.168.1.223` (FTP :2121) проверена read-only: запущена
`26.12.27t (c131486)`, `overlay.cfg` с `sfx=1`, сервер `/api/overlay`
вернул `"sfx":true`. В логе события join/stream открывают порт
`[sfx] interface audio port ... ready`, ошибок `[sfx] audio output` нет;
`sceAudioOutInit=0x8026000e` — это не «нет звука», а повторная инициализация
(уже инициализировано другим вызовом в том же процессе). Также проверено,
что PCM-файлы и их копии в ELF совпадают побайтно (`dng_sfx_*`), а
повторяющиеся сообщения `interface audio port` были ошибкой логирования
`open_logged` (не созданием новых потоков).

Исправления:

- В `stream_sfx.cpp` и `stream_native.cpp` добавлен `sceAudioOutSetVolume`
  (L/R = 32768, 0 dB). Без явной установки громкости рассчитывать на
  слышимый системный порт нельзя.
- Выходные буферы `sceAudioOutOutput` выровнены на 64 байта.
- Порт SFX теперь удерживается до расчётной длительности звука, если драйвер
  вернулся раньше, — последние поставленные в очередь блоки не обрезаются
  немедленным `sceAudioOutClose`.
- Исправлен `open_logged` (один лог на открытие); добавлен диагностический
  `POST /api/sfx/test?cue=join|leave|stream_start|stream_end` и кнопка
  **Test join sound** в веб-панели.

**Ограничение:** удалённая проверка не может оценить слышимость и маршрут
звука. Если на PS5 в настройках звука выбран «только чат» (chat-only
headset), main-порт Discord NG может уходить в ТВ/игровой канал, а не в
наушники; это нужно проверить на самой консоли. Новый `27w` нужно загрузить
на консоль и нажать Test join sound; без этого исправление звука не
подтверждено live.

- Сборка 27w: `OK -> out/ps5-discord-ng.elf (8398816 bytes)`, версия
  `26.12.27w`.

## 27v: разбор live-логов 27t, Edge264 SIGBUS и ShellUI safe mode

По логам пользователя (`discord-ng (20).log`, `discord-ng (21).log`,
`discord-ng.prev (3).log`):

- В логе **27o** запись `FATAL SIGNAL: SIGBUS` идёт сразу после второго
  `[native] software H.264 decoder ready`. Причина найдена: в вендоренном
  Edge264 `edge264_alloc()` использовал `calloc()`, хотя `Edge264Decoder`
  содержит 64-байтные SIMD-поля. На PS5 второй `malloc` вернул не 64-байтно
  выровненный блок, и обращение к декодеру дало `SIGBUS`. Исправлено на
  `aligned_alloc(64, sizeof(...))` + обнуление; добавлен `_Static_assert` и
  проверка выравнивания в ASan-тесте.
- В логах **27t** ShellUI дважды перезапускался во время нативного PiP
  (`SceShellUI crashed/restarted`, затем `CRASH-LOOP GUARD`), пользователь
  видел `CE-108262-9` (SceShellUI React Native crash). Пиковый интервал —
  примерно 16 секунд после появления PiP и 32–35 секунд после нашего
  интерактивного уведомления. Это указывает на цепочку «нативное
  уведомление/PiP → React Native ShellUI». Точную причину по этим логам
  доказательно разделить нельзя: оба события каждый раз шли почти
  одновременно.
- В [stream_notify_json.cpp](stream/stream_notify_json.cpp) payload приведён к
  минимальной схеме `InteractiveToastTemplateB` из разбора RN-шаблонов PS5:
  оставлены только обязательные поля `rawData`
  (`viewTemplateType`/`useCaseId`/`channelType`/`viewData`), убраны
  необязательные `platformViews` и `iconSize`, `soundEffect` перенесён на
  верхний уровень уведомления, добавлен `isSummaryProhibited`.
- Нативный PiP стал легче: 5 кадров/с вместо 10, JPEG кодируется под
  выбранный размер окна (320×180 / 480×270 / 640×360 / 1280×720), а JS
  опрашивает метаданные раз в 200 мс вместо 100 мс. Это снижает нагрузку на
  RN-Image/память ShellUI.
- **Crash recovery safe mode:** при двух перезапусках ShellUI за 60 секунд
  payload отключает PiP и наши интерактивные уведомления, сохраняет
  `pip_enabled=0`, **переустанавливает хуки в новый ShellUI** (Go Live
  возвращается) и только при повторной серии падений перестаёт
  переустанавливаться. Раньше при первом же crash-loop guard Go Live
  исчезал до ручного перезапуска Discord.

Это устраняет доказанный `SIGBUS` и снижает вероятность RN-падения, но
**требует live-проверки на PS5**: без консоли нельзя доказать, что именно
уведомление или PiP вызывает `CE-108262-9`. Если safe mode сработает,
нативные PiP/уведомления будут отключены до перезапуска payload — это
осознанный компромисс, чтобы не терять Go Live.

- Сборка 27v: `OK -> out/ps5-discord-ng.elf (8398768 bytes)`, версия
  `26.12.27v`.

## 27u: host end-to-end DAVE MLS/медиа-тест

- **Добавлен реальный E2E-тест DAVE.** `probes/dave_e2e_selftest.cpp` создаёт
  две `stream_dave` сессии, поднимает MLS-группу через libdave test external
  sender, прогоняет initial commit/welcome (transition id 0), проверяет
  `stream_dave_active_version()==1` и round-trip шифрования/дешифрования
  видео (Annex-B NAL) и аудио в обе стороны по несколько кадров.
- **Воспроизводимая сборка:** `probes/run_dave_host_tests.sh` скачивает
  закреплённые версии libdave, mlspp, BoringSSL и nlohmann/json и собирает
  host-библиотеки отдельно от PS5-префикса; CI job `dave` запускает его.
  Тест не использует PS5-тулчейн и не подменяет libdave заглушками.
- **Проверено локально:** `dave e2e ok`; сборка/линковка с host libdave
  прошла. Это закрывает ранее отсутствовавший end-to-end DAVE-тест (F12),
  но F12 остаётся частично открытым из-за live-теста конкурентного
  `watch/start` и fuzz/изоляции Edge264. F6 не закрыт.
- Сборка 27u: `OK -> out/ps5-discord-ng.elf (8398552 bytes)`, версия
  `26.12.27u`.

## 27t: fuzz-тест H.264 RTP depacketizer

- **Код выделен в `stream/stream_h264_rx.h`.** `VideoRx` больше не живёт
  внутри `stream_view.cpp`; header самодостаточен и использует те же лимиты
  4 МБ/NAL, 16 МБ/AU, 512 NAL и 1.5 с таймаут. Логика не менялась: заменены
  только имена локальных `now_ms`/`get_be16` на `h264rx_*`.
- **Добавлен ASan fuzz-тест.** `probes/h264_rx_fuzz.cpp` подаёт случайные RTP
  payloads (включая FU-A/STAP-A, скачки sequence/timestamp и NAL больше 4 МБ)
  и проверяет лимиты и отсутствие выхода за границы. CI job `depacketizer`
  запускает `probes/run_h264_rx_tests.sh` (50 000 итераций).
- Это закрывает часть F12 (fuzz depacketizer), но не end-to-end DAVE и не
  fuzz/изоляцию Edge264: F12 остаётся **частично** закрытым.
- Сборка 27t: `OK -> out/ps5-discord-ng.elf (8398552 bytes)`, версия
  `26.12.27t`.

## 27s: Edge264 input padding и безопасный teardown

- **Найден и исправлен overread на входе Edge264.** `edge264_find_start_code`
  использует 16-байтовые векторные загрузки и читает до 15 байт до/после
  логического буфера. `stream_native.cpp` теперь добавляет по 16 байт слева и
  справа к AU (`Au::data`) и к каждому NAL-буферу, который передаётся
  `edge264_decode_NAL`; это подтверждено ASan-тестом. В `sw_decode_nal` для
  обратной совместимости сохранён 4-байтовый start code в конце NAL.
- **Найден и исправлен UAF при освобождении декодера.** В
  `third_party/edge264/edge264.c` `edge264_free` вызывал `pthread_cancel` и
  сразу разрушал mutex/cond и освобождал декодер, не дожидаясь worker-потоков.
  Локальный backport (с опорой на более новый upstream cooperative shutdown)
  заменяет это на флаг `quit`, broadcast и `pthread_join`; worker проверяет
  `quit` и выходит. Патч описан в
  `third_party/edge264/LOCAL_PATCHES.md`.
- **Добавлен ASan-тест.** `probes/edge264_fuzz.c` + `probes/run_edge264_tests.sh`
  проверяют валидный H.264 sample с 2 потоками и полным освобождением; CI job
  `edge264` запускает его. Вручную можно включить мутационный режим
  (`DNG_EDGE264_FUZZ=1`).
- **Остаточный риск F6/F12.** Мутационный режим на вендоренном коммите
  Edge264 находит падения/зависания на повреждённых slice-данных (включая
  зависание `edge264_flush`), поэтому F6 полностью не закрыт: process isolation
  и полноценный fuzz-проход декодера не сделаны. Для недоверенных стримеров
  по-прежнему рекомендуется **Stream PiP Off** (браузерный декодер).
- Сборка 27s: `OK -> out/ps5-discord-ng.elf (8398552 bytes)`, версия
  `26.12.27s`.

## 27r: upstream merge, native stream notifications, Discord sounds и UI

- **Upstream актуализирован.** Локальная ветка включает `origin/main` на
  `beba7ba` (upstream 26.12.26b) через merge-коммит `3b58896`. Сохранены
  локальные исправления 27q и перенесены upstream-изменения: пресеты
  1440p30 12 Mbps / 4K30 15 Mbps (с миграцией старого `quality.cfg`),
  WebSocket/JSON-исправления, подпись PlayStation в Rich Presence и
  документация зависимостей. Полная история upstream теперь в ветке.
- **Нативные уведомления о стримах.** Вместо debug-toast (`sceKernelSendNotificationRequest`)
  используется `sceNotificationSend` с `InteractiveToastTemplateB`, иконкой
  Discord и оригинальным звуком старта стрима. Уведомление появляется, когда
  участник текущего голосового канала/звонка начинает Go Live. Действия:
  `Watch stream` (одноразовая локальная ссылка, запускает нативный watch на PS5)
  и `Open Discord` (`psgm:play?id=NPXS40036`, попытка открыть native action card).
  При недоступности нативного API остаётся debug-fallback.
- **Звуки.** В ELF встроены оригинальные Discord-звуки join/leave/stream start/end
  (48 kHz stereo S16). Играются через отдельный `sceAudioOut` порт
  (main port 1, fallback BGM port 0); звук самого уведомления отключён
  (`soundEffect: none`). События: self join/leave, peer join/leave в guild и
  DM/group call, self Go Live start/end и peer stream start/end.
  Включение/выключение: **Voice Overlay → Interface Sounds**
  или web **Voice overlay → Interface sounds**. Источники и SHA-256 — в
  `stream/sounds/README.md`; ассеты Discord не покрываются MIT-лицензией.
- **UI.** В native Go Live меню у Watch-пунктов появились иконки, CTA показывает
  активность при live/watching, PiP получил LIVE-заголовок с именем стримера,
  web-панель и viewer используют иконку Discord/LIVE-бейдж. Добавлен
  `/discord.png` из встроенной иконки.
- **Проверки.** `bash src/build_payload.sh` → `OK -> out/ps5-discord-ng.elf
  (8398496 bytes)`, версия `26.12.27r`; embedded JS (5 файлов), JSON escape,
  HTTP guard, RTP/extension, RTP discovery, MP4 OOM/valid и новый
  `notify_json_selftest` (JSON уведомления, действия, экранирование,
  fallback-иконка, маленький буфер) проходят.
- **Остаётся live-проверка на консоли:** отображение/звук/действия нативного
  уведомления, работа `Open Discord` deep link, фактический второй audio-порт,
  звуки при реальном join/leave/Go Live и поведение upstream-пресетов.

## 27q: полное закрытие находок независимого аудита (кроме намеренно открытого LAN-доступа)

Владелец форка потребовал **не вводить пароль для LAN**. Поэтому F1 закрыт
максимально возможно без аутентификации: убраны CORS-гранты, добавлены Host/CSRF
барьеры и лимиты, но прямой LAN-клиент по-прежнему может управлять API, если
подставит заголовок. Это осознанно принятый риск; панель рассчитана на доверенную
домашнюю сеть. Пароль не запрашивается.

### F1 — CORS, CSRF, Host и лимиты API

- Удалён wildcard `Access-Control-Allow-Origin` из всех ответов, включая
  media-handler (`stream_view.cpp`). Чужая веб-страница больше не может читать
  API/медиа через CORS.
- Добавлена проверка `Host`: принимаются IP-адрес самого консольного сокета и
  `localhost`; произвольные публичные имена отклоняются (защита от DNS
  rebinding). Поэтому панель нужно открывать по `http://<ps5-ip>:8099/`, а не по
  произвольному hostname.
- Все изменяющие запросы требуют `X-DNG-CSRF: 1`; браузерные страницы и native
  prelude добавляют его через локальную обёртку `fetch`. `sendBeacon` в viewer
  заменён на `fetch(..., keepalive:true)`, чтобы заголовок тоже уходил.
- То же Host/CSRF-правило применено к setup-серверу (`setup_http.c`) и
  `web/setup.html`; внешний hCaptcha-скрипт при этом не перехватывается.
  В ответы добавлены `X-Frame-Options: DENY` и
  `Content-Security-Policy: frame-ancestors 'none'` (защита от clickjacking),
  а stateful media GET `/api/watch/video.m4s` и `/api/watch/audio.m4s` требуют
  CSRF-заголовок (реальный MSE-viewer его уже отправляет).
- Мутации переведены на POST: `/api/toggle`, `/api/preset`, `/api/start`,
  `/api/stop`, `/api/vc/join`, `/api/vc/leave`, `/api/vc_cmd/ack`; refresh
  каналов выполняется только POST-запросом. Native loopback-запрос без
  Origin/Referer/Sec-Fetch-Site остаётся разрешён как запасной путь.
- `/api/start` принимает только комбинации из `G_PRESETS`; Discord ID в
  `/api/vc/join` проверяются по цифрам; `/api/pip/upload` дополнительно проверяет
  JPEG SOF-размеры (до 4096×4096 и 16 Мпикс).
- Одновременно обрабатывается не более 64 HTTP-соединений (раньше — поток на
  каждое соединение без лимита). `/api/channels?refresh=1` имеет 15-секундный
  cooldown. `err` в `/api/vc_cmd/ack` очищается от управляющих символов.
- Все `snprintf`-ответы с динамической длиной проходят через
  `send_json_snprintf()` и ограничиваются `size-1`.

### F2 — WebSocket/upstream

- Портированы upstream-исправления `stream_ws.c`: лимит сообщения 64 МБ (с
  проверкой суммы фрагментов), чтение close-кадра даже при одновременном
  `POLLIN|POLLHUP`, безопасная сборка и понятные `[ws] receive failed` логи.
- В main gateway добавлен `bad_alloc`-safe разбор JSON и логи `HELLO/READY`.
- Портировано логирование состояния собственного Discord-клиента PS5
  (`ShellUI Discord client: ...`) из `5c39872`.
- Добавлены `DEPENDENCIES.md`, `THIRD_PARTY_LICENSES.txt`, `licenses/GPL-3.0.txt`,
  pinned-версии в `probes/build_dave_test.sh`, упоминание `DAVE_PREFIX`.
- Полный `git merge origin/main` в 27q не выполнялся (чтобы не менять локальные
  пресеты/версию поверх незакоммиченной работы); он **выполнен в 27r** —
  см. раздел выше и merge-коммит `3b58896`. Пресеты upstream объединены, старые
  индексы `quality.cfg` мигрируются.

### F3 — токен-гейт ShellUI

- Убран spin на 20 000 000 000 тактов. В контекст ShellUI добавлены
  `gw_phase`, `native_priority`, `sleep_fn` (offset 0x1b0/0x1b4/0x1b8; проверено
  `_Static_assert`).
- Протокол: payload сообщает phase 1 (connecting), 2 (IDENTIFY отправлен), 3
  (READY). Если native просит токен на phase 1, он получает его сразу, а payload
  ждёт native READY (до 6 с, в фоновом потоке). Если native просит на phase 2/3,
  он ждёт READY payload через `sceKernelUsleep`, максимум 5 с; при отсутствии
  резолва остаётся `pause`-fallback. Владение IDENTIFY выставляется атомарно:
  payload останавливает ShellUI через ptrace, читает `native_priority` и только
  при нуле пишет phase 2; cave после публикации `native_priority` перечитывает
  phase и уступает, если payload уже claimed. `gw_ready` сбрасывается при
  reconnect, а успешный RESUMED также выставляет READY/phase 3.
  Остаточный компромисс: по истечении 5 с ожидания native всё-таки получает
  токен (без пустого credential); при очень медленном READY теоретически
  возможен второй IDENTIFY, что нужно проверить на консоли.
- `sceKernelUsleep` резолвится в SceShellUI по NID `1jfXLRVzisc` (libkernel,
  fallback libkernel_sys). Лог: `ShellUI token gate armed...`.
- В main добавлено чтение состояния native-клиента для ожидания и логи
  `[gw] native Discord gateway status=...`, `[gw] native client requested the
  token first...`.
- Для измерения стоимости ожидания cave ведёт `gw_wait_calls`,
  `gw_wait_timeouts`, `gw_wait_last_ms`; при изменении main пишет
  `ShellUI token-gate waits: calls=... timeouts=... last_sleep_iters=...`.

### F4 — 4004

- `4004` больше не удаляет vault/token. Gateway проверяет токен через REST
  `/api/v9/users/@me`: 200 — конфликт сессий, backoff и retry; 401/403 —
  подтверждённый недействительный токен, только тогда открывается setup.
  Неопределённый результат (сеть/5xx) тоже не удаляет вход.
- `REAUTH_PATH` больше не является основанием для удаления сохранённого входа.
  Setup после подтверждённого invalid token остаётся автоматическим.

### F5/F6 — media

- F5 (гонка `stream_view_start_watch`) закрыта ещё в 27p.
- В `VideoRx` добавлены: NAL ≤ 4 МБ, AU ≤ 16 МБ, ≤ 512 NAL на кадр, 1.5 с без
  marker, сброс с `need_keyframe`; rate-limit RTP 8000 pkt/s. Ошибки
  `std::bad_alloc` ловятся в сборщике кадров, SPS/PPS, AU/audio-буферах, MP4- и
  media-очередях. В native-feed добавлены такие же защиты для очередей AU/audio.
- Если **Stream PiP Off**, payload не передаёт H.264 в native-декодер; браузер
  декодирует в своём sandbox. Это штатный способ смотреть недоверенные стримы.
  При PiP On Edge264 по-прежнему работает в процессе payload; process-isolation
  и fuzz Edge264 не делались (остаточный риск).

### F7–F11

- **F7:** зависимости/лицензии/версии задокументированы; Edge264 и stb добавлены
  в `DEPENDENCIES.md`/`THIRD_PARTY_LICENSES.txt`/README; CI проверяет
  `SOURCE_COMMIT.txt` и лицензии.
- **F8:** в MP4-буфер добавлен sticky `failed`; ошибки проверяются в
  `finish_init`, `write_moof`, `finish_fragment`, `buf_patch_u32`, `box_end`.
  Тест с инъекцией `realloc` в каждом вызове: `mp4 oom self-test ok`.
- **F9:** `/api/status` экранирует все строки через bounded `json_escape`,
  `last_error` из `vc_cmd/ack` санитизируется, динамические ответы ограничены.
- **F10:** overlay/PiP/volume-настройки защищены одним mutex; загрузка и снимок
  ответа выполняются под ним.
- **F11:** X-бит очищается при `X=1` независимо от длины extension; RTP-self-test
  дополнен кейсом `ext=0`: `rtp self-test ok`.

### F12 — тесты/CI

- Добавлен `.github/workflows/host-checks.yml`: embedded-JS (`node --check` для
  panel/watch/setup), JSON escape, HTTP Host/header guard, provenance,
  MP4 OOM/valid, RTP + discovery с BoringSSL.
- Постоянный скрипт `scripts/check_js.mjs`; `probes/run_mp4_tests.sh`;
  `probes/mp4_oom_selftest.c`; `probes/json_escape_selftest.c`; zero-length
  extension case в `probes/rtp_selftest.c`.
- **Осталось:** fuzz депакетизатора/Edge264, end-to-end DAVE-тест, HTTP/live-тест
  конкурентного `watch/start` и проверка на реальной PS5.

### Проверено на хосте (27q)

- `bash src/build_payload.sh` → `OK -> out/ps5-discord-ng.elf (7295816 bytes)`
  (`out/build-27q.log`), version string `26.12.27q`; предупреждения — только
  штатные `ld.lld: cannot find entry symbol _start` cave-объектов.
- `node scripts/check_js.mjs` → `PRELUDE_AC` 14821 Б, `PRELUDE_OV` 15652 Б,
  `panel` 16975 Б, `watch` 22080 Б, `setup` 4201 Б — все OK.
- `json escape self-test ok`.
- `http guard self-test ok` (Host/loopback/header parsing).
- `rtp self-test ok` (включая zero-length extension) и
  `rtp discovery self-test ok`.
- `mp4 oom self-test ok`; `mp4_selftest` — H.264/Opus fMP4, `ffprobe` видит
  `mov/mp4`, 2.000/2.020 с.

### Обязательно проверить на PS5

1. Полный reboot перед запуском 27q. Проверить, что панель открывается по IP,
   native UI (кнопки Go Live/Watch/Overlay) работает без CORS-запросов, а
   браузерный viewer воспроизводит видео/звук.
2. Быстро открыть Game Base после запуска payload: в логе должны быть
   `[gw] native client requested the token first...`/`native Discord gateway
   status=...` и не должно быть многократных 4004/зависаний. Если native-гейт
   сломан, снять лог с `get_token`/`[gw]`.
3. Сценарий с `4004` проверить без потери входа: vault должен остаться до
   успешного нового QR-входа.
4. Full Screen + PS/Game Base — регрессия 27p; `[ui] system UI overlaid=1/0`.
5. Watch из меню и из браузера, Stop, повторный watch, PiP; при `Stream PiP Off`
   убедиться, что native-декодер не рисует PiP, а браузерный viewer работает.

Остаточные ограничения: LAN-API без пароля (по требованию), Edge264 в процессе
payload при PiP On, неполный git merge upstream, fuzz/DAVE/HTTP live-тесты.

## 27p: системный UI поверх Full Screen, остановка watch и живучесть PiP

Лог `discord-ng (19).log` снят с `26.12.27o (5399be9)`. Watch был запущен
из меню PS5 (`native_audio=1`) в групповом звонке; на момент запуска payload
не видел игры (`presence active game: (none)`), а фокус оставался на системном
приложении. За сеанс 1012–1049 с:

- **не было ни одного `LncStateUpdated`/`controller focus`**, кроме событий
  запуска системы до 970.967; значит, скрытие Full Screen по смене appId
  принципиально не могло сработать в этом сценарии;
- сервер отдал только первый JPEG PiP (`[pip] serving first JPEG over HTTP`);
  счётчика `HTTP JPEG frames=120` не появилось, хотя видео шло 36+ секунд.
  Это совместимо с тем, что RNPS `Image` не вызвал `onLoad` (тогда новый кадр
  остаётся в `pending`, а активным остаётся первый) или что meta-опрос
  застрял. В старом коде `fetch(PIP_API+'?meta=1').then(r=>r.json()).then(...)`
  не имел обработчика ошибки `.json()`: одно исключение оставляло `busy=true`
  навсегда;
- `apkts=0` на всём сеансе: звук в этом подключении не приходил. Это отдельный
  вопрос к каналу аудио stream-RTC; в 27p не менялся.

Что изменено:

- **Системный UI определяется через `sceSystemServiceGetStatus`**
  (`presence_system_ui_overlaid()` в `src/presence.c`): NID
  `rPo6tV8D9bM`, байт `isSystemUiOverlaid` по смещению +4. Состояние читается
  и кешируется в `stream_gw` каждые 100 мс, сбрасывается в -1 при отсутствии
  свежего опроса. В `/api/overlay` и `/api/pip?meta=1` добавлены
  `system_ui`, `system_ui_known`, `system_ui_seen`.
- **Full Screen скрывается, пока system UI наложен**, и не показывается до
  первого подтверждённого `system_ui=1` в этом запуске payload. Если статус
  недоступен/не подтверждён, native Full Screen безопасно деградирует в
  **Large PiP**, а не закрывает экран. При видимом Full Screen сверху слева
  рисуется подсказка `PS button: Game Base / Stop`. Логика скрытия по
  `focus_seq/focus_app` из 27o удалена как нерабочая на Home/звонке.
- **PiP-транспорт:** meta-опрос теперь ловит ошибки `.json()` и снимает
  `busy`; добавлен таймаут 350 мс на загрузку слота кадра (если `onLoad` не
  пришёл, кадр всё равно активируется, и следующий `pending` уходит на
  загрузку). Порог `[pip] HTTP JPEG frames=` снижен с 120 до 60, чтобы лог
  показывал, обновляется ли картинка.
- **Остановка:** в веб-панели в карточке **Watch streams** появились строка
  состояния и кнопка **Stop watching**; в браузерном плеере — кнопка **Stop**.
  Обе используют `POST /api/watch/stop`; серверный `/api/watch/stop` уже был.
- **Гонка старта watch:** `stream_view_start_watch()` теперь сериализована
  отдельным mutex `g_start_mtx`; два одновременных `/api/watch/start` больше
  не могут перезаписать состояние друг друга.
- **Диагностика:** в лог пишутся `[ui] system UI overlaid=1/0` при смене,
  `[ui] system UI status unavailable` при ошибке, а также
  `[http] watch start key=... rc=...` для неуспешных стартов (кроме busy).

Проверено на хосте:

- `bash src/build_payload.sh` → `OK -> out/ps5-discord-ng.elf (7261872 bytes)`
  (`out/build-27p.log`), embed-версия `26.12.27p`;
- оба `PRELUDE_*` из текущего `src/hermes_ui.c` проходят `node --check`
  (`PRELUDE_OV` — 15445 байт);
- JS из `web/panel.html` и `web/watch.html` проходит `node --check`;
- предупреждения сборки — только штатные `ld.lld: cannot find entry symbol
  _start` для cave-объектов.

На PS5 нужно проверить:

1. **Системный UI:** начать watch в Full Screen, открыть Game Base/Control
   Center кнопкой PS. В логе должны появиться `[ui] system UI overlaid=1`,
   картинка должна исчезнуть/показать меню; после закрытия — `=0` и картинка
   возвращается. Если `[ui]` строк нет или статус всегда unavailable — NID/API
   не сработали, и native Full Screen будет работать как Large PiP; сообщить
   лог.
2. **Первый вход:** до первого увиденного system UI Full Screen должен
   показываться как Large PiP (это страховка от ловушки). После открытия PS-меню
   один раз в этом запуске payload Full Screen станет доступен.
3. **Повторный watch:** завершить стрим, начать новый (из меню PS5 и из
   браузера). Проверить, что PiP снова обновляется, а в логе растёт
   `[pip] HTTP JPEG frames=`; отсутствие роста при живом `vframes` укажет на
   оставшуюся проблему RNPS Image.
4. **Stop:** остановить watch кнопкой в веб-панели/браузерном плеере и кнопкой
   **Stop watching** в Game Base; проверить `[watch] session ended (stopped)`.
5. **Звук:** отдельно проверить `apkts` в `[watch] rtp stats`; в этом логе он
   был 0.

## 27o: поиск уже идущего стрима, выход из Full Screen, порядок кадров и 10 fps

В логе `discord-ng (18).log` (26.12.27n) RTP-статистика показала:
`vframes` выросло примерно с 7 до 224 за 30 секунд (~6.5 кадра/с), при
`vgap=1`, `vreorder=3`, `vtsgap=1`, `vdave_fail=0` и без `queue overflow`.
То есть локальный лимит 5 fps не был единственным ограничителем: сам поток/SFU
отдавал в среднем около 6 кадров/с. В 27o лимит локального JPEG поднят с 180 до
100 мс (10 fps), но реальная частота всё равно ограничена источником.

Исправления 27o:

- **Стрим уже идёт при запуске payload.** Первый READY обходит только
  `guilds[].voice_states`, а состояние группового/личного звонка надо
  запрашивать через Gateway OP 13 (`CALL_CONNECT`). Меню Go Live теперь
  отправляет `/api/watch/sync?channel=<id>` при монтировании и открытии;
  основной Gateway после READY шлёт OP 13, а `CALL_CREATE`/`CALL_UPDATE`
  применяют `voice_states` и выставляют `g_st.in_voice`/channel для звонка.
  `CALL_DELETE` очищает стримы и помечает watch завершённым. Не-private каналы
  игнорируются.
- **Выход из Full Screen.** При смене controller focus (открытие
  Control Center/Game Base) оверлей получает `focus_seq`/`focus_app` через
  `/api/overlay` и скрывает полноэкранную картинку. `zIndex` Full Screen снижен
  с 1000 до 10, как у PiP. Теперь по PS можно открыть интерфейс, выбрать
  Stream Window Size или Stop watching. В логе видны
  `[gw] controller focus app=...`.
- **Чёрные вспышки.** Активный кадр теперь рисуется **последним** (поверх
  неактивного), а не через `opacity`. Неактивный слот грузится под активным;
  после `onLoad` порядок меняется. Это должно убрать чёрный кадр, если мост
  RNPS игнорировал opacity или рисовал загружающийся слот поверх.
- **10 fps.** Лимит native JPEG — 100 мс (вместо 180 мс); опрос метаданных —
  100 мс. Это не гарантирует 10 fps, если источник/SFU присылает ~6 fps.
- версия — `26.12.27o`; сборка
  `OK -> out/ps5-discord-ng.elf (7261344 bytes)`, `out/build-27o.log`;
  `PRELUDE_AC`/`PRELUDE_OV` — 14614/14896 байт, `node --check` OK.

Ожидаемые новые строки лога: `[gw] CALL_CONNECT requested channel=...`,
`[gw] sending OP 13 CALL_CONNECT channel=...`,
`[gw] CALL_CREATE channel=... voice_states=... self=...`,
`[gw] controller focus app=...`.

Проверка: запустить payload, находясь в уже идущем звонке, открыть Go Live
меню и подождать 1–2 секунды; стрим должен появиться. В Full Screen нажать PS:
картинка должна скрыться, интерфейс должен стать доступным (если нет — прислать
строки controller focus). Для 10 fps проверить движущийся поток; если `vframes`
в статистике всё равно ~6, это ограничение источника/SFU, а не локальный лимит.

## 27n: двойная буферизация PiP без высокого FPS

27m ещё использовал старую одиночную `Image`-картинку: при каждой подмене
кадра она очищалась на время загрузки следующей, отсюда чёрные вспышки. В 27n
возвращён компонент `DngPipWindow` из 27j, но в безопасном режиме:

- два `Image`-слота: старый кадр остаётся видимым, новый грузится в неактивный
  слот и переключается по `onLoad`; промежуточные кадры отбрасываются;
- нативный JPEG по-прежнему ограничен 180 мс (около 5 fps), опрос метаданных —
  100 мс (10 Hz); высокочастотный 60 Hz режим 27j и 4 потока Edge264 не
  возвращены;
- авто-остановка watch и исправление underflow из 27m сохранены;
- версия — `26.12.27n`; сборка
  `OK -> out/ps5-discord-ng.elf (7243824 bytes)`, `out/build-27n.log`;
  `PRELUDE_AC` и `PRELUDE_OV` — 14247 и 14115 байт, `node --check` OK.

Ожидание: чёрные вспышки при смене JPEG должны исчезнуть, если RNPS
`Image` вызывает `onLoad` на PS5. Если картинка застынет на первом кадре — значит,
`onLoad` в этом окружении не работает, и нужно вернуться к одиночной `Image` или
другому механизму. RTP-пропуски и реальную частоту это не лечит: для 30/60 fps
нужен ремонт приёма RTP и затем нативный видеослой.

## 27m: исправление авто-стопа 27l

Лог `discord-ng (17).log` снят с **26.12.27l**. Watch не запускался:

- `[watch] begin` в `119.187`, `SESSION_DESCRIPTION` в `120.189`,
  `[watch] session ended (error): Stream video stopped` уже в `120.465` —
  через 0.276 с;
- второй запуск: `SESSION_DESCRIPTION` в `132.368`, завершение в `134.241`
  (через 1.87 с);
- до завершения нет ни `software H.264 decoder ready`, ни `[watch] rtp stats`,
  то есть декодер даже не успевал начать.

Причина — не 5-секундный порог, а переполнение беззнаковой разности.
`live_since`/`last_pkt_ms`/`last_frame_ms` обновляются внутри `feed()` уже после
того, как в начале итерации взят `t`. Если часы успевали уйти на 1 мс,
`t - last_pkt_ms` (uint64_t) заворачивалось в огромное число, и проверка
«прошло >= 5 с» срабатывала мгновенно. В 27l это давало
`Stream video stopped` сразу после первого видео-пакета, а веб-плеер показывал
`Video stream interrupted / The PS5 stopped serving the stream`.

В 27m:

- для проверки берётся свежий `now_video = now_ms()` и проверяется
  `now_video > last`, только потом разность;
- порог остаётся 5 секунд для отсутствия видео-RTP-пакетов и для отсутствия
  полного access unit;
- версия — `26.12.27m`; сборка
  `OK -> out/ps5-discord-ng.elf (7243824 bytes)`, `out/build-27m.log`.

Проверить на консоли: watch должен запускаться и жить, пока идут кадры; при
нормальном завершении стрима — закрыться через ~5 секунд с
`[watch] session ended (error): Stream video stopped`; в веб-плеере не должно
быть ложного `Video stream interrupted`.

## 27l: авто-остановка watch после завершения стрима

Полный лог `discord-ng.prev (2).log` снят с **26.12.27i**. Он уточняет вывод
27k:

- `discord-ng (16).log` — обрезанный снимок; полный лог идёт до `[1230.030]` и
  заканчивается `[pip] overlay frame cleared`;
- watch начат в `363.462`, но до `1230.030` в логе нет
  `[watch] session ended`: стрим завершился, а watch остался активным; PiP
  исчез (чёрное окно), `Stop watching` не убрался;
- сессия 27i с 4 потоками Edge264 работала около 14 минут, поэтому 4 потока
  нельзя считать подтверждённой причиной зависания. 2 потока в 27k/27l —
  консервативная мера;
- RTP-статистики в 27i ещё не было. В 27k+ она пишется каждые 5 секунд.

В 27l:

- если watch live, но 5 секунд не приходит ни одного видео-RTP-пакета или
  ни одного полного access unit, watch сам завершается с ошибкой
  `Stream video stopped`. Штатный путь завершения вызывает
  `stream_gw_watch_cancel`, отправляет OP 19 STREAM_DELETE, очищает PiP и
  убирает `Stop watching`; чёрное окно больше не должно висеть;
- версия — `26.12.27l`; сборка
  `OK -> out/ps5-discord-ng.elf (7243824 bytes)`, `out/build-27l.log`;
  `PRELUDE_AC` и `PRELUDE_OV` — 14247 и 12486 байт, `node --check` OK.

В 27l проверка авто-стопа использовала `t` начала итерации и обновлённые позже
`last_pkt_ms`/`last_frame_ms`, поэтому беззнаковая разность заворачивалась и
watch закрывался сразу. Это исправлено в 27m.

Kernel panic в пользовательском логе не виден — это лог payload, а не
системный panic-лог. Паники начались после зависания и выключения удержанием
кнопки; нужны код/фото паники и ответ, повторяются ли они без native watch и
без payload. Пока идёт разбор, не стоит запускать долгие native-сессии или
Full Screen.

## Нативный видеорендер: оценка

Для стабильных 30/60 fps через JPEG/RNPS `Image` текущего ShellUI-оверлея
недостаточно: это не видеоповерхность, а последовательность картинок. Нативный
видеорендер — правильное направление, но это не замена одной функции, а
отдельный слой:

- **Отдельное нативное приложение.** Наиболее реальный путь: приложение на PS5
  с аппаратным декодером (VideoDec2/AGC) и GPU-выводом (NV12-шейдер). В
  исследованном Dcord такой плеер работает в приложении, а не в оверлее. Он
  потребует прямой памяти: в payload-процессе сейчас `direct memory pool=0`,
  а VideoDec2 нужно около 110 MiB GPU-workspace, поэтому внутри текущего
  payload аппаратный путь недоступен. Такое приложение будет полноэкранным, но
  не будет PiP поверх игры.
- **Нативное видео внутри ShellUI-оверлея (PiP поверх игры).** Это отдельная
  исследовательская задача: в NPXS40297 нужно нативное видео-представление или
  GPU-текстура в дереве RNPS, а не `Image`. В Dcord in-game overlay video был
  отменён, работающий просмотр там сделан в приложении. Гарантий, что
  ShellUI-оверлей даст нативное видео, пока нет.
- **Edge264 + GPU-текстура в ShellUI.** Теоретически можно декодировать на CPU
  и выводить кадры через нативную текстуру, но это всё равно требует
  нативного view в оверлее; одного JS/Image недостаточно.

Порядок работ: сначала стабильность (авто-остановка, RTP), затем прототип
отдельного нативного full-screen плеера; PiP поверх игры с нативным видео —
отдельное исследование. Запускать GPU/VideoDec2-прототип во время kernel
panics опасно.

## 27k: откат после первоначального предположения и диагностика RTP

Первоначально по обрезанному логу 16 казалось, что 4 потока Edge264 — причина
зависания; полный лог (см. 27l) показал, что 4-поточная сессия работала около
14 минут, а зависание случилось после завершения стрима при активном watch.
27k оставил 2 потока как консервативную меру и добавил RTP-диагностику.

Тот же лог 16 дал важное объяснение низкой частоты:

- отладочные кадры Edge264 идут в `292.260`, `294.290`, `296.331` — примерно
  раз в 2 секунды;
- `PS5 decoder is feeding the PiP` зафиксирован с `seq=1` в `292.266` и
  `seq=78` в `366.641`: около 77 JPEG за ~52 секунды активного просмотра
  (между сессиями был перерыв), то есть ~1.5 fps;
- при этом `queue overflow` — 0, а `yavg=41` (кадры не чёрные).

Значит, в декодер и оверлей приходило ~1.5 кадра/с, а не 30. Виноват приём RTP,
а не лимит JPEG/PiP: `VideoRx` в `stream/stream_view.cpp` считает любой
`delta > 0` разрывом последовательности, помечает кадр битым и ждёт следующий
keyframe; пакеты с `delta < 0` просто выбрасываются. В watch-пути не
отправляются NACK и периодические RTCP receiver reports, а RTX-пакеты
(`rtx_ssrc`) пропускаются. Это же объясняет фризы браузерного просмотра; это
ограничение уже было отмечено в аудите.

В 27k:

- Edge264 возвращён на **2 потока**;
- откачены 27j high-rate PiP и лимит JPEG 15 мс: оверлей снова работает по
  прежней схеме 5 fps, лимит 180 мс;
- сохранён пункт меню, скрывающий `Watch` для уже смотряемого потока;
- в `stream_view.cpp` добавлена диагностика раз в 5 секунд:
  `[watch] rtp stats: vpkts=... vframes=... vgap=... vreorder=... vtsgap=...
  vidr=... vdrop=... vdave_fail=... vrtx=... apkts=... rtp_err=... broken=...
  key=...`;
- версия — `26.12.27k`.

Проверено на хосте: сборка `OK -> out/ps5-discord-ng.elf (7243824 bytes)`,
`out/build-27k.log`; `PRELUDE_AC` и `PRELUDE_OV` после повторного извлечения
прошли `node --check` (14247 и 12486 байт). На PS5 27k ещё не проверялся.

Следующий шаг — приёмный буфер переупорядочивания RTP и NACK/RTX (плюс
периодические RR), чтобы кадры доходили до декодера. Без этого 24/30/60 fps
получить нельзя. Если 27n снова зависнет, нужно отдельно проверить Full Screen
и PiP, а также повторный start/stop watch — возможно, зависание связано не с
4 потоками, а с image-путём 27h/27i.

## 27j: попытка высокого FPS и её откат

Лог `discord-ng (16).log` снят с **26.12.27i (0c10fea)**. Он подтверждает:

- Edge264 с 4 потоками работает: `software H.264 decoder ready (edge264, 4 threads)`;
- поток 1152x720, первые кадры нормальные (`yavg=41`), `queue overflow` — 0;
- нативный JPEG уходит в PiP (`PS5 decoder is feeding the PiP`), HTTP-картинка
  отдаётся (`serving first JPEG over HTTP`).

Первоначально это списали на лимит 5 fps и одиночную `Image`-картинку. Более
глубокий разбор полного лога (см. 27l) показал, что в декодер приходило только
~1.5 кадра/с: кадры теряются в приёме RTP. 27j поэтому не выкатывалась на
консоль и была откачена в 27k.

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
2. Запустить именно новый ELF версии **26.12.27o**, дождаться `READY`/`Go Live gateway READY`, войти в голосовой канал Game Base.
   На консоли с direct memory 0 в начале лога должны быть строки
   `[native] direct memory pool=0 KiB` и
   `[native] software H.264 decoder (edge264) selected; module207=...`.
   Строк `initializing AGC before VideoDec2`/`videodec compute memory query`
   быть не должно. При старте watch ожидается
   `[native] software H.264 decoder ready (edge264, 2 threads)`.
   Если в логе `[native] ... native watch disabled`, нативный путь отключён
   (например, файлом `disable_native_watch`) и остаётся только браузер.
3. Сначала проверить нативный путь: Game Base → Discord → **Go Live & Streams**
   → **Watch: Name**, подождать несколько секунд. Браузер для этого не нужен.
   Сессия не должна завершаться через доли секунды после
   `SESSION_DESCRIPTION`: в 27l это был баг беззнаковой разности, с 27m его быть
   не должно. В веб-плеере не должно появляться ложное
   `Video stream interrupted / The PS5 stopped serving the stream`.
   При обновлении PiP не должно быть чёрной вспышки между кадрами: 27o держит
   старый кадр и рисует активный поверх загружающегося. Если картинка застыла на первом
   кадре — значит, RNPS `Image` не вызвал `onLoad`; это нужно зафиксировать.
   В **Voice Overlay → Stream Window Size** проверить **Full Screen** и затем
   **Large** (PiP); переключение должно менять размер картинки на PS5-экране.
   В том же меню Go Live при активном просмотре не должно быть пункта
   `Watch: <этот же стрим>`; должны остаться `Stop watching` и стримы других
   участников.
   Для проверки стабильности 27o сначала оставить PiP, затем отдельно проверить
   **Full Screen**. Если консоль снова зависнет, записать, какой режим был
   включён, была ли открыта вкладка браузера, и последние 30 строк лога.
   Отдельно проверить завершение стрима: когда друг выключит Go Live, в течение
   ~5 секунд watch должен сам закрыться, PiP исчезнуть, а `Stop watching` —
   убраться. В логе при этом ожидается
   `[watch] session ended (error): Stream video stopped`.
   Если payload запущен, когда стрим в DM/group-звонке уже идёт, открыть
   **Go Live & Streams** и подождать 1–2 секунды: в логе должны появиться
   `CALL_CONNECT requested`, `sending OP 13 CALL_CONNECT`, затем
   `CALL_CREATE ... self=1`; после этого стрим должен появиться в меню.
   В Full Screen нажать PS: оверлей должен скрыться по смене controller focus
   (`[gw] controller focus app=...`), после чего доступны Game Base →
   **Voice Overlay → Stream Window Size** и **Stop watching**.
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
   - `[gw] CALL_CONNECT requested channel=...`, `sending OP 13 CALL_CONNECT ...`,
     `CALL_CREATE channel=... voice_states=... self=...` (поиск уже идущего
     звонка)
   - `[gw] controller focus app=...` (смена фокуса при открытии Game Base/PS;
     по ней скрывается Full Screen)
   - `[watch] OP12 video_ssrc=...`
   - `[dave] ...`
   - `[native] software H.264 decoder ready (edge264, 2 threads)` (27o на
     консоли с direct memory 0; на аппаратном пути — логи AGC/VideoDec2)
   - `[native] edge264 input WxH idr=...` (разрешение первого AU сессии)
   - `[native] PS5 decoder is feeding the PiP ...`
   - `[pip] serving first JPEG over HTTP ...`
   - `[pip] HTTP JPEG frames=... avg_fps=...` (средняя частота кадров,
     реально запрошенных PiP-окном; это оценка доставляемых кадров)
   - `[watch] rtp stats: vpkts=... vframes=... vgap=... vreorder=... vtsgap=...
     vidr=... vdrop=... vdave_fail=... vrtx=... ...` каждые 5 секунд. Если
     `vpkts` растёт, а `vframes` резко отстаёт или `vgap`/`vreorder` большие —
     кадры теряются в приёме RTP, а не в декодере.
   - `[native] edge264 frame 1/2/3: ... yavg=...` (yavg около 16 — почти
     чёрный кадр; нормальное видео обычно заметно выше)
   - отсутствие/наличие `[native] H.264 queue overflow; waiting for keyframe`
   При ошибке — последнюю строку `[watch] ...` и `[gw] STREAM_DELETE ...` из лога.
5. Если видео всё ещё «покадрово», в первую очередь смотреть `[watch] rtp stats ...` и `[native] queue overflow`. Для 27o это важнее `avg_fps`: если `vgap`/`vreorder` высокие, нужно чинить приём RTP (reorder/NACK/RTX), а если `vpkts`/`vframes` растут медленно при почти нулевых gap/reorder — источник/SFU не присылает больше кадров. Для 27j отдельно проверялись `[pip] serving first JPEG over HTTP`, `[pip] HTTP JPEG frames=... avg_fps=...`, `[native] edge264 frame ... yavg` и `[native] H.264 queue overflow`; теперь эта сборка откачена. Для 27o при завершении стрима проверить `[watch] session ended (error): Stream video stopped` и отсутствие зависшего `Stop watching`.
6. Если новый билд снова уронит панель, в конце лога искать `FATAL SIGNAL: SIGSEGV/SIGABRT/...`. Если такой строки нет, пришлите последние 30 строк лога и время, когда перестала отвечать панель.
7. Если хочется гарантированно исключить нативный декодер: создать пустой файл
   `/data/discord-ng/disable_native_watch` и перезапустить payload. Тогда
   использоваться будет только браузерный просмотр (и JPEG-релей PiP), включая
   программный Edge264.
8. Защита `native_watch.pending`/`disable_native_watch` относится к
   аппаратному AGC/VideoDec2. На консоли с direct memory 0 в 27o этот путь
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
11. Если на PS5 появился kernel panic: сфотографировать код/экран, указать,
    после чего он возник и повторяется ли он без payload и без native watch.
    Пользовательский `discord-ng.log` системный panic не содержит.

## Изменённые файлы

Основные: `stream/stream_rtp.c/.h`, `stream/stream_view.cpp`, `stream/stream_gw.cpp`, `caves/discord_cave.c`, `caves/shellui_cave.c`, `src/main.c`, `src/hermes_ui.c`, `stream/stream_http.c`, `stream/stream_mp4.c`, `stream/stream_native.cpp`, `web/watch.html`, `src/build_payload.sh`, `probes/rtp_selftest.c`.

Отчёт намеренно отделяет подтверждённые исправления от гипотез и ограничений: после этих изменений сборка готова к проверке на PS5, но без вашего реального лога/аккаунта нельзя гарантировать, что не осталось серверного или сетевого фактора.
