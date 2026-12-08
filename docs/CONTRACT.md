# Контракт обмена — версия 1.9

Версия контракта — `CONTRACT_VERSION` из `device_card.json` (сейчас `1.9`, регистр `0x0109`).
Правила версий и совместимости — стандарт `{ standarts }`, VERSIONING §9, §9.1 (C1–C6).

## Транспорт

- USB-UART (CDC), 115200, конец строки `\r`, `\n` или `\r\n`.

- HTTP в локальной сети или через точку доступа часов: [WEB_UI.md](WEB_UI.md).

Команды — текстовые, одинаковые для терминала и веба: [technical/COMMANDS.md](technical/COMMANDS.md).

## Обязательные элементы (с версии 1.0)

**C1 — объявление.** Команда `ver` (или `version`) доступна всегда, в том числе внутри меню, и
не меняет состояние. Хост отправляет её первой. Ответ — одна строка `ключ=значение`:

```
VER contract=1.0 fw=1.0.0-a build=1.0.0-alpha+20261130.g1a2b3c4 product=801 hw=0.1 mech=1.1 serial=- profile=801_0.1
```

| Ключ | Значение |
| --- | --- |
| `contract` | версия контракта `MAJOR.MINOR` |
| `fw` | версия прошивки человеку (VERSIONING §6) |
| `build` | полная строка сборки с датой и хешем |
| `product` | номер изделия (`PRODUCT_ID`) |
| `hw`, `mech` | ревизии платы и механики, сокращённо |
| `serial` | PIN экземпляра, `-` — нет (макет, образец) |
| `profile` | профиль совместимости, `none` — безопасный режим |

Хост проверяет `product` и `contract`; плата, механика и версия прошивки его не касаются
(NUMBERING §4).

**C2 — «не поддерживается».** Неизвестная команда вне меню получает строку
`ERR UNSUPPORTED <команда>` (за ней — подсказка человеку). Состояние не меняется.

## Изменения контракта

