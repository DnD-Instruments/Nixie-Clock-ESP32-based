#include "time_utils.h"
#include "console_io.h"
#include "config.h"
#include "hardware.h"
#include "timezone_manager.h"
#include <ezTime.h>
#include "identity.h"
#include "runtime_counter.h"
#include "version.h"
#include "rtc_calibration.h"

extern WiFiUDP ntpUDP;         // Определен где-то еще (возможно в .ino)
extern NTPClient *timeClient;  // Определен в config.cpp
static bool printEnabled = false; // Флаг для управления выводом в Serial

// ===== ASYNC SYNC SUPPORT (FreeRTOS Task) =====
static volatile bool syncInProgress = false;
static bool syncLastResult = false;
static bool syncForceFlag = false;
static uint8_t syncPreferredNtpIndex = 0;
static volatile bool timeAdjustedFlag = false;

// ===== Надёжность времени =====
// g_sysTrusted — системные часы ESP32 этой загрузки проверены (NTP, ручная установка, валидный
// DS3231 или перезагрузка без потери питания). Только проверенное время можно записать в DS3231.
// g_timeApprox — время приблизительное (оценка из даты производства/сборки и наработки).
static bool g_sysTrusted = false;
static bool g_timeApprox = false;
static bool g_dsMismatch = false;         // чтение DS3231 расходится с системным временем
static long long g_dsMismatchOffset = 0;
static uint32_t g_dsMismatchSinceMs = 0;
static uint32_t g_dsBadReads = 0;          // отброшенные чтения DS3231 (для сервиса)
static bool g_adjustFromNtp = false;       // DS3231 выставляется от NTP (новая база для подстройки хода)

// Дни от 1970-01-01 по григорианскому календарю (без mktime и часового пояса)
static long long daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

// Дата сборки прошивки (FW_VERSION_FULL: «x.y.z-beta+YYYYMMDD…») — раньше неё время быть не может
static time_t buildEpoch() {
    const char* p = strchr(FW_VERSION_FULL, '+');
    int y = 2026, m = 1, d = 1;
    if (p && strlen(p) >= 9) {
        y = (p[1] - '0') * 1000 + (p[2] - '0') * 100 + (p[3] - '0') * 10 + (p[4] - '0');
        m = (p[5] - '0') * 10 + (p[6] - '0');
        d = (p[7] - '0') * 10 + (p[8] - '0');
    }
    return static_cast<time_t>(daysFromCivil(y, m, d) * 86400LL);
}

// Дата производства из PIN (SERIAL_NUMBERS §4: Y — цикл 30 лет от 2020, Mo 1..C, D 1..Y); 0 — нет PIN
static time_t pinProductionEpoch() {
    static const char kAlphabet[] = "0123456789ABCDEFGHJKLMNPRSTUVWXYZ";
    auto val = [](char c) -> int { for (int i = 0; kAlphabet[i]; ++i) if (kAlphabet[i] == c) return i; return -1; };
    const char* pin = identityGet().unit_serial;
    if (strlen(pin) < 11) return 0;
    const int y = val(pin[7]), m = val(pin[8]), d = val(pin[9]);
    if (y < 0 || m < 1 || m > 12 || d < 1 || d > 31) return 0;
    return static_cast<time_t>(daysFromCivil(2020 + y, m, d) * 86400LL);
}

bool timeIsApproximate() { return g_timeApprox; }
uint32_t timeDs3231BadReads() { return g_dsBadReads; }
static bool syncAutoEnabledSnapshot = false;
static char syncSsid1[sizeof(config.wifi_ssid)] = {0};
static char syncPass1[sizeof(config.wifi_pass)] = {0};
static char syncSsid2[sizeof(config.wifi_ssid_2)] = {0};
static char syncPass2[sizeof(config.wifi_pass_2)] = {0};

static bool readDs3231Status(uint8_t& statusOut) {
    Wire.beginTransmission(0x68);
    Wire.write(0x0F);
    if (Wire.endTransmission() != 0) {
        return false;
    }

    Wire.requestFrom(0x68, 1);
    if (!Wire.available()) {
        return false;
    }

    statusOut = Wire.read();
    return true;
}

static bool clearDs3231OsfFlag(uint8_t currentStatus) {
    Wire.beginTransmission(0x68);
    Wire.write(0x0F);
    Wire.write(static_cast<uint8_t>(currentStatus & 0x7F));
    return Wire.endTransmission() == 0;
}

static bool isLeapYearValue(int year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

static uint8_t daysInMonthValue(int year, int month) {
    if (month == 2) {
        return static_cast<uint8_t>(isLeapYearValue(year) ? 29 : 28);
    }
    if (month == 4 || month == 6 || month == 9 || month == 11) {
        return 30;
    }
    return 31;
}

static bool isDs3231DateTimeValid(const DateTime& dt) {
    const int year = dt.year();
    const int month = dt.month();
    const int day = dt.day();
    const int hour = dt.hour();
    const int minute = dt.minute();
    const int second = dt.second();

    if (year < 2025 || year > 2100) return false;
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > daysInMonthValue(year, month)) return false;

    // Строгая валидация времени (реальные диапазоны часов).
    if (hour < 0 || hour > 23) return false;
    if (minute < 0 || minute > 59) return false;
    if (second < 0 || second > 59) return false;

    return true;
}

