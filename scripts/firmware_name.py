# Image name per standard (VERSIONING 6, 8): <code>-<version>[-maturity]-<date>[-g<hash>].bin
# Taken from version.json written just before by standards/templates/adapters/platformio_pre.py.
Import("env")
import json, os
meta = os.path.join(env.subst("$BUILD_DIR"), "generated", "version.json")
if os.path.exists(meta):
    with open(meta, encoding="utf-8") as fh:
        env.Replace(PROGNAME=json.load(fh)["filename"])
