# PlatformIO post-скрипт: подписывает образ приложения сразу после сборки (scripts/sign_image.py).
# Подписанный .bin уходит и в прошивку по USB/сети, и в выпуск. Нет ключа — сборка идёт, образ без подписи.
Import("env")  # noqa: F821
import os
import sys

sys.path.insert(0, os.path.join(env.subst("$PROJECT_DIR"), "scripts"))  # noqa: F821
import sign_image  # noqa: E402


def _sign(target, source, env):
    sign_image.sign_file(str(target[0]))


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", _sign)  # noqa: F821