// Освобождение шины I2C: если SDA прижата ведомым, тактуем SCL, пока он не отпустит линию,
// затем STOP. Возвращает true, если шина была зажата и отпущена.
bool i2cBusRecover() {
    Wire.end();
    pinMode(I2C_SDA, INPUT_PULLUP);
    pinMode(I2C_SCL, INPUT_PULLUP);
    delayMicroseconds(5);
    const bool stuck = digitalRead(I2C_SDA) == LOW;
    if (stuck) {
        pinMode(I2C_SCL, OUTPUT_OPEN_DRAIN);
        for (int i = 0; i < 9 && digitalRead(I2C_SDA) == LOW; ++i) {
            digitalWrite(I2C_SCL, LOW);
            delayMicroseconds(5);
            digitalWrite(I2C_SCL, HIGH);
            delayMicroseconds(5);
        }
        // STOP: SDA low -> high при высоком SCL
        pinMode(I2C_SDA, OUTPUT_OPEN_DRAIN);
        digitalWrite(I2C_SDA, LOW);
        delayMicroseconds(5);
        digitalWrite(I2C_SCL, HIGH);
        delayMicroseconds(5);
        digitalWrite(I2C_SDA, HIGH);
        delayMicroseconds(5);
        Console.printf("\n[I2C] Шина была зажата — освобождена (SDA=%d)", digitalRead(I2C_SDA));
    }
    Wire.begin(I2C_SDA, I2C_SCL);
    Wire.setClock(100000);
    Wire.setTimeOut(20);
    return stuck;
}

// Основная функция проверки и инициализации источников времени
// Вызывается при старте и потом при каждом получении времени
void checkTimeSource() {
    static bool firstCheck = true;
    static bool firstRunMessage = true;
    static unsigned long lastProbeMillis = 0;
    static bool osfRecoveryInProgress = false;
    
    if (firstCheck) {
        firstCheck = false;
        Wire.begin(I2C_SDA, I2C_SCL);
        Wire.setClock(100000);
        Console.print("\n[SYSTEM] Инициализация I2C завершена\n");
    }
    
    // Не дёргаем I2C слишком часто, если DS3231 отсутствует
    unsigned long nowMillis = millis();
    if (!ds3231_available && (nowMillis - lastProbeMillis < 1000)) {
        return;
    }
    lastProbeMillis = nowMillis;

    Wire.beginTransmission(0x68);
    bool ds3231_now_available = (Wire.endTransmission() == 0);
    if (!ds3231_now_available) {
        // Зависшая шина (SDA прижата после оборванного обмена): 9 тактов SCL + STOP и заново Wire
        static uint32_t lastRecoverMs = 0;
        if (millis() - lastRecoverMs >= 10000UL) {
            lastRecoverMs = millis();
            if (i2cBusRecover()) {
                Wire.beginTransmission(0x68);
                ds3231_now_available = (Wire.endTransmission() == 0);
            }
        }
    }

    // Первичное решение источника на старте принимаем ПОСЛЕ probing I2C,
    // чтобы не уходить преждевременно во внутренний RTC, когда DS3231 доступен.
    if (firstRunMessage) {
        firstRunMessage = false;
        time_t bootSys = 0;
        time(&bootSys);
        g_sysTrusted = bootSys >= buildEpoch();   // часы ESP32 пережили программную перезагрузку
        if (!ds3231_now_available) {
            currentTimeSource = INTERNAL_RTC;
            Console.print("\n✓ Используются внутренние часы RTC");
            setDefaultTimeToAllSources();
            setupInterrupts();
        }
    }

    bool showConnectionMessage = false;
    time_t diff = 0;

    // Если DS3231 есть, но не инициализирован
    if (ds3231_now_available && !rtc) {
        rtc = new RTC_DS3231();
        if (rtc && rtc->begin()) {
            ds3231_available = true;
            currentTimeSource = EXTERNAL_DS3231;

            Console.print("\n[DS3231] Инициализирован");

            uint8_t initStatus = 0;
            const bool initStatusOk = readDs3231Status(initStatus);
            const bool osfSetOnInit = initStatusOk && ((initStatus & 0x80U) != 0);
            if (osfSetOnInit) {
                Console.print("\n[DS3231][OSF][INIT] ⚠️ Флаг OSF установлен (питание пропадало)");
            }
            
            // Получаем время от DS3231 (без рекурсивного checkTimeSource())
            const DateTime dsNow = rtc->now();
            const bool dsNowValid = isDs3231DateTimeValid(dsNow);
            time_t currentTime = dsNowValid ? convertDateTimeToTimeT(dsNow) : 0;

            if (dsNowValid && currentTime > 0) {
                // Сравниваем с системным временем
                time_t sys_time;
                time(&sys_time);
                diff = abs(currentTime - sys_time);
                
                if (diff > 1) {
                    struct timeval tv = { currentTime, 0 };
                    settimeofday(&tv, NULL);
                }
                g_sysTrusted = true;

                if (osfSetOnInit) {
                    Console.print("\n[DS3231][OSF][INIT] время валидно, копирую DS3231 -> RTC ESP32");
                }
                
                // ВАЖНО: Устанавливаем флаг для показа сообщения!
                showConnectionMessage = true;
            } else {
                if (osfSetOnInit) {
                    Console.print("\n[DS3231][OSF][INIT] время невалидно, применяю default");
                } else {
                    Console.print("\n[DS3231] Получено невалидное время");
                }
                setDefaultTimeToAllSources();

                // После default дополнительно подтверждаем копирование DS3231 -> RTC ESP32.
                const DateTime recovered = rtc->now();
                const bool recoveredValid = isDs3231DateTimeValid(recovered);
                const time_t recoveredUtc = recoveredValid ? convertDateTimeToTimeT(recovered) : 0;
                if (recoveredValid && recoveredUtc > 0) {
                    struct timeval tv = { recoveredUtc, 0 };
                    settimeofday(&tv, NULL);
                    Console.print("\n[DS3231][OSF][INIT] после default копирую DS3231 -> RTC ESP32");
                }
            }

            if (osfSetOnInit) {
                if (!clearDs3231OsfFlag(initStatus)) {
                    Console.print("\n[DS3231][OSF][INIT] ⚠️ Не удалось сбросить флаг OSF");
                } else {
                    Console.print("\n[DS3231][OSF][INIT] Флаг OSF сброшен");
                }
            }
            
            setupInterrupts();

        }
    }
    
    // Если статус изменился (DS3231 появился/исчез)
    if (ds3231_now_available != ds3231_available) {
        ds3231_available = ds3231_now_available;
        
        if (ds3231_available) {
            currentTimeSource = EXTERNAL_DS3231;
            
            if (rtc) {
                const DateTime dsNow = rtc->now();
                const bool dsNowValid = isDs3231DateTimeValid(dsNow);
                time_t currentTime = dsNowValid ? convertDateTimeToTimeT(dsNow) : 0;

                if (!dsNowValid || currentTime == 0) {
                    Console.print("\n[DS3231] Повторное подключение: время невалидно");
                    setDefaultTimeToAllSources();
                } else {
                    time_t sys_time;
                    time(&sys_time);
                    diff = abs(currentTime - sys_time);
                    
                    if (diff > 5) {
                        struct timeval tv = { currentTime, 0 };
                        settimeofday(&tv, NULL);
                    }
                    g_sysTrusted = true;
                    showConnectionMessage = true;
                }
            }
        } else {
            currentTimeSource = INTERNAL_RTC;
            Console.print("\n\n[ERR] DS3231 отключен, использую System RTC");   
        }
        setupInterrupts();
    }

    // Проверка OSF после инициализации DS3231 объекта (одно событие -> одно восстановление).
    if (ds3231_now_available && ds3231_available && rtc) {
        uint8_t status = 0;
        if (readDs3231Status(status)) {
            const bool osfSet = (status & 0x80U) != 0;
            if (osfSet) {
                if (!osfRecoveryInProgress) {
                    Console.print("\n[DS3231][OSF][RUNTIME] ⚠️ Флаг OSF установлен (питание пропадало)");

                    const DateTime dsNow = rtc->now();
                    const bool dsNowValid = isDs3231DateTimeValid(dsNow);

                    if (dsNowValid) {
                        const time_t currentTime = convertDateTimeToTimeT(dsNow);
                        if (currentTime > 0) {
                            // Принимаем время DS3231 и обновляем внутренний RTC ESP32.
                            setTimeToAllSources(currentTime);
                            Console.print("\n[DS3231][OSF][RUNTIME] время валидно, принимаю текущее значение");
                        } else {
                            Console.print("\n[DS3231][OSF][RUNTIME] ошибка конвертации времени, применяю default");
                            setDefaultTimeToAllSources();
                        }
                    } else {
                        Console.print("\n[DS3231][OSF][RUNTIME] время невалидно, применяю default");
                        setDefaultTimeToAllSources();
                    }

                    if (!clearDs3231OsfFlag(status)) {
                        Console.print("\n[DS3231][OSF][RUNTIME] ⚠️ Не удалось сбросить флаг OSF");
                    } else {
                        Console.print("\n[DS3231][OSF][RUNTIME] Флаг OSF сброшен");
                    }

                    osfRecoveryInProgress = true;
                }
            } else if (osfRecoveryInProgress) {
                // Флаг очищен и новое событие OSF не активно — разрешаем будущие recovery-сценарии.
                osfRecoveryInProgress = false;
            }
        }
    }

    // Выводим сообщение о подключении (если нужно)
    if (showConnectionMessage && ds3231_available) {
        if (diff > 5) {
            Console.printf("\n[DS3231] -> [RTC] синхронизация (расхождение: %ld сек)", diff);
        } else {
            Console.print("\n[DS3231] -> [RTC] время совпадает");
        }
    }
    
}

