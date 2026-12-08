#include "console_io.h"
#include "led_strip.h"
#include "command_handler.h"
#include "config.h"
#include "motion_sensor.h"
#include "brightness_control.h"
#include "time_utils.h"
#include "alarm_handler.h"
#include "hardware.h"
#include "menu/menu_manager.h"
#include "engineering_menu.h"
#include "ota_manager.h"
#include "audio_task.h"
#include "chime_scheduler.h"
#include "light_sensor.h"
#include "rtc_calibration.h"
#include "runtime_counter.h"
#include "net_manager.h"
#include "diag.h"
#include "event_log.h"
#include "engineering_menu.h"
#include "display/nixie_6_spi.h"
#include "identity.h"
#include "platform_profile.h"
#include "version.h"
#include "version_config.h"
#include <esp_system.h>
#include <esp_task_wdt.h>

// Объявляем внешние переменные
extern WiFiUDP ntpUDP;
extern NTPClient *timeClient;
extern HardwareSource currentTimeSource;
extern bool ds3231_available;
extern void processSecondTick();
extern void runAntiPoisonNow();

// Контракт обмена (VERSIONING §9; описание — docs/CONTRACT.md).
// C1: устройство объявляет версию контракта командой ver, доступной всегда (и внутри меню).
// Строка машиночитаемая, ключ=значение через пробел; человеку — версия по VERSIONING §6.
static void printContractVersionLine() {
    const DeviceIdentity& id = identityGet();
    char hw[16];
    char mech[16];
    identityFormatHw(id.hw_revision, hw, sizeof(hw));
    identityFormatMech(id.mech_revision, mech, sizeof(mech));
    const VariantBinding* b = platformGetBinding();
    String line = String("VER contract=") + ((CFG_CONTRACT_VERSION >> 8) & 0xFF) + "." + (CFG_CONTRACT_VERSION & 0xFF) +
                  " fw=" + FW_VERSION_STR + " build=" + FW_VERSION_FULL +
                  " product=" + String(id.product_id) + " hw=" + hw + " mech=" + mech +
                  " serial=" + (id.unit_serial[0] ? id.unit_serial : "-") +
                  " profile=" + (b ? b->profile : "none");
    Console.println(line);
}

// C2: неизвестная команда — стандартный ответ «не поддерживается», без смены состояния.
static void printUnsupported(const String& command) {
    const String line = String("ERR UNSUPPORTED ") + command;
    Console.println(line);
}

