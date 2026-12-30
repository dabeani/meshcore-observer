"""The calculations, without Home Assistant."""

import json
import pathlib
import re

import pytest
from custom_components.meshcore_observer import model
from custom_components.meshcore_observer.api import clean_host
from custom_components.meshcore_observer.sensor import SENSORS

BASE = pathlib.Path(__file__).parents[1] / "custom_components" / "meshcore_observer"


@pytest.mark.parametrize("typed", ["10.1.1.1", " http://10.1.1.1/ ", "HTTP://10.1.1.1/#x", "https://10.1.1.1"])
def test_clean_host(typed):
    assert clean_host(typed) == "10.1.1.1"


def test_external_sensors():
    # battery, 21.5 °C, 48 %, 12.5 V on channel 2, chip 47.5 °C
    got = model.external("01740192" "016700d7" "016860" "027404e2" "016701db")
    assert got == {("ext_temperature", "1"): 21.5, ("ext_humidity", "1"): 48, ("ext_voltage", "2"): 12.5}
    assert model.external("01740192" "016701db") == {}
    assert model.external("01740192" "0267ffce" "02670014" "016701db") == {("ext_temperature", "2"): -5, ("ext_temperature", "2.2"): 2}
    assert model.external("") == {}
    assert model.external("017401920367") == {}                   # cut off
    assert model.external("01740192" "02ff1122" "016701db") == {}   # a type nobody knows


def live(**k):
    return {"now": 1798295117, "tx": 5, "tx_fail": 0, "bytes_tx": 100, "hour_rx": 9, "floods": 100, "crossed": 40, "sfs": [], "rep": [], "fate": [], "cross": [], **k}


def test_bridge_adds_up_ids_of_different_length():
    nodes = {"nodes": [{"k": "87f531aabbccddee", "n": "Bridge"}]}
    cross = [[1, "87f5", 8, 7, 9, 0, 10.0], [1, "87f531", 8, 7, 9, 0, 10.0], [1, "3a67", 8, 7, 9, 0, 12.0], [0, "", 7, 8, 5, 0, 30.0]]
    assert model.bridge(live(cross=cross), nodes) == ("Bridge", 50)
    assert model.bridge(live(cross=[[1, "87f5", 8, 7, 9, 0, 10.0], [1, "3a67", 8, 7, 9, 0, 9.0]]), nodes) is None
    assert model.bridge(live(), nodes) is None


def test_never_more_own_packets_back_than_sent():
    out = {}
    model._live(live(rep=[[7, 10, 5, 1, 900, 0, 5], [8, 10, 5, 1, 900, 4, 6]]), out)
    assert out[("own_picked", "8")] == 100 and out[("own_picked", "7")] is None


def test_new_nodes_are_unknown_when_the_list_is_full():
    n = {"k": "87f531aabbccddee", "n": "A", "t": 2, "f": 190000, "l": 195000, "c": 1, "h": 1, "sf": 7, "sm": 128}
    for most, wanted in ((1, None), (2, 1)):
        out = {}
        model._nodes({"now": 200000, "max": most, "nodes": [n], "relays": [], "edges": []}, out)
        assert out[("nodes_new", "")] == wanted


def test_last_hour():
    h = {"now": 7200, "slots": [[300, 99, 0, 0, 99999, 0, 0, 0, []],
                                [3900, 3, 0, 0, 3300, -110, 4100, 100, [[7, 100, 33000, 4.0]]],
                                [6900, 6, 0, 0, 6600, None, None, None, [[7, 100, 33000, 2.0], [8, 50, 66000, -1.0]]]]}
    out = {}
    model._history(h, out)
    assert out[("hour_tx", "")] == round(9 * 3600 / 3300)
    assert out[("hour_tx_air", "")] == pytest.approx(0.3)
    assert out[("hour_busy", "")] == pytest.approx(0.3 + 4)
    assert out[("hour_sf_snr", "7")] == pytest.approx(3)
    assert out[("hour_sf_air", "8")] == pytest.approx(2)
    # failed receptions count with the average airtime of the readable packets on their SF
    h["fail"] = [[300, [[7, 9, 9, 9, 9]]], [3900, [[7, 10, 5, 5, 0], [9, 1, 0, 0, 0]]], [6900, [[8, 1, 2, 1, 1]]]]
    model._history(h, out)
    assert out[("hour_busy", "")] == pytest.approx(0.3 + 4 + 0.2 + 0.2)


def test_battery_runs():
    went_off, charger = [1000, 34000, 4168, 2940, 2], [50000, 60000, 4010, 3650, 1]
    assert model.battery([]) == {("on_battery", ""): False, ("battery_since", ""): None, ("battery_left", ""): None, ("battery_last", ""): None}
    v = model.battery([went_off, charger])                      # on the charger; the latest run ended by it
    assert v[("on_battery", "")] is False and v[("battery_last", "")] == pytest.approx(10000 / 3600)
    v = model.battery([went_off, charger, [90000, 97200, 4160, 3810, 0]])
    assert v[("on_battery", "")] is True and v[("battery_since", "")].timestamp() == 90000
    assert v[("battery_left", "")] == pytest.approx((33000 - 7200) / 3600)   # by the run that went on until the node went off
    assert model.battery([went_off, [90000, 97200, 3900, 3810, 0]])[("battery_left", "")] is None   # began at another charge
    assert model.battery([charger, [90000, 97200, 4010, 3810, 0]])[("battery_left", "")] is None    # no run to the end yet
    assert model.battery([went_off, [90000, 130000, 4160, 3000, 0]])[("battery_left", "")] == 0     # already longer than last time
    out = {}
    model._history({"now": 0, "slots": []}, out)                # older firmware: no sensors
    assert ("on_battery", "") not in out


def test_empty_node():
    """Right after the first start: no clock, nothing heard."""
    st = {"sf": 7, "stats": None}
    v = model.values(st, live(now=0, floods=0, crossed=0), {"now": 0, "slots": []}, {"now": 0, "nodes": [], "relays": []})
    assert v[("nodes", "")] == 0 and v[("crossed", "")] is None and v[("fate_repeated", "")] == 0


def test_every_sensor_is_named_in_every_language():
    english = json.loads((BASE / "translations" / "en.json").read_text())

    def keys(x, path=""):
        return {path} if not isinstance(x, dict) else {k for a, b in x.items() for k in keys(b, f"{path}/{a}")}
    assert set(english["entity"]["sensor"]) == set(SENSORS)
    for lang in ("de", "sk", "hu"):
        other = json.loads((BASE / "translations" / f"{lang}.json").read_text())
        assert keys(other) == keys(english)
        for name, e in english["entity"]["sensor"].items():
            assert re.findall(r"\{\w+\}", e["name"]) == re.findall(r"\{\w+\}", other["entity"]["sensor"][name]["name"]), name
        names = [e["name"] for e in other["entity"]["sensor"].values()]
        assert len(set(names)) == len(names)


def test_page_is_the_same_as_in_the_portal():
    """After a change in webui/: python3 scripts/sync_home_assistant.py"""
    from pathlib import Path
    root = Path(__file__).parents[2]
    copy = root / "homeassistant/custom_components/meshcore_observer/frontend"
    for name in ("statistics.js", "lang/de.json", "lang/sk.json", "lang/hu.json"):
        assert (root / "webui" / name).read_bytes() == (copy / name).read_bytes(), name