time_t getCurrentUTCTime() {
    // Всегда проверяем актуальность источника, но не допускаем рекурсии
    // (checkTimeSource() местами читает время RTC напрямую).
    static bool checkInProgress = false;
    if (!checkInProgress) {
        checkInProgress = true;
        checkTimeSource();
        checkInProgress = false;
    }
    
    if (currentTimeSource == EXTERNAL_DS3231 && rtc && ds3231_available) {
        time_t sys_time;
        time(&sys_time);
        const DateTime now = rtc->now();
        if (!isDs3231DateTimeValid(now)) {
            // мусор с шины (0xFF и т. п.): чтение отбрасываем, идём по системным часам
            if ((g_dsBadReads++ % 60) == 0) Console.print("\n[DS3231][WARN] невалидное чтение — отброшено");
            return sys_time;
        }
        const time_t t = convertDateTimeToTimeT(now);
        const long long d = static_cast<long long>(t) - static_cast<long long>(sys_time);
        if (g_sysTrusted && (d > 2 || d < -2)) {
            // Скачок относительно своих часов. Случайная помеха даёт разные сдвиги — отбрасываем.
            // Устойчивый сдвиг дольше 10 с — это не помеха (ESP32 ушли): DS3231 точнее, принимаем.
            const long long dd = d - g_dsMismatchOffset;
            if (!g_dsMismatch || dd > 2 || dd < -2) {
                g_dsMismatch = true;
                g_dsMismatchOffset = d;
                g_dsMismatchSinceMs = millis();
                g_dsBadReads++;
                Console.printf("\n[DS3231][WARN] чтение отличается от своих часов на %lld с — отброшено", d);
                return sys_time;
            }
            if (millis() - g_dsMismatchSinceMs < 10000UL) return sys_time;
            Console.printf("\n[DS3231] устойчивый сдвиг %lld с — подстраиваю часы ESP32 по DS3231", d);
            struct timeval tv = { t, 0 };
            settimeofday(&tv, NULL);
            g_dsMismatch = false;
            return t;
        }
        g_dsMismatch = false;
        if (d > 1 || d < -1) {   // держим часы ESP32 рядом с DS3231 (±1 с — это шаг DS3231, не трогаем)
            struct timeval tv = { t, 0 };
            settimeofday(&tv, NULL);
        }
        g_sysTrusted = true;
        return t;
    } else {
        // Берем системное время
        time_t sys_time;
        time(&sys_time);
        return sys_time;
    }
}

