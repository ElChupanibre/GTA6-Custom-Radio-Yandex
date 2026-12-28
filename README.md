# GTA6 Custom Radio — Яндекс Музыка

Неофициальный форк [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) от [kunaiss](https://github.com/kunaiss). В этой сборке оставлена только Яндекс Музыка: треки из «Мне нравится» и ваши плейлисты. Локальные файлы, YouTube, интернет-радио, Plex, Subsonic, Spotify, Apple Music, TIDAL и Media app отключены и скрыты из меню.

> **English:** An unofficial fork of [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) focused only on Yandex Music. The original project is by kunaiss and is licensed under GPL-3.0. Download the latest build from [Releases](https://github.com/ElChupanibre/GTA6-Custom-Radio-Yandex/releases/latest). The installation guide below is in Russian.

[Скачать последний релиз](https://github.com/ElChupanibre/GTA6-Custom-Radio-Yandex/releases/latest) · [Оригинальный проект](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) · [Настройки](SETTINGS.md) · [Исходники](https://github.com/ElChupanibre/GTA6-Custom-Radio-Yandex)

![Станция «Яндекс Музыка» на радиоколесе, HUD и панель управления](docs/screenshot-yandex.jpg)

## Что умеет

- Станция **«Яндекс Музыка»** со значком Яндекс Музыки.
- **«Мне нравится»** — все треки из одноимённого плейлиста.
- **Ваши плейлисты** — все сразу (`playlist=*`) или выбранные по названию/номеру.
- Обложки, прогресс, перемотка, громкость, повтор, перемешивание и HUD.
- **Stations**: источники Яндекс Музыки можно превратить в отдельные станции на радиоколесе.
- **World radios**: станцию слышно у других машин и в мире.
- Управление с клавиатуры и геймпада, раскладки и переназначение клавиш.

Локальная музыка, YouTube, интернет-радио, Plex, Subsonic, Spotify, Apple Music, TIDAL и Media app в этой сборке не запускаются; их настройки скрыты. Исходные модули остались в проекте, но не используются.

## Требования

- Windows.
- GTA VI 1.0.2.1 и совместимый с VISE раннер (например, Vodka).
- Установленный **VISE** ([проект VISE](https://github.com/letilav0/VISE)). Проверялось на Vodka + VISE 1.2.0.
- Аккаунт Яндекс Музыки и OAuth-токен.
- Для установки из релиза больше ничего не нужно; для сборки из исходников — Visual Studio Build Tools, CMake, Rust/Cargo и VISE SDK.

## Установка

Папка установки у разных раннеров разная (`C:\vodka`, другой диск, папка с профилем и т.п.), поэтому путь нигде не жёстко прописан.

1. Установите VISE в папку раннера, если он ещё не установлен.
2. Скачайте ZIP из [Releases](https://github.com/ElChupanibre/GTA6-Custom-Radio-Yandex/releases/latest) и распакуйте его в любую папку.
3. Запустите **`Install-Yandex.cmd`** из распакованного архива.
4. В окне выбора укажите папку раннера — туда, где лежат `xinput1_4.dll` и папка `plugins` (для Vodka это может быть `C:\vodka`).
5. Установщик скопирует плагин, данные и `tools`, а затем предложит получить токен Яндекс Музыки. Следуйте ссылке и введите код из окна.
6. Запустите игру и выберите на радиоколесе **«Яндекс Музыка»**.

Установщик **не перезаписывает** уже существующие `radio.ini`, `yandex.ini` и `logo.png`. Поэтому его можно повторно запускать для обновления — токен, настройки и ваш логотип сохранятся.

### Если не хотите запускать установщик

1. Скопируйте `plugins\gta6-custom-radio.asi` и папку `plugins\gta6-custom-radio` в `<папка_раннера>\plugins\`.
2. Скопируйте папку `tools` в `<папка_раннера>\tools` — тогда скрипт токена сам найдёт `yandex.ini`.
3. Запустите `<папка_раннера>\tools\Get-Yandex-Token.cmd` (двойной щелчок) или вставьте токен в `yandex.ini` вручную.
4. Запустите игру.

При обновлении вручную не заменяйте свои `plugins\gta6-custom-radio\radio.ini`, `yandex.ini` и `logo.png` — достаточно обновить `.asi` и остальные файлы.

### Токен без ввода путей

`tools\Get-Yandex-Token.cmd` сам ищет `plugins\gta6-custom-radio\yandex.ini` рядом с папкой `tools`. Если скрипт находится в `<папка_раннера>\tools`, путь вводить не нужно.

Если папка `tools` лежит не рядом с `plugins`, есть два способа:

- перетащить файл `yandex.ini` на `Get-Yandex-Token.cmd`;
- выполнить команду с явным путём:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\yandex-token.ps1 -Ini "<путь_к_раннеру>\plugins\gta6-custom-radio\yandex.ini"
```

Токен не нужно получать заново при изменении плейлистов. Мод читает их при каждом запуске игры; после правок в Яндекс Музыке просто перезапустите GTA. Новый токен нужен только если в `radio.log` появились ошибки `401`/`403` или вы сменили аккаунт.

## Настройка Яндекс Музыки

`plugins\gta6-custom-radio\yandex.ini`:

| Параметр | По умолчанию | Что делает |
|---|---|---|
| `token` | пусто | OAuth-токен Яндекс Музыки |
| `liked` | `1` | Добавляет источник «Мне нравится» |
| `playlist` | `*` | Все плейлисты. Для выбранных добавьте строки `playlist=Название` |
| `cache_mb` | `2048` | Сколько МБ треков держать в `cache\yandex` |
| `retry_s` | `30` | Пауза перед повтором, если Яндекс недоступен |

Пример выбранных плейлистов:

```ini
playlist=Дорога
playlist=Для работы
```

Токен даёт доступ к аккаунту. Не публикуйте свой `yandex.ini` и не пересылайте токен.

## Управление

| Действие | Клавиатура | Геймпад |
|---|---|---|
| Следующий / предыдущий трек | `End` / `Home` | D-pad вверх / вниз |
| Пауза / продолжить | `Pause` | по умолчанию не назначено |
| Перемотка | `O` / `U` | `RT` / `LT` |
| Громкость | `=` / `-` | `Y` / `B` |
| Следующий источник | `Page Down` | `X` / `Square` |
| Предыдущий источник | `Page Up` | по умолчанию не назначено |

На геймпаде кнопки работают при открытом радиоколесе или на экране динамика. Все привязки меняются в **Pause → Custom Radio Settings → Controls**.

## Настройки в игре

**Pause → Custom Radio Settings**:

- **Sources → Your sources** — включить или выключить «Мне нравится» и отдельные плейлисты.
- **Controls** — переназначить клавиши и кнопки, выбрать раскладку.
- **Playback & volume** — громкость, shuffle, повтор, выравнивание громкости.
- **Wheel & appearance** — HUD, обложки, тексты, Radio Clock.
- **Stations** — отдельные станции из источников Яндекс Музыки.
- **World radios** — как станцию слышно у других машин и в мире.

Часть общих настроек из оригинала (`SETTINGS.md`) в этой сборке отключена вместе с источниками. Полный список настроек Яндекса и управления — в [README.txt](package/README.txt) внутри релизного архива или в [yandex.ini](package/plugins/gta6-custom-radio/yandex.ini).

## Если что-то не работает

1. Проверьте, что VISE установлен и плагин `gta6-custom-radio.asi` лежит в `<папка_раннера>\plugins`.
2. В `<папка_раннера>\vise.log` найдите признак загрузки плагина.
3. В `<папка_раннера>\plugins\gta6-custom-radio\radio.log` ищите строки `yandex:`.
4. Ошибка `401`/`403` — перевыпустите токен.
5. Если установщик не находит VISE, убедитесь, что выбрана папка, где лежат `xinput1_4.dll` или `vise_core.dll`.

В этой сборке используется неофициальный API `api.music.yandex.net`. Яндекс может его изменить. Бесплатный аккаунт получает обычное качество; для части треков и lossless может понадобиться Яндекс Музыка Плюс. Треки, которые Яндекс отдаёт только как 30-секундное превью, пропускаются. «Моя волна» и поиск не подключены.

## Сборка из исходников

Нужны Visual Studio Build Tools, CMake, Rust/Cargo и VISE SDK. Команды и требования из оригинала:

```powershell
cmake -S . -B build -A x64 -DVISE_ROOT=<путь_к_checkout_VISE>
cmake --build build --config Release
```

Результат: `build\modules\Release\gta6-custom-radio.asi`. Подробнее — в [оригинальном README](docs/UPSTREAM_README.md#building-from-source). Для этого проекта в CMake уже добавлены `src/yandex.cpp`, тесты Яндекса и сборка опции `GTA6CR_YANDEX_ONLY`.

## Благодарности и лицензия

- [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) — оригинальный проект, автор [kunaiss](https://github.com/kunaiss) и его участники.
- [VISE](https://github.com/letilav0/VISE) — платформа плагинов и оверлея.
- MinHook, NativeUI, dr_mp3/dr_flac/dr_wav/stb_vorbis и другие компоненты — под своими лицензиями (см. файлы `LICENSE-*` в релизе и репозитории).
- Интеграция Яндекс Музыки и сборка только с Яндекс Музыкой: [ElChupanibre](https://github.com/ElChupanibre).

Проект распространяется под **GPL-3.0**, как и оригинал. Исходный код находится в этом репозитории; при распространении бинарников сохраняйте лицензию и возможность получить исходники.

Этот проект не связан с Rockstar Games, Take-Two Interactive, Яндексом и автором оригинала. GTA VI — товарный знак Rockstar Games; Яндекс Музыка и её значок — товарные знаки Яндекс LLC. Значок используется только как логотип станции в этом неофициальном моде.
