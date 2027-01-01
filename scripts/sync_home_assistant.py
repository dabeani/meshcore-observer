"""Copies the Statistics page into the Home Assistant integration (LOCAL ADDITION).

    python3 scripts/sync_home_assistant.py                          after a change in webui/
    python3 scripts/sync_home_assistant.py ../meshcore-observer-ha  also into its repository

webui/ is the original; homeassistant/tests/test_model.py fails when the copies differ.
"""
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "homeassistant", "custom_components", "meshcore_observer")
FILES = {"statistics.js": "statistics.js", "lang/de.json": "lang/de.json", "lang/sk.json": "lang/sk.json", "lang/hu.json": "lang/hu.json"}

if __name__ == "__main__":
    for a, b in FILES.items():
        shutil.copyfile(os.path.join(ROOT, "webui", a), os.path.join(SOURCE, "frontend", b))
    if len(sys.argv) > 1:
        if not os.path.exists(os.path.join(sys.argv[1], "hacs.json")):
            sys.exit("not the integration's repository: " + sys.argv[1])
        target = os.path.join(sys.argv[1], "custom_components", "meshcore_observer")
        shutil.rmtree(target, ignore_errors=True)
        shutil.copytree(SOURCE, target, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        for name in ("README.md", "CHANGELOG.md"):
            shutil.copyfile(os.path.join(ROOT, "homeassistant", name), os.path.join(sys.argv[1], name))
        shutil.copytree(os.path.join(ROOT, "homeassistant", "images"), os.path.join(sys.argv[1], "images"), dirs_exist_ok=True)