time_t convertDateTimeToTimeT(const DateTime& dt) {
    struct tm tm_time = {0};
    
    // Заполняем struct tm (предполагаем UTC)
    tm_time.tm_year = dt.year() - 1900;
    tm_time.tm_mon = dt.month() - 1;
    tm_time.tm_mday = dt.day();
    tm_time.tm_hour = dt.hour();
    tm_time.tm_min = dt.minute();
    tm_time.tm_sec = dt.second();
    tm_time.tm_isdst = 0; // В UTC нет DST
      
        return mktime(&tm_time); // Временная зона должна быть UTC в системе

}

DateTime convertTimeTToDateTime(time_t utcTime) {
    struct tm* tm_info = gmtime(&utcTime); // Используем gmtime для UTC
    
    return DateTime(
        tm_info->tm_year + 1900,
        tm_info->tm_mon + 1,
        tm_info->tm_mday,
        tm_info->tm_hour,
        tm_info->tm_min,
        tm_info->tm_sec
    );
}

void setTimeToAllSources(time_t utcTime) {
    // 1. Устанавливаем системное время ESP32 (должно быть UTC)
    struct timeval tv = { utcTime, 0 };
    settimeofday(&tv, NULL);
    Console.print("\n[RTC] обновлен");

    // 2. Если есть внешний RTC, обновляем и его
    if(ds3231_available && rtc) {
        DateTime dt = convertTimeTToDateTime(utcTime);
        rtc->adjust(dt);
        Console.print("\n[DS3231] обновлен");
        rtcCalNoteDsAdjusted(utcTime, g_adjustFromNtp);   // от NTP — база для оценки хода, вручную — неизвестна
    }
    
   // Console.print("Текущее время: ");
   // printTimeFromTimeT(utcTime);
    timeAdjustedFlag = true;
    g_sysTrusted = true;
    g_timeApprox = false;
    g_dsMismatch = false;
}

bool consumeTimeAdjustedFlag() {
    if (!timeAdjustedFlag) {
        return false;
    }
    timeAdjustedFlag = false;
    return true;
}

void requestTimeTickResync() {
    timeAdjustedFlag = true;
}

