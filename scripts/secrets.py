# Секреты сборки — вне git (черновик стандарта «Эксплуатационные секреты», S1/S2).
# Читает secrets.ini из корня проекта (образец — secrets.example.ini) и передаёт значения
# в сборку флагами. Нет файла или ключа — функция собирается выключенной, а не с дефолтом.
Import("env")
import configparser, os

path = os.path.join(env.subst("$PROJECT_DIR"), "secrets.ini")
cfg = configparser.ConfigParser()
if os.path.exists(path):
    cfg.read(path, encoding="utf-8")
sec = cfg["secrets"] if cfg.has_section("secrets") else {}

def define_str(name, key):
    value = sec.get(key, "").strip()
    if value:
        env.Append(CPPDEFINES=[(name, env.StringifyMacro(value))])
    return bool(value)

have_ota = define_str("OTA_PASSWORD", "ota_password")
# Сборка выпуска (scripts/make_release.py) — без сетей по умолчанию: выпуск уходит на другие
# устройства, сети задаются в меню часов.
if os.environ.get("RELEASE_BUILD") != "1":
    define_str("DEFAULT_WIFI_SSID_1", "wifi_ssid_1")
    define_str("DEFAULT_WIFI_PASS_1", "wifi_pass_1")
    define_str("DEFAULT_WIFI_SSID_2", "wifi_ssid_2")
    define_str("DEFAULT_WIFI_PASS_2", "wifi_pass_2")
else:
    print("[secrets] сборка выпуска: сети WiFi по умолчанию не включаются")

if have_ota:
    # Тот же пароль — для загрузки по OTA (espota --auth), чтобы не держать его в platformio.ini
    env.Append(UPLOADERFLAGS=["--auth=" + sec.get("ota_password").strip()])
else:
    print("[secrets] secrets.ini без ota_password: OTA в этой сборке выключена")
