#!/usr/bin/env python3
"""Перегонка звуков для карты в максимальном качестве (WAV PCM16, 44,1 кГц, стерео).

    python audio/convert_hq.py

- мелодии: audio/sd_card/_source_mp3/{alarms,system}/*.mp3 -> audio/sd_card/{alarms,system}/
  номера и имена берутся из audio_manifest.csv (alarm_N__..., system_N__...), чтобы номера
  в будильниках не сдвинулись;
- как встроенный конвертер веб-менеджера файлов: пересэмплирование в 44,1 кГц, затем весь трек
  линейно масштабируется так, чтобы пик был -1 дБ (0,89 шкалы). Без лимитера: прежний alimiter
  сжимал атаки (ударные, согласные) и давал слышимые искажения на «горячих» MP3;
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
import math
import re
RESAMPLE = 'aresample=44100:filter_size=64:phase_shift=10:cutoff=0.97'   # swr, высокое качество (soxr в этой сборке нет)
PEAK_DB = 20 * math.log10(0.89)   # -1 дБ, как в веб-конвертере
PCM = ['-c:a', 'pcm_s16le', '-map_metadata', '-1', '-fflags', '+bitexact']


def peak_db(inp, af):
    r = subprocess.run([str(FFMPEG), '-hide_banner', '-nostats'] + inp +
                       ['-af', af + ',astats=measure_perchannel=none:measure_overall=Peak_level', '-c:a', 'pcm_f32le', '-f', 'null', '-'],
                       capture_output=True, text=True, encoding='utf-8', errors='replace')
    m = re.findall(r'Peak level dB:\s*(-?[\d.]+|-inf)', r.stderr)
    return float(m[-1]) if m and m[-1] != '-inf' else None


def convert(inp, dst, af_pre='', channels=None):
    """Два прохода: замер пика после пересэмплирования, затем запись с усилением до -1 дБ."""
    # Всё во float до самого конца: иначе цепочка сама уходит в s16 раньше и пик выше 0 дБ срезается
    af = (af_pre + ',' if af_pre else '') + 'aformat=sample_fmts=fltp,' + RESAMPLE + ',aformat=sample_fmts=fltp'
    pk = peak_db(inp, af)
    if pk is None:
        print('  ОШИБКА: не удалось замерить пик')
        return False
    gain = PEAK_DB - pk
    ch = ['-ac', str(channels)] if channels else []
    return ff(inp + ['-af', '%s,volume=%.3fdB' % (af, gain)] + ch + PCM + [str(dst)])


def src_channels(path):
    probe = str(FFMPEG).replace('ffmpeg.exe', 'ffprobe.exe') if str(FFMPEG).endswith('.exe') else 'ffprobe'
    r = subprocess.run([probe, '-v', 'error', '-select_streams', 'a:0', '-show_entries', 'stream=channels',
                        '-of', 'csv=p=0', str(path)], capture_output=True, text=True)
    try:
        return min(2, int(r.stdout.strip()))
    except ValueError:
        return 2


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
        if convert(['-i', str(src)], dst, channels=src_channels(src)):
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
    quarter = ['-ss', '7.70', '-t', '2.80', '-i', str(src)]
    strike = ['-ss', '25.50', '-t', '3.00', '-i', str(src)]
    convert(quarter, SD / 'bells' / 'chime_quarter.wav', 'afade=t=out:st=2.35:d=0.45', channels=2)
    convert(strike, SD / 'bells' / 'chime_hourly_bell.wav', 'afade=t=out:st=2.40:d=0.6', channels=2)
    if '--with-flash' in sys.argv:   # копия во внутренней памяти меняет data/ — только по запросу
        ff(strike + ['-af', 'afade=t=out:st=2.40:d=0.6,' + RESAMPLE, '-ar', '22050', '-ac', '1'] + PCM +
           [str(SW / 'data' / 'sfx_hourly_bell.wav')])
    print('Бой: bells/chime_quarter.wav, bells/chime_hourly_bell.wav, data/sfx_hourly_bell.wav')


if __name__ == '__main__':
    bells()
    if '--bells-only' not in sys.argv:
        melodies()