static bool applyNtpTime(time_t utcTime, bool force, bool auto_sync_was_enabled) {
    // Проверяем, что время валидное (не 1970 год)
    // Используем порог: 2025-07-06 07:05:00 UTC (наше значение по умолчанию)
    if (utcTime <= 1751785500) { // После 2025-07-06 07:05 UTC
        Console.print("\n[NTP] Ошибка: получено некорректное время");
        return false;
    }

    // Выводим полученное UTC время
    struct tm *tm_utc = gmtime(&utcTime);
    Console.printf("\n[NTP] Получено UTC: %04d-%02d-%02d %02d:%02d:%02d", 
               tm_utc->tm_year + 1900, tm_utc->tm_mon + 1, tm_utc->tm_mday,
               tm_utc->tm_hour, tm_utc->tm_min, tm_utc->tm_sec);

    // Подстройка хода DS3231: если он в пределах ±1 с от NTP, его не трогаем (копим уход для оценки),
    // выставляем только часы ESP32. Иначе — оценка ухода, поправка Aging и выставление обоих.
    if (rtcCalOnNtp(utcTime)) {
        g_adjustFromNtp = true;
        setTimeToAllSources(utcTime);
        g_adjustFromNtp = false;
    } else {
        struct timeval tv = { utcTime, 0 };
        settimeofday(&tv, NULL);
        timeAdjustedFlag = true;
        g_sysTrusted = true;
        g_timeApprox = false;
        Console.print("\n[NTP] DS3231 в пределах 1 с — не трогаю (копится статистика хода)");
    }
    
    // Показываем информацию о режиме работы с часовыми поясами
    if (config.time_config.automatic_localtime) {
        Console.print("\n[TZ] Автоматическое определение локального времени включено");
        Console.printf("\n[TZ] Текущая географическая зона: %s", config.time_config.timezone_name);
        
        // Обновляем/инициализируем ezTime после подключения WiFi
        if (setTimezone(config.time_config.timezone_name)) {
            if (force && !auto_sync_was_enabled) {
                config.time_config.auto_sync_enabled = false;
            }
            for (int i = 0; i < 5; i++) {
                events();
                delay(200);
            }
        }
        
        // Получаем и выводим данные от ezTime
        int8_t eztime_offset = 0;
        bool eztime_dst = false;
        const bool ezOk = getEzTimeData(utcTime, eztime_offset, eztime_dst);
        if (!ezOk) {
            // Fallback: используем текущую логику конвертации (может быть таблица/офлайн POSIX)
            utcToLocal(utcTime);
            eztime_offset = config.time_config.current_offset;
            eztime_dst = config.time_config.current_dst_active;
        }
        
        Console.printf("\n[TZ] - [ONLINE] Сравнение с интернет (ezTime): UTC%+d, DST: %s", 
                     eztime_offset,
                     eztime_dst ? "ON" : "OFF");
        
        // Сверяем с локальной таблицей
        const TimezonePreset* preset = findPresetByLocation(config.time_config.timezone_name);
        if (preset && !ezOk) {
            // без ответа сервера правил сверять не с чем: сохранённые не трогаем
            Console.print("\n[TZ] Правила из интернета не получены — сверка пропущена, действуют прежние");
        } else if (preset) {
            bool local_dst = calculateDSTStatus(utcTime, preset);
            int8_t local_offset = local_dst ? preset->dst_offset : preset->std_offset;

            bool current_match = (eztime_offset == local_offset && eztime_dst == local_dst);
            struct tm* utc_tm = gmtime(&utcTime);
            int year = utc_tm ? (utc_tm->tm_year + 1900) : 0;
            bool rules_match = (year > 0) ? compareDSTRulesWithEzTime(preset, year, 2, false) : true;

            tzNoteRulesCheck(current_match && rules_match);
            if (current_match && rules_match) {
                Console.print("\n[TZ] ✅ СОВПАДЕНИЕ - локальные правила актуальны");
                if (clearPosixOverrideIfZone(config.time_config.timezone_name)) {
                    saveConfig();
                }
            } else {
                Console.print("\n[TZ] ⚠️  РАСХОЖДЕНИЕ! Требуется обновление локальных правил");
                if (!current_match) {
                    Console.printf("\n[TZ]    ezTime: UTC%+d, DST: %s", eztime_offset, eztime_dst ? "ON" : "OFF");
                    Console.printf("\n[TZ]    Таблица: UTC%+d, DST: %s", local_offset, local_dst ? "ON" : "OFF");
                }
                if (!rules_match) {
                    Console.print("\n[TZ]    Переходы DST: РАСХОЖДЕНИЕ");
                }

                if (savePosixOverride(config.time_config.timezone_name)) {
                    saveConfig();
                    Console.print("\n[TZ] 💾 POSIX правила сохранены для офлайн-работы");
                }
            }
        }
    } else {
        Console.print("\n[TZ] Включено ручное определение локального времени.");
        Console.printf("\n[TZ] Локация: %s (режим: табличные данные)", config.time_config.timezone_name);
        
        // Получаем данные из таблицы
        utcToLocal(utcTime);  // Это обновит current_offset и current_dst_active
        Console.printf("\n[TZ] Данные из таблицы: UTC%+d, DST: %s", 
                     config.time_config.current_offset,
                     config.time_config.current_dst_active ? "ON" : "OFF");
    }
    
    // Обновляем время последней синхронизации в конфиге
    config.time_config.last_ntp_sync = utcTime;
    saveConfig();
    
    return true;
}

static const char* getNtpServerByIndex(uint8_t index) {
    switch (index) {
        case 1: return config.ntp_server_1;
        case 2: return config.ntp_server_2;
        case 3: return config.ntp_server_3;
        default: return nullptr;
    }
}

static bool trySyncWithNtpServers(bool force, bool auto_sync_was_enabled, uint8_t preferredIndex) {
    uint8_t order[3];
    uint8_t count = 0;

    if (preferredIndex >= 1 && preferredIndex <= 3) {
        order[count++] = preferredIndex;
    }
    for (uint8_t i = 1; i <= 3; ++i) {
        if (i == preferredIndex) {
            continue;
        }
        order[count++] = i;
    }

    for (uint8_t i = 0; i < count; ++i) {
        const char* server = getNtpServerByIndex(order[i]);
        if (!server || server[0] == '\0') {
            continue;
        }

        Console.printf("\n[NTP] Используем сервер: %s", server);

        IPAddress resolvedIp;
        if (!WiFi.hostByName(server, resolvedIp)) {
            Console.printf("[NTP] DNS ошибка для сервера: %s\n", server);
            continue;
        }

        try {
            NTPClient client(ntpUDP, resolvedIp, 0);
            client.begin();
            client.setTimeOffset(0); // Запрашиваем UTC
            
            if (client.forceUpdate()) {
                time_t utcTime = client.getEpochTime();
                if (applyNtpTime(utcTime, force, auto_sync_was_enabled)) {
                    client.end();
                    return true;
                }
            } else {
                Console.print("\n[NTP] Ошибка: forceUpdate() не удался");
            }
            
            client.end();
        } catch (...) {
            Console.print("\n[NTP] Исключение при синхронизации!");
        }
    }

    return false;
}

// ===== ASYNC SYNC (FreeRTOS Task) =====

bool isSyncInProgress() {
    return syncInProgress;
}

// Функция задачи FreeRTOS — полный цикл WiFi→NTP→отключение
static void wifiSyncTask(void* param) {
    bool success = false;
    uint8_t networkNum = 0;

    // WiFi принадлежит сетевому менеджеру (net_manager) и включён постоянно:
    // синхронизация только пользуется подключением, радио не трогает.
    if (WiFi.status() == WL_CONNECTED) {
        networkNum = 1;
    } else {
        Console.print("\n[SYNC] Нет подключения к сети WiFi — синхронизация невозможна");
    }

    // --- Шаг 4: NTP синхронизация ---
    if (WiFi.status() == WL_CONNECTED) {
        Console.printf("\n[WiFi] IP: %s | RSSI: %d dBm",
                      WiFi.localIP().toString().c_str(), WiFi.RSSI());

        success = trySyncWithNtpServers(syncForceFlag, syncAutoEnabledSnapshot, syncPreferredNtpIndex);

    }

    // --- Шаг 5: Завершение ---

    if (!success) {
        blinkError(3);
        Console.print("\n[SYNC] Не удалось синхронизировать время!\n");
    } else {
        Console.println("\n[SYNC] Синхронизация успешна!\n");
    }

    syncLastResult = success;
    syncInProgress = false;
    vTaskDelete(NULL);  // Самоудаление задачи
}