| Версия | Изменение |
| --- | --- |
| 1.17 | Добавлено (совместимо): режим боя `bph 12` (`noon`, только в 00:00 и 12:00, `bell play` играет его мелодию); команды `bhour N`, `bquarter N`, `bnoon N` (мелодии удара, четверти и 12-часового боя: файлы `/bells/hour_N`, `quarter_N`, `noon_N`; 0 — стандартная, для `bnoon` — 12 ударов); в `/api/state` поля `sound.bhour`, `sound.bq`, `sound.noon`; `/api/sd/upload` с `num` заменяет в `/bells` файл `hour_N`/`quarter_N`/`noon_N` того же номера |
| 1.16 | Добавлено (совместимо): `/api/login` и `/api/service/login` отвечают 429 `{"error":"locked","wait":<с>}` после 3 неверных паролей подряд с адреса (блокировка 15 мин) |
| 1.15 | Изменено (совместимо): `wifi`, `wifi2`, `w1`/`w2` принимают SSID до 32 и пароль до 63 символов (было 31/31). Добавлено: в `diag` строка «Подпись прошивки» |
| 1.14 | Добавлено (совместимо): команда `wifi mode on\|time\|off`, в `/api/state` поля `net.mode` (0 — подключаться, 1 — только для времени, 2 — выключен) и `net.win` (идёт подключение ради синхронизации); `ap time 3`; команда `wifi forget 1\|2`; команда `diag` (счётчики сбоев, память, стеки, аварийные сбросы подряд); в `log err` у записи дата, номер загрузки и число повторов. Без заданных сетей клиент Wi-Fi выключен. Изменено: в режимах 1 и 2 запросы со стороны сети Wi-Fi получают отказ (страница 403, API 401) |
| 1.13 | Добавлено (совместимо): команда `tone <Гц> <с> [%]` (проверочный синус или тишина). Убрано: `disp jitter` (служебный замер мерцания) |
| 1.12 | Добавлено (совместимо): в `/api/state` поле `display.vac` (режим отпуска); команды `vac on`, `vac off`, `vac`, `disp jitter` |
| 1.11 | Добавлено (совместимо): `GET /api/pir` (`{"pir":true\|false}`, лёгкий опрос датчика); в `/api/state` поля `display.pirOk` (датчик движения есть), `display.pirMin` (на сколько мин движение включает лампы; 0 — выкл, 255 — до следующего интервала), `display.pirLeft` (лампы горят по движению ещё N с; -1 — не по движению); команда `pir time`. Убрано: `pir test on\|off`, `display.pirPin` (временный режим проверки) |
| 1.10 | Добавлено (совместимо): в `/api/state` поля `display.preview` (лампы горят 5 с из-за настройки подсветки), `display.toSleep` (уход в сон: антиотравление и затухание), `display.boot` (показ 5 с после включения в часы сна), `display.pir`, `pirN`, `pirPin` (проверка датчика движения, временно), `net.apMin` (время работы точки доступа, мин; 0 — без ограничения), `net.apLeft` (с до выключения; -1 — без ограничения), `time.rules`, `time.mRules` (проверка и ручные правила перехода на летнее время); команды `ap time`, `pir`, `pir test on\|off` |
| 1.9 | Добавлено (совместимо): `svc lamps reset`, `rtc cal`; в `/api/state` поля `device.lampHours`, `lampDate`, `aging`, `agingPpm`, `agingEval`, `agingBase`, `dsBad`, `time.approx`; команды `rgb …`, `svc rgb 0\|1`; поля `device.ledMod`, `display.ledOn`, `ledBr`, `ledNow`, `ledAuto`, `ledColor`, `ledCount`, `alarmLit`; команды `alr 1\|2 on\|off`, `sd bench`, `sd mmc <кГц>`, `disp bits <hex>`; поле `alarms[].ramp`. Изменено: `a2d` с пустым списком дней отклоняется |
| 1.8 | Добавлено (совместимо): `net pass <новый>|clear` (только кабель), HTTP `/api/password {old,new}`, команда `light`; в `/api/state` поля `device.needPass`, `device.lightOk`, `device.lux`, `display.bright`. Изменено: пороги `mbe`/`sbe` и `display.brMin/brMax` — в люксах |
| 1.7 | Добавлено (совместимо): `svc id pinset <PIN> [плата]`; `greet a N` (мелодия будильника как приветствие); в `/api/state` поле `device.productName`. Убрано из веба: выбор управления (`svc ui` — задаёт профиль платы) |
| 1.6 | Добавлено (совместимо): `svc id set <изделие> <плата> <механика> [PIN]` и `svc id pin <PIN>` — однократно, пока не записано; в `/api/state` поле `device.provisioned`. Изменено: `svc counters reset` — только по кабелю; `bell play` играет бой наступающего часа |
| 1.5 | Добавлено (совместимо): `svc light 1|0` (модуль «датчик света»); в `/api/state` поле `device.lightMod` |
| 1.4 | Добавлено (совместимо): команды `alv 1|2 N`, `al play N [1|2]`, `bell play`, `greet 0|std|N|play`; HTTP `/api/sd/list`, `/api/sd/upload?path=&num=`, `/api/sd/delete`; в `/api/state` поля `alarms[].vol`, `sound.greet` |
| 1.3 | Добавлено (совместимо): команда `tf 12` / `tf 24` (формат времени на лампах); в `/api/state` поля `time.h12`, `display.lit` |
| 1.2 | Добавлено (совместимо): команды `sd`, `disp wake`, `disp sched`; `bta HH-HH [HH2-HH2]` — второй интервал боя; `daw`/`dah` принимают «до полудня» и «после полудня» (`0-12 12-24`); в `/api/state` поля `sound.bellFrom2/bellTo2`, `display.schedOn/userWake` |
| 1.1 | Добавлено: HTTP API (`/api/state`, `/api/cmd`, `/api/wifi/scan`, `/api/update`, вход); команды `tz set/presets/offset`, `log`, `log err`, `log clear`, `net`, `ap on`, `disp fx`, `svc …`, `al play/stop`, `wifi "SSID" пароль`; `bph hour/half/quarter/off`. Удалены команды BLE (`bon`, `boff`, `bdbg`) — BLE убран из изделия |
| 1.0 | Первая версия: команда `ver`, ответ `ERR UNSUPPORTED`; текстовые команды консоли и меню как есть |