void handleCommand(String command) {
    command.trim();
    String lowerCommand = command;
    lowerCommand.toLowerCase();

    if (lowerCommand.equals("ver") || lowerCommand.equals("version")) {
        printContractVersionLine();
        return;
    }

    if (command.equalsIgnoreCase("reset") || command.equalsIgnoreCase("rst") || command.equalsIgnoreCase("reboot")) {
        Console.println("\n[SYSTEM] Перезагрузка...");
        configFlush();
        (void)runtimeCounterSaveNow();
        delay(100);
        otaConfirmIfPending();   // плановая перезагрузка: эта прошивка рабочая
        ESP.restart();
        return;
    }
    // Журнал: log — последние ~16 КБ вывода, log err — ошибки и аварийные перезагрузки (флеш)
    if (lowerCommand.equals("log")) {
        // В веб-ответ влезает ~8 КБ: туда отдаём хвост журнала (самое свежее), по кабелю — весь
        eventLogPrintRecent(Console.isCapturing() ? 7000 : 16384);
        return;
    }
    if (lowerCommand.equals("log err")) {
        eventLogPrintErrors();
        return;
    }
    if (lowerCommand.equals("diag")) {   // счётчики сбоев, память, стеки, остановки цикла
        diagPrint();
        return;
    }
    if (lowerCommand.equals("log clear")) {
        eventLogClearErrors();
        return;
    }
    // Пароль раздела «Сервис» — с учётом регистра (только по кабелю: веб эту команду не пропускает)
    if (lowerCommand.equals("svc pass") || lowerCommand.startsWith("svc pass ")) {
        String pw = command.length() > 9 ? command.substring(9) : String("");
        pw.trim();
        if (pw.length() >= sizeof(config.service_password)) {
            Console.printf("ERR пароль до %u символов\n", static_cast<unsigned>(sizeof(config.service_password) - 1));
            return;
        }
        strlcpy(config.service_password, pw.c_str(), sizeof(config.service_password));
        saveConfig();
        Console.println(pw.length() ? "[SVC] Пароль сервиса задан" : "[SVC] Пароль сервиса убран (раздел открыт)");
        return;
    }
    if (ledStripCommand(lowerCommand)) {   // подсветка: rgb …
        return;
    }
    if (engineeringServiceCommand(lowerCommand)) {
        return;
    }
    // Прослушать мелодию будильника / остановить
    if (lowerCommand.startsWith("al play ")) {
        // al play N [1|2] — второй аргумент: чей будильник (его громкость)
        String rest = lowerCommand.substring(8);
        rest.trim();
        const int sp = rest.indexOf(' ');
        const int n = (sp < 0 ? rest : rest.substring(0, sp)).toInt();
        const int who = sp < 0 ? 1 : rest.substring(sp + 1).toInt();
        chimeSchedulerCancel();   // играет то, что запустили позже
        // Прослушивание звучит как настоящий звонок: с нарастанием, если оно включено у этого будильника
        audioAlarmRamp(config.alarm_ramp_mask & (who == 2 ? 0x02 : 0x01));
        if (n >= 1 && n <= 99 && audioPlayAlarmMelody(static_cast<uint8_t>(n), who == 2 ? 2 : 1)) {
            Console.printf("Мелодия %d\n", n);
        } else {
            Console.println("ERR не удалось воспроизвести (звук выключен или нет файла)");
        }
        return;
    }
    // Громкость будильника N: alv 1 70 (меняет звук и во время прослушивания)
    // Нарастание громкости будильника за 15 с: alr 1|2 on|off
    if (lowerCommand.startsWith("alr ")) {
        const int n = lowerCommand.substring(4, 5).toInt();
        const String v = lowerCommand.substring(6);
        if ((n != 1 && n != 2) || (v != "on" && v != "off")) {
            Console.println("ERR alr: alr 1|2 on|off");
            return;
        }
        const uint8_t bit = (n == 1) ? 0x01 : 0x02;
        if (v == "on") config.alarm_ramp_mask |= bit;
        else config.alarm_ramp_mask &= static_cast<uint8_t>(~bit);
        saveConfig();
        Console.printf("Будильник %d: нарастание громкости %s\n", n, v == "on" ? "включено" : "выключено");
        return;
    }
    if (lowerCommand.startsWith("alv ")) {
        const int sp = lowerCommand.indexOf(' ', 4);
        const int n = lowerCommand.substring(4, sp < 0 ? lowerCommand.length() : sp).toInt();
        const long v = sp < 0 ? -1 : lowerCommand.substring(sp + 1).toInt();
        if ((n != 1 && n != 2) || v < 0 || v > 100) {
            Console.println("ERR alv: alv 1|2 0..100");
            return;
        }
        if (n == 1) config.alarm_volume = static_cast<uint8_t>(v);
        else config.alarm2_volume = static_cast<uint8_t>(v);
        saveConfig();
        Console.printf("Громкость будильника %d: %ld%%\n", n, v);
        return;
    }
    // Прослушать бой и приветствие
    if (lowerCommand.equals("bell play")) {
        // бой наступающего часа: четверти (если режим четвертной/получасовой) и удары по 12-часовой шкале
        const time_t loc = utcToLocal(getCurrentUTCTime());
        tm lt{};
        gmtime_r(&loc, &lt);
        audioStopPlayback();   // прослушивание боя прерывает текущий звук, иначе бой ждал бы конца трека
        const uint8_t h = chimeSchedulerPreviewNextHour(lt);
        if (config.chimes_per_hour == 12) {
            Console.println(config.noon_melody ? "Бой: мелодия 12-часового боя" : "Бой: 12 ударов (мелодия 12-часового боя не выбрана)");
            return;
        }
        Console.printf("Бой на %u:00: %s%u удар(ов)\n", static_cast<unsigned>((lt.tm_hour + 1) % 24),
                       config.chimes_per_hour == 4 ? "4 четверти + " : "",
                       static_cast<unsigned>(h));
        return;
    }
    // Прослушать мелодию 12-часового боя в любом режиме
    if (lowerCommand.equals("bell noon")) {
        audioStopPlayback();
        chimeSchedulerPreviewNoon();
        Console.println(config.noon_melody ? "Мелодия 12-часового боя: воспроизведение" : "Мелодия 12-часового боя не выбрана: 12 ударов");
        return;
    }
    // Приветствие при включении: greet 0 (нет) | greet std (стандартное) | greet N (/system/system_N) | greet play
    if (lowerCommand.startsWith("greet")) {
        String arg = lowerCommand.substring(5);
        arg.trim();
        if (arg.equals("play")) {
            chimeSchedulerCancel();
            Console.println(audioPlayGreeting() ? "Приветствие: воспроизведение" : "ERR приветствие выключено");
            return;
        }
        // greet a N — мелодия будильника N в роли приветствия (хранится как 100+N)
        long n = -1;
        if (arg.equals("std")) n = 255;
        else if (arg.startsWith("a ")) { const long a = arg.substring(2).toInt(); if (a >= 1 && a <= 99) n = 100 + a; }
        else if (arg.length()) { n = arg.toInt(); if ((n == 0 && !arg.equals("0")) || n > 99) n = -1; }
        if (!(n == 255 || (n >= 0 && n <= 99) || (n >= 101 && n <= 199))) {
            Console.println("ERR greet: 0 | std | N (системный) | a N (мелодия будильника) | play");
            return;
        }
        config.startup_melody = static_cast<uint8_t>(n);
        config.startup_sound_enabled = n != 0;
        saveConfig();
        if (n == 0) Console.println("Приветствие: нет");
        else if (n == 255) Console.println("Приветствие: стандартное");
        else if (n > 100) Console.printf("Приветствие: мелодия будильника %ld\n", n - 100);
        else Console.printf("Приветствие: системный звук %ld\n", n);
        return;
    }
    // Проверка щелчков: чистый синус или тишина (0 Гц) при работающей шине, без карты.
    // tone <Гц> <секунд> [громкость %]
    if (lowerCommand.startsWith("tone ")) {
        int hz = 0, sec = 0, vol = 20;
        const int n = sscanf(lowerCommand.c_str() + 5, "%d %d %d", &hz, &sec, &vol);
        if (n < 2 || hz < 0 || hz > 20000 || sec < 1 || sec > 60 || vol < 0 || vol > 100) {
            Console.println("ERR tone <0..20000 Гц> <1..60 с> [0..100 %]");
            return;
        }
        chimeSchedulerCancel();
        if (!audioTaskIsRunning()) audioTaskStart();
        if (audioPlayTestTone(static_cast<uint16_t>(hz), static_cast<uint16_t>(sec * 1000), static_cast<uint8_t>(vol))) {
            Console.printf("Тон %d Гц, %d с, %d%% (буферов DMA отыграно всего: %lu)\n", hz, sec, vol,
                           static_cast<unsigned long>(audioTxDoneTotal()));
        } else {
            Console.println("ERR звук выключен");
        }
        return;
    }
    if (lowerCommand.equals("al stop")) {
        alarmStopRinging();
        chimeSchedulerCancel();
        audioStopPlayback();
        Console.println("Воспроизведение остановлено");
        return;
    }
    if (lowerCommand.equals("rtc cal")) {
        rtcCalPrintInfo();
        return;
    }
    if (lowerCommand.equals("light")) {
        lightSensorPrintInfo();
        return;
    }
    // Скорость чтения карты: самый большой WAV в /alarms читается так же, как при воспроизведении
    // (по 1 КБ подряд), затем крупными блоками. Худшая пауза чтения должна быть меньше запаса I2S (~93 мс).
    if (lowerCommand.equals("sd bench")) {
        if (audioIsPlaying()) {
            Console.println("ERR идёт воспроизведение — остановите звук (al stop)");
            return;
        }
        audioPrintSdInfo();   // заодно подключает карту
        fs::FS& fs = audioSdFs();
        File dir = fs.open("/alarms");
        String best;
        size_t bestSize = 0;
        for (File f = dir ? dir.openNextFile() : File(); f; f = dir.openNextFile()) {
            if (!f.isDirectory() && f.size() > bestSize) { bestSize = f.size(); best = f.path(); }
        }
        if (!bestSize) {
            Console.println("ERR нет файлов в /alarms");
            return;
        }
        static uint8_t buf[16384];
        const size_t chunks[2] = {1024, sizeof(buf)};
        for (size_t c : chunks) {
            File f = fs.open(best);
            if (!f) { Console.println("[ERR] SD: файл не открылся"); Console.println("ERR файл не открылся"); return; }
            f.seek(bestSize / 3);
            uint32_t total = 0, worstUs = 0, fails = 0, reads = 0;
            const uint32_t t0 = micros();
            while (micros() - t0 < 2000000 && f.available()) {
                const uint32_t r0 = micros();
                const size_t n = f.read(buf, c);
                const uint32_t dt = micros() - r0;
                if (n != c) ++fails;
                if (dt > worstUs) worstUs = dt;
                total += n;
                ++reads;
                esp_task_wdt_reset();
            }
            const uint32_t us = micros() - t0;
            f.close();
            Console.printf("[SD] Блок %u Б: %lu КБ/с, чтений %lu, худшее %lu мкс, коротких %lu\n",
                           static_cast<unsigned>(c), static_cast<unsigned long>(us ? total * 1000ULL / us : 0),
                           static_cast<unsigned long>(reads), static_cast<unsigned long>(worstUs),
                           static_cast<unsigned long>(fails));
        }
        Console.printf("[SD] Файл %s, %u КБ. Звуку нужно 176 КБ/с, худшее чтение — меньше 90000 мкс\n", best.c_str(),
                       static_cast<unsigned>(bestSize / 1024));
        return;
    }
    if (lowerCommand.startsWith("sd mmc ")) {
        const long khz = lowerCommand.substring(7).toInt();
        if (khz < 400 || khz > 40000) {
            Console.println("ERR sd mmc 400..40000 (кГц)");
            return;
        }
        Console.printf("[SD] SDMMC %ld кГц: %s\n", khz, audioSdSetMmcKhz(static_cast<uint32_t>(khz)) ? "подключена" : "не подключилась");
        return;
    }
    if (lowerCommand.equals("sd")) {
        audioPrintSdInfo();
        return;
    }
    // Пароль доступа по сети — только по кабелю: net pass <новый> | net pass clear (сброс: снова первое
    // включение — веб попросит придумать пароль, OTA выключена до этого)
    if (lowerCommand.startsWith("net pass")) {
        String pw = command.length() > 9 ? command.substring(9) : String("");
        pw.trim();
        if (pw.equalsIgnoreCase("clear")) pw = "";
        if (lowerCommand.equals("net pass") || !setAccessPassword(pw.c_str())) {
            Console.println("ERR net pass <8-32 символа без пробелов> | net pass clear");
            return;
        }
        otaApplyPassword();
        Console.println(pw.length() ? "[NET] Пароль доступа изменён" : "[NET] Пароль доступа сброшен: при входе в веб попросит задать новый");
        return;
    }
    if (lowerCommand.equals("net")) {
        netPrintStatus();
        return;
    }
    if (motionHandleCommand(lowerCommand)) return;
    if (lowerCommand.equals("ap on")) {
        netApOn();
        return;
    }
    // wifi mode on|time|off — работа Wi-Fi: подключаться к сети / только для синхронизации времени / выключен
    if (lowerCommand.startsWith("wifi mode")) {
        String a = lowerCommand.substring(9);
        a.trim();
        static const char* const names[] = {"подключаться к сети", "только для синхронизации времени", "выключен"};
        if (a.length() == 0) {
            Console.printf("Работа Wi-Fi: %s\n", names[netWifiMode()]);
            return;
        }
        const int m = a == "on" ? 0 : a == "time" ? 1 : a == "off" ? 2 : -1;
        if (m < 0) {
            Console.println("ERR wifi mode on|time|off");
            return;
        }
        netSetWifiMode(static_cast<uint8_t>(m));
        Console.printf("Работа Wi-Fi: %s (применится через 1,5 с)\n", names[m]);
        return;
    }
    // ap time <мин> — сколько работает точка доступа после включения и последнего действия; 0 — без ограничения
    if (lowerCommand.startsWith("ap time ")) {
        String a = lowerCommand.substring(8);
        a.trim();
        const long m = (a == "off" || a == "unlim") ? 0 : a.toInt();
        if ((a != "0" && m == 0 && a != "off" && a != "unlim") || !netApMinutesValid(m)) {
            Console.println("Время точки доступа: 3, 5, 10, 15, 30, 45, 60 мин или 0 — без ограничения");
            return;
        }
        config.ap_minutes = static_cast<uint8_t>(m);
        saveConfig();
        if (m) Console.printf("Точка доступа работает %ld мин после включения и после последнего действия через неё\n", m);
        else Console.println("Точка доступа работает без ограничения");
        return;
    }
    // Длительность плавной смены цифр — доступна и вне инженерного меню (для веба)
    if (lowerCommand.startsWith("disp fx ")) {
        String arg = lowerCommand.substring(8);
        arg.trim();
        long ms = arg.equals("on") ? 150 : arg.equals("off") ? 0 : -1;
        if (ms < 0 && arg.length() > 0 && arg.length() <= 3) {
            bool digits = true;
            for (size_t i = 0; i < arg.length(); ++i) digits = digits && isDigit(arg[i]);
            if (digits) ms = arg.toInt();
        }
        if (ms < 0 || ms > NIXIE6_TRANSITION_MAX_MS) {
            Console.printf("ERR disp fx: 0..%d\n", NIXIE6_TRANSITION_MAX_MS);
            return;
        }
        config.soft_transition_ms = static_cast<uint16_t>(ms);
        nixie6SetTransitionDurationMs(config.soft_transition_ms);
        saveConfig();
        Console.printf("[DISP][FX] Мягкая смена цифр: %ld мс\n", ms);
        return;
    }
    // Формат времени на лампах: tf 12 / tf 24
    if (lowerCommand.equals("tf 12") || lowerCommand.equals("tf 24")) {
        config.time_12h = lowerCommand.endsWith("12") ? 1 : 0;
        saveConfig();
        Console.printf("[DISP] Формат времени: %s\n", config.time_12h ? "12 часов (AM/PM)" : "24 часа");
        return;
    }
    // Сон дисплея: disp wake — включить лампы до следующего интервала, disp sched — снова по расписанию
    if (lowerCommand.equals("disp wake")) {
        if (vacationActive()) Console.println("ERR режим отпуска: сначала выключите его (vac off)");
        else if (!displayWakeByUser("команда")) Console.println("[DISP] Лампы и так включены");
        return;
    }
    // Проверка выходов служебного байта: disp bits 40 — добавить бит 0x40 к кадрам; disp bits 0 — снять
    // Режим отпуска: vac on | vac off | vac — состояние
    if (lowerCommand.equals("vac") || lowerCommand.equals("vac on") || lowerCommand.equals("vac off")) {
        if (!lowerCommand.equals("vac")) vacationSet(lowerCommand.endsWith("on"), "команда");
        Console.println(vacationActive() ? "[VAC] Режим отпуска: включён (лампы, подсветка, звук и датчики выключены)"
                                         : "[VAC] Режим отпуска: выключен");
        return;
    }
    // Проверка ламп: disp br 25..100 — яркость ламп вручную (до перезапуска), disp br auto — по датчику
    if (lowerCommand.startsWith("disp br ")) {
        String a = lowerCommand.substring(8);
        a.trim();
        const int v = a == "auto" ? 0 : a.toInt();
        if (a != "auto" && (v < 25 || v > 100)) {
            Console.println("ERR disp br 25..100 | auto");
            return;
        }
        brightnessForceTest(static_cast<uint16_t>(v * 10));
        Console.printf("[DISP] Яркость ламп: %s\n", v ? (String(v) + "% (проверка)").c_str() : "по датчику");
        return;
    }
    if (lowerCommand.startsWith("disp bits")) {
        String arg = lowerCommand.substring(9);
        arg.trim();
        if (arg.startsWith("0x")) arg = arg.substring(2);
        bool ok = arg.length() >= 1 && arg.length() <= 2;
        for (size_t i = 0; ok && i < arg.length(); ++i) ok = isHexadecimalDigit(arg[i]);
        if (!ok) {
            Console.printf("[DISP] Проверочные биты: 0x%02X. Задать: disp bits <00..FF>\n", nixie6GetTestFlags());
            return;
        }
        nixie6SetTestFlags(static_cast<uint8_t>(strtoul(arg.c_str(), nullptr, 16)));
        Console.printf("[DISP] Проверочные биты служебного байта: 0x%02X (не сохраняется)\n", nixie6GetTestFlags());
        return;
    }
    if (lowerCommand.equals("disp sched")) {
        displayReturnToSchedule();
        return;
    }
    // OTA открыта постоянно, пока есть сеть; ota off — выключить (до ota on)
    if (lowerCommand.startsWith("ota on")) {
        otaSetAuto(true);
        if (otaIsEnabled() || otaEnable(0)) {
            Console.println("\n[OTA] Открыто постоянно");
        } else {
            Console.println("\n[OTA] WiFi недоступен; OTA откроется при подключении");
        }
        return;
    }
    if (lowerCommand.startsWith("ota off")) {
        otaSetAuto(false);
        otaDisable();
        return;
    }
    if (lowerCommand.startsWith("ota status")) {
        if (otaIsEnabled()) {
            const uint32_t left = otaSecondsLeft();
            if (left) Console.printf("[OTA] ON, окно: %lu сек\n", static_cast<unsigned long>(left));
            else Console.println(otaIsBusy() ? "[OTA] ON, идёт приём прошивки" : "[OTA] ON, открыто постоянно");
        } else {
            Console.println("[OTA] OFF");
        }
        return;
    }
    if (command.equalsIgnoreCase("antipoison") || command.equalsIgnoreCase("a")) {
        runAntiPoisonNow();
        return;
    }

    // Если в режиме меню - передаём в менеджер меню
    if (inMenuMode) {
        switch (currentMenuState) {
            case MENU_MAIN: handleMainMenu(command); break;
            case MENU_TIME: handleTimeMenu(command); break;
            case MENU_ALARMS: handleAlarmMenu(command); break;
            case MENU_WIFI: handleWifiMenu(command); break;
            case MENU_DISPLAY: handleDisplayMenu(command); break;
            case MENU_INFO: handleInfoMenu(command); break;
            case MENU_CONFIG: handleConfigMenu(command); break;
            case MENU_ENGINEERING: handleEngineeringMenu(command); break;
            default: break;
        }
        return;
    }
    
    // Базовые команды (работают без меню)
    if (command.equals("help") || command.equals("?")) {
        printQuickHelp();
    }
    else if (command.equals("time") || command.equals("t")) {
        printTime();
    }
    else if (command.equals("menu") || command.equals("m")) {
        enterMenuMode();
    }
    else if (command.equals("em")) {
        enterEngineeringMenu();
    }
    else if (command.equals("sync")) {
        if (otaIsBusy()) {
            Console.println("[SYNC] Отложено: идёт приём прошивки по OTA");
            return;
        }
        netRequestTimeSync(true);
    }
    // Команды установки UTC времени и даты
    else if (command.startsWith("set UTC T ") || command.startsWith("SUT ")) {
        String timeStr = command.startsWith("set UTC T ") ? command.substring(10) : command.substring(4);
        if (setManualTime(timeStr)) {
            processSecondTick();
        }
    }
    else if (command.startsWith("set UTC D ") || command.startsWith("SUD ")) {
        String dateStr = command.startsWith("set UTC D ") ? command.substring(10) : command.substring(4);
        if (setManualDate(dateStr)) {
            processSecondTick();
        }
    }
    // Команды установки локального времени и даты
    else if (command.startsWith("set local T ") || command.startsWith("SLT ")) {
        String timeStr = command.startsWith("set local T ") ? command.substring(12) : command.substring(4);
        if (setManualLocalTime(timeStr)) {
            processSecondTick();
        }
    }
    else if (command.startsWith("set local D ") || command.startsWith("SLD ")) {
        String dateStr = command.startsWith("set local D ") ? command.substring(12) : command.substring(4);
        if (setManualLocalDate(dateStr)) {
            processSecondTick();
        }
    }
    // Команды автосинхронизации
    else if (command.equalsIgnoreCase("auto sync en") || command.equalsIgnoreCase("ASE")) {
        config.time_config.auto_sync_enabled = true;
        saveConfig();
        Console.println("\nАвтоматическая синхронизация времени ВКЛЮЧЕНА");
    }
    else if (command.equalsIgnoreCase("auto sync dis") || command.equalsIgnoreCase("ASD")) {
        config.time_config.auto_sync_enabled = false;
        saveConfig();
        Console.println("\nАвтоматическая синхронизация времени ОТКЛЮЧЕНА");
        Console.println("Время можно установить вручную или синхронизировать командой 'sync'");
    }
    else {
        printUnsupported(command);
        Console.println("Неизвестная команда. Введите 'help' для справки");
        Console.println("Или введите 'menu' для входа в режим настройки");
        (void)audioPlaySfx(AudioSfxId::OperationError);
    }
}