// Асинхронный запуск синхронизации (создаёт RTOS-задачу)
void syncTimeAsync(bool force, uint8_t preferredNtpIndex) {
    if (syncInProgress) {
        Console.print("\n[SYNC] Синхронизация уже выполняется...");
        return;
    }
    
    // Проверка А: разрешена ли синхронизация
    if (!force && !config.time_config.auto_sync_enabled) {
        Console.print("\n\n[SYNC] Автоматическая синхронизация отключена");
        Console.print("\n[TZ] Будет использоваться табличный переход на летнее/зимнее время");
        if (config.time_config.automatic_localtime &&
            config.time_config.tz_posix[0] != '\0' &&
            strcmp(config.time_config.tz_posix_zone, config.time_config.timezone_name) == 0) {
            Console.print("\n[TZ] Используются сохранённые POSIX правила (offline)");
        }
        return;
    }
    
    // Проверка Б: настроен ли WiFi
    if (strlen(config.wifi_ssid) == 0) {
        Console.print("\n\n[SYNC] WiFi не настроен, автоматическая синхронизация невозможна");
        Console.print("\n[TZ] Будет использоваться табличный переход на летнее/зимнее время");
        if (config.time_config.automatic_localtime &&
            config.time_config.tz_posix[0] != '\0' &&
            strcmp(config.time_config.tz_posix_zone, config.time_config.timezone_name) == 0) {
            Console.print("\n[TZ] Используются сохранённые POSIX правила (offline)");
        }
        return;
    }
    
    // Проверка В: инициализирован ли timeClient
    if (!timeClient) {
        Console.print("\n\n[SYNC] Ошибка: timeClient не инициализирован");
        return;
    }
    
    // Подготовка данных для задачи (копируем ДО создания задачи)
    syncForceFlag = force;
    syncPreferredNtpIndex = preferredNtpIndex;
    syncAutoEnabledSnapshot = config.time_config.auto_sync_enabled;
    strlcpy(syncSsid1, config.wifi_ssid, sizeof(syncSsid1));
    strlcpy(syncPass1, config.wifi_pass, sizeof(syncPass1));
    strlcpy(syncSsid2, config.wifi_ssid_2, sizeof(syncSsid2));
    strlcpy(syncPass2, config.wifi_pass_2, sizeof(syncPass2));
    syncLastResult = false;

    syncInProgress = true;

    // Создаём RTOS-задачу на ядре 0 (вместе с WiFi системными задачами)
    // USB CDC отключен — ядро 0 свободно для WiFi
    // Arduino loop() работает на ядре 1
    BaseType_t result = xTaskCreatePinnedToCore(
        wifiSyncTask,       // Функция задачи
        "wifi_sync",        // Имя (для отладки)
        16384,              // Стек (16 КБ — WiFi + NTP нужен запас)
        NULL,               // Параметр
        1,                  // Приоритет (низкий, чтобы не мешать системе)
        NULL,               // Handle (не нужен)
        0                   // Ядро 0 (WiFi системные задачи здесь)
    );

    if (result != pdPASS) {
        Console.print("\n[SYNC] ОШИБКА: не удалось создать задачу синхронизации времени");
        syncInProgress = false;
    } else {
        Console.print("\n\n[SYNC] Синхронизация запущена в фоне (FreeRTOS Task)");
    }
}


bool printTime() {
    // Получаем время через getCurrentUTCTime() - она сама определит источник
    time_t utcTime = getCurrentUTCTime();
    
    if (utcTime > 0) {
        
        // Вывод локального времени
        time_t local = utcToLocal(utcTime);
        struct tm local_tm;
        gmtime_r(&local, &local_tm);
        char lbuf[128];
        strftime(lbuf, sizeof(lbuf), "\nTime: %a %d.%m.%Y %H:%M:%S", &local_tm);
        Console.print(lbuf);
        
        // Timezone info
        Console.printf(" (TZ: %s) UTC%+d", 
                     config.time_config.timezone_name,
                     config.time_config.current_offset);
        
        // DST info - показываем только если активен
        if (config.time_config.current_dst_active) {
            Console.print(", DST ON");
        }

        // Вывод UTC времени
        struct tm utc_tm;
        gmtime_r(&utcTime, &utc_tm);
        
        char buf[128];
        strftime(buf, sizeof(buf), "\n UTC: %a %d.%m.%Y %H:%M:%S", &utc_tm);
        Console.print(buf);

         // Показываем текущий источник
        if (currentTimeSource == EXTERNAL_DS3231 && ds3231_available) {
            Console.print(" [DS3231]");
        } else {
            Console.print(" [ESP32 RTC]");
        }

        

       

        return true;
    }
    
    Console.print("\nОшибка получения времени");
    return false;
}

void printTimeFromTimeT(time_t utcTime) {
    // Простая заглушка
    if (utcTime > 0) {
        struct tm* tm_info = localtime(&utcTime);
        Console.printf("\n%04d-%02d-%02d %02d:%02d:%02d",
            tm_info->tm_year + 1900, tm_info->tm_mon + 1, tm_info->tm_mday,
            tm_info->tm_hour, tm_info->tm_min, tm_info->tm_sec);
    }
}

