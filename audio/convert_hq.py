#!/usr/bin/env python3
"""Перегонка звуков для карты в максимальном качестве (WAV PCM16, 44,1 кГц, стерео).

    python audio/convert_hq.py

- мелодии: audio/sd_card/_source_mp3/{alarms,system}/*.mp3 -> audio/sd_card/{alarms,system}/
  номера и имена берутся из audio_manifest.csv (alarm_N__..., system_N__...), чтобы номера
  в будильниках не сдвинулись;
- пик ограничивается лимитером на -1 дБ: «горячие» MP3 иначе вылезают за шкалу и хрипят;
- бой: из stanbrook-tower-clock-strikes-12.mp3 вырезаются четвертной бой (4 фразы)
  и один удар часового боя -> audio/sd_card/bells/ (44,1 кГц) и data/sfx_hourly_bell.wav
  (внутренняя память, 22,05 кГц моно — экономим место).
"""
import csv
import subprocess
import sys
from pathlib import Path

AUDIO = Path(__file__).resolve().parent
SW = AUDIO.parent
SD = AUDIO / 'sd_card'
SRC = SD / '_source_mp3'
FFMPEG = next(AUDIO.glob('ffmpeg-*/bin/ffmpeg.exe'), None) or 'ffmpeg'
LIMIT = 'alimiter=limit=0.891:attack=5:release=50:level=disabled'   # -1 дБ
HQ = ['-ar', '44100', '-ac', '2', '-c:a', 'pcm_s16le', '-map_metadata', '-1', '-fflags', '+bitexact']


def ff(args):
    r = subprocess.run([str(FFMPEG), '-hide_banner', '-v', 'error', '-y'] + args, capture_output=True, text=True)
    if r.returncode:
        print('  ОШИБКА:', r.stderr.strip()[:300])
    return r.returncode == 0


def melodies():
    rows = list(csv.DictReader(open(AUDIO / 'audio_manifest.csv', encoding='utf-8')))
    done = 0
    for row in rows:
        cat = row['category']
        if cat not in ('alarms', 'system'):
            continue
        rel = row['source'].split('_source_mp3\\', 1)[-1].replace('\\', '/')
        src = SRC / rel
        dst = SD / cat / Path(row['target'].replace('\\', '/')).name
        if not src.exists():
            print('  нет исходника:', rel)
            continue
        print('  %-70s -> %s' % (rel[:70], dst.name[:60]))
        if ff(['-i', str(src), '-af', LIMIT] + HQ + [str(dst)]):
            done += 1
    print('Мелодий: %d' % done)


def bells():
    src = AUDIO / 'stanbrook-tower-clock-strikes-12.mp3'
    if not src.exists():
        print('нет', src.name)
        return
    (SD / 'bells').mkdir(exist_ok=True)
    # Разметка по огибающей: четыре фразы четвертного боя 0,7-10,5 с, затем 12 ударов часового
    # (10,55 ... 25,6 с). Берём последний удар: его хвост ничем не перекрыт.
    # одна фраза четверти — последняя из четырёх (7,75-10,5 с): её хвост не перебит следующей фразой;
    # часы повторяют её по числу четвертей
    quarter = ['-ss', '7.70', '-t', '2.80', '-i', str(src), '-af', 'afade=t=out:st=2.35:d=0.45,' + LIMIT]
    strike = ['-ss', '25.50', '-t', '3.00', '-i', str(src), '-af', 'afade=t=out:st=2.40:d=0.6,' + LIMIT]
    ff(quarter + HQ + [str(SD / 'bells' / 'chime_quarter.wav')])
    ff(strike + HQ + [str(SD / 'bells' / 'chime_hourly_bell.wav')])
    ff(strike + ['-ar', '22050', '-ac', '1', '-c:a', 'pcm_s16le', '-map_metadata', '-1', '-fflags', '+bitexact',
                 str(SW / 'data' / 'sfx_hourly_bell.wav')])
    print('Бой: bells/chime_quarter.wav, bells/chime_hourly_bell.wav, data/sfx_hourly_bell.wav')


if __name__ == '__main__':
    bells()
    if '--bells-only' not in sys.argv:
        melodies()