// Установка времени по умолчанию: 7:05 6.07.2025
void setDefaultTimeToAllSources() {
    time_t sys = 0;
    time(&sys);
    if (g_sysTrusted && sys >= buildEpoch()) {
        // DS3231 вернул мусор, а часы ESP32 шли верно — записываем их время в DS3231, а не наоборот
        Console.print("\n[SYSTEM] Время ESP32 проверенное — записываю его в DS3231");
        if (ds3231_available && rtc) rtc->adjust(convertTimeTToDateTime(sys));
        timeAdjustedFlag = true;
        return;
    }
    // Нет ни RTC, ни сети: оценка «дата производства (PIN) или сборки + наработка».
    // Не точно (не знает, сколько часы лежали выключенными), но не год назад; помечается как приблизительное.
    const time_t pinEpoch = pinProductionEpoch();
    const time_t fromPin = pinEpoch ? pinEpoch + static_cast<time_t>(runtimeCounterGetTotalRunSeconds()) : 0;
    const time_t estimate = fromPin > buildEpoch() ? fromPin : buildEpoch();
    if (estimate > 0) {
        struct tm e;
        gmtime_r(&estimate, &e);
        Console.printf("\n[SYSTEM] Время неизвестно — приблизительная оценка: %04d-%02d-%02d (%s)",
                       e.tm_year + 1900, e.tm_mon + 1, e.tm_mday, fromPin > buildEpoch() ? "PIN + наработка" : "дата сборки");
        setTimeToAllSources(estimate);
        g_sysTrusted = false;
        g_timeApprox = true;
        return;
    }
    struct tm default_tm = {0};
    default_tm.tm_year = 125;     // 2025
    default_tm.tm_mon = 7 - 1;
    default_tm.tm_mday = 6;
    default_tm.tm_hour = 7;
    default_tm.tm_min = 5;
    default_tm.tm_sec = 0;
    default_tm.tm_isdst = 0;
    
    time_t default_time = mktime(&default_tm);

    Console.print("\n[SYSTEM] Устанавливаю время по умолчанию: 2025-07-06 07:05:00 UTC");
    // Устанавливаем во все источники
    setTimeToAllSources(default_time);
}

// Установка времени (часы:минуты:секунды)
bool setManualTime(const String &timeStr) {
    int hours, minutes, seconds;
    
    if (sscanf(timeStr.c_str(), "%d:%d:%d", &hours, &minutes, &seconds) != 3) {
        Console.print("\nОшибка формата времени. Используйте HH:MM:SS\n");
        return false;
    }

    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59 || seconds < 0 || seconds > 59) {
        Console.print("\nОшибка: некорректное время (00:00:00 - 23:59:59)\n");
        return false;
    }

    // 1. Получаем текущую дату в UTC
    time_t now_utc;
    time(&now_utc);
    struct tm utc_time;
    gmtime_r(&now_utc, &utc_time);
    
    // 2. Если дата некорректна (< 2025), устанавливаем дефолтную (06.07.2025)
    if (utc_time.tm_year + 1900 < 2025) {
        utc_time.tm_year = 2025 - 1900;  // 2025 год
        utc_time.tm_mon = 7 - 1;         // Июль
        utc_time.tm_mday = 6;            // 6-е число
        Console.print("\n⚠️  Использую дату по умолчанию: 06.07.2025\n");
    }
    
    // 3. Меняем только время
    utc_time.tm_hour = hours;
    utc_time.tm_min = minutes;
    utc_time.tm_sec = seconds;
    
    // 4. Записываем время (UTC)
    time_t newTime_utc = mktime(&utc_time);
    
    if (newTime_utc == -1) {
        Console.print("\nОшибка конвертации времени\n");
        return false;
    }
    
    // 5. Устанавливаем во все источники через единую функцию
    setTimeToAllSources(newTime_utc);
    
    Console.printf("\n✅ Время установлено: %02d:%02d:%02d\n", hours, minutes, seconds);
    //printTime();
    return true;
}

bool isValidDate(int day, int month, int year) {
    // Встроенная функция для високосного года
    auto isLeapYear = [](int y) -> bool {
        return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    };
    
    // Проверки
    if (year < 2025 || year > 2099) return false;
    if (month < 1 || month > 12) return false;
    
    if (month == 4 || month == 6 || month == 9 || month == 11) {
        return day >= 1 && day <= 30;
    }
    
    if (month == 2) {
        return day >= 1 && day <= (isLeapYear(year) ? 29 : 28);
    }
    
    return day >= 1 && day <= 31;
}

static bool parseDateWithFlexibleYear(const String& rawDate, int& day, int& month, int& year) {
    char yearToken[8] = {0};
    if (sscanf(rawDate.c_str(), "%d.%d.%7s", &day, &month, yearToken) != 3) {
        return false;
    }

    const size_t yearLen = strlen(yearToken);
    if (yearLen != 2 && yearLen != 4) {
        return false;
    }

    for (size_t i = 0; i < yearLen; ++i) {
        if (!isDigit(yearToken[i])) {
            return false;
        }
    }

    year = atoi(yearToken);
    if (yearLen == 2) {
        year += 2000;
    }

    return true;
}

// Установка даты (день.месяц.год)
bool setManualDate(const String &dateStr) {
    int day, month, year;
    
    if (!parseDateWithFlexibleYear(dateStr, day, month, year)) {
        Console.print("\nОшибка формата даты. Используйте DD.MM.YY или DD.MM.YYYY\n");
        return false;
    }

    // Простая проверка даты
    if (!isValidDate(day, month, year)) {
        Console.printf("\nОшибка: некорректная дата %02d.%02d.%04d", day, month, year);
        
        // Полезное сообщение для 29 февраля
        if (month == 2 && day == 29) {
            Console.printf("\nГод %d не высокосный\n", year);
        }
        return false;
    }

    // 1. Получаем текущее время (UTC)
    time_t now_utc;
    time(&now_utc);
    struct tm utc_time;
    gmtime_r(&now_utc, &utc_time);
    
    
    // 2. Меняем дату (сохраняем текущее время)
    utc_time.tm_mday = day;
    utc_time.tm_mon = month - 1;  // Месяцы 0-11
    utc_time.tm_year = year - 1900;        
        
    
    // 3. Записываем время (UTC)
    time_t newTime_utc = mktime(&utc_time);


    // 4. Устанавливаем во все источники
    setTimeToAllSources(newTime_utc);
    
    Console.printf("\n✅ Дата установлена: %02d.%02d.%04d\n", day, month, year);
    //printTime();
    return true;
}

// Установка времени по локальной временной зоне (конвертируем в UTC)
bool setManualLocalTime(const String &timeStr) {
    int hours, minutes, seconds;
    
    if (sscanf(timeStr.c_str(), "%d:%d:%d", &hours, &minutes, &seconds) != 3) {
        Console.print("\nОшибка формата времени. Используйте HH:MM:SS\n");
        return false;
    }

    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59 || seconds < 0 || seconds > 59) {
        Console.print("\nОшибка: некорректное время (00:00:00 - 23:59:59)\n");
        return false;
    }

    // 1. Получаем текущую дату в UTC
    time_t now_utc;
    time(&now_utc);
    
    // 2. Конвертируем в локальное время
    time_t now_local = utcToLocal(now_utc);
    struct tm local_time;
    gmtime_r(&now_local, &local_time);
    
    // 3. Если дата некорректна (< 2025), устанавливаем дефолтную (06.07.2025)
    if (local_time.tm_year + 1900 < 2025) {
        local_time.tm_year = 2025 - 1900;  // 2025 год
        local_time.tm_mon = 7 - 1;         // Июль
        local_time.tm_mday = 6;            // 6-е число
        Console.print("\n⚠️  Использую дату по умолчанию: 06.07.2025\n");
    }
    
    // 4. Меняем только время (локальное)
    local_time.tm_hour = hours;
    local_time.tm_min = minutes;
    local_time.tm_sec = seconds;
    
    // 5. Создаём time_t из локального времени
    time_t newTime_local = mktime(&local_time);
    
    if (newTime_local == -1) {
        Console.print("\nОшибка конвертации времени\n");
        return false;
    }
    
    // 6. Конвертируем локальное время в UTC
    time_t newTime_utc = localToUtc(newTime_local);
    
    // 7. Устанавливаем UTC время во все источники
    setTimeToAllSources(newTime_utc);
    
    Console.printf("\n✅ Локальное время установлено: %02d:%02d:%02d\n", hours, minutes, seconds);
    Console.printf("   (UTC время: ");
    struct tm utc_tm;
    gmtime_r(&newTime_utc, &utc_tm);
    Console.printf("%02d:%02d:%02d)\n", utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec);
    return true;
}

// Установка даты по локальной временной зоне (конвертируем в UTC)
bool setManualLocalDate(const String &dateStr) {
    int day, month, year;
    
    if (!parseDateWithFlexibleYear(dateStr, day, month, year)) {
        Console.print("\nОшибка формата даты. Используйте DD.MM.YY или DD.MM.YYYY\n");
        return false;
    }

    // Проверка даты
    if (!isValidDate(day, month, year)) {
        Console.printf("\nОшибка: некорректная дата %02d.%02d.%04d", day, month, year);
        
        if (month == 2 && day == 29) {
            Console.printf("\nГод %d не высокосный\n", year);
        }
        return false;
    }

    // 1. Получаем текущее время в UTC
    time_t now_utc;
    time(&now_utc);
    
    // 2. Конвертируем в локальное время
    time_t now_local = utcToLocal(now_utc);
    struct tm local_time;
    gmtime_r(&now_local, &local_time);
    
    // 3. Меняем дату (сохраняем текущее время в локальной зоне)
    local_time.tm_mday = day;
    local_time.tm_mon = month - 1;  // Месяцы 0-11
    local_time.tm_year = year - 1900;
    
    // 4. Создаём time_t из локального времени
    time_t newTime_local = mktime(&local_time);
    
    // 5. Конвертируем локальное время в UTC
    time_t newTime_utc = localToUtc(newTime_local);
    
    // 6. Устанавливаем UTC время во все источники
    setTimeToAllSources(newTime_utc);
    
    Console.printf("\n✅ Локальная дата установлена: %02d.%02d.%04d\n", day, month, year);
    struct tm utc_tm;
    gmtime_r(&newTime_utc, &utc_tm);
    Console.printf("   (UTC дата: %02d.%02d.%04d)\n", 
                  utc_tm.tm_mday, utc_tm.tm_mon + 1, utc_tm.tm_year + 1900);
    return true;
}

int calculateDayOfWeek(int year, int month, int day) {
    if (month < 3) {
        month += 12;
        year -= 1;
    }
    int k = year % 100;
    int j = year / 100;
    int h = (day + (13 * (month + 1)) / 5 + k + (k / 4) + (j / 4) + (5 * j)) % 7;
    
    // Преобразуем к стандарту C: 0=воскресенье, 1=понедельник, ..., 6=суббота
    return (h + 5) % 7; // Zeller дает: 0=суббота, 1=воскресенье, ... так что корректируем
}


