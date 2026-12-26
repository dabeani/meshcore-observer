"""Setting up, sensors, changes and errors, in a running Home Assistant."""

import json
import urllib.request

import pytest
from homeassistant import config_entries
from homeassistant.config_entries import ConfigEntryState
from homeassistant.const import STATE_UNAVAILABLE
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers import entity_registry as er
from homeassistant.helpers.service_info.zeroconf import ZeroconfServiceInfo
from pytest_homeassistant_custom_component.common import MockConfigEntry

DOMAIN = "meshcore_observer"
NODE = "ee0142aabbccddee"


def cli(host, cmd):
    """One command on the node, the way the portal sends it."""
    def call(path, body=None, cookie=""):
        req = urllib.request.Request(f"http://{host}{path}", None if body is None else json.dumps(body).encode(), {"Cookie": cookie})
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.loads(r.read()), (r.headers.get("Set-Cookie") or "").split(";")[0]
    import time
    _, cookie = call("/api/login", {"password": "password"})
    cli.n = getattr(cli, "n", 0) + 1
    rid = f"{cli.n:016x}"
    call("/api/cli", {"reqid": rid, "cmds": [cmd]}, cookie)
    for _ in range(40):
        r, _c = call(f"/api/cli/result?reqid={rid}&from=0", cookie=cookie)
        if r["results"]:
            return r["results"][0]["reply"]
        time.sleep(.1)
    raise AssertionError("no reply")


@pytest.fixture
async def key(hass, mock_server):
    reply = await hass.async_add_executor_job(cli, mock_server, "set ha.key new")
    assert reply.startswith("OK - key: ")
    return reply.split()[-1]


@pytest.fixture
async def entry(hass, mock_server, key):
    e = MockConfigEntry(domain=DOMAIN, unique_id=NODE, title="Mock Repeater", data={"host": mock_server, "key": key}, options={"neighbours": True, "map": True})
    e.add_to_hass(hass)
    assert await hass.config_entries.async_setup(e.entry_id)
    await hass.async_block_till_done()
    return e


def eid(hass, platform, what):
    found = er.async_get(hass).async_get_entity_id(platform, DOMAIN, f"{NODE}_{what}")
    assert found, what
    return found


def state(hass, platform, what):
    return hass.states.get(eid(hass, platform, what))


async def test_sensors(hass, entry):
    assert entry.state is ConfigEntryState.LOADED
    assert state(hass, "sensor", "battery").state == "4.02"
    assert state(hass, "sensor", "ext_temperature_1").state == "21.5"
    assert state(hass, "sensor", "sf").state == "7, 8, 9"
    assert state(hass, "sensor", "sf_rx_7").attributes["unit_of_measurement"] == "packets"
    assert float(state(hass, "sensor", "hour_busy").state) > 0
    assert state(hass, "binary_sensor", "radio_error").state == "on"
    assert state(hass, "binary_sensor", "radio_error").attributes["channel_busy"] is True
    entries = er.async_entries_for_config_entry(er.async_get(hass), entry.entry_id)
    kinds = {e.unique_id for e in entries}
    assert len(kinds) == len(entries) > 130
    bad = [e.entity_id for e in entries if not hass.states.get(e.entity_id) or hass.states.get(e.entity_id).state == STATE_UNAVAILABLE]
    assert not bad
    assert any("neighbour_snr" in k for k in kinds)
    assert not [e.entity_id for e in entries if "which" in (hass.states.get(e.entity_id).name or "")]
    assert hass.states.async_entity_ids("geo_location")


async def test_changes(hass, entry, mock_server):
    led, bright = eid(hass, "select", "led"), eid(hass, "number", "display_brightness")
    await hass.services.async_call("select", "select_option", {"entity_id": led, "option": "heartbeat"}, blocking=True)
    await hass.services.async_call("number", "set_value", {"entity_id": bright, "value": 25}, blocking=True)
    await hass.services.async_call("button", "press", {"entity_id": eid(hass, "button", "identify")}, blocking=True)
    assert hass.states.get(led).state == "heartbeat" and hass.states.get(bright).state == "25.0"
    assert await hass.async_add_executor_job(cli, mock_server, "get led") == "> heartbeat"
    assert await hass.async_add_executor_job(cli, mock_server, "get display.brightness") == "> 25"
    await entry.runtime_data.async_refresh()
    assert hass.states.get(bright).state == "25.0"


async def test_access_switched_off_and_new_key(hass, entry, mock_server):
    await hass.async_add_executor_job(cli, mock_server, "set ha.key off")
    with pytest.raises(HomeAssistantError):
        await hass.services.async_call("select", "select_option", {"entity_id": eid(hass, "select", "led"), "option": "off"}, blocking=True)
    await entry.runtime_data.async_refresh()
    await hass.async_block_till_done()
    assert state(hass, "sensor", "battery").state == STATE_UNAVAILABLE
    flow = hass.config_entries.flow.async_progress()[0]
    assert flow["context"]["source"] == "reauth"
    new = (await hass.async_add_executor_job(cli, mock_server, "set ha.key new")).split()[-1]
    r = await hass.config_entries.flow.async_configure(flow["flow_id"], {"key": "wrong"})
    assert r["errors"] == {"key": "invalid_auth"}
    r = await hass.config_entries.flow.async_configure(flow["flow_id"], {"key": new})
    assert r["reason"] == "reauth_successful"
    await hass.async_block_till_done()
    assert state(hass, "sensor", "battery").state == "4.02"


async def test_adding_by_hand(hass, mock_server, key):
    r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
    r = await hass.config_entries.flow.async_configure(r["flow_id"], {"host": "127.0.0.1:1", "key": key})
    assert r["errors"] == {"base": "cannot_connect"}
    r = await hass.config_entries.flow.async_configure(r["flow_id"], {"host": f"http://{mock_server}/", "key": f" {key} "})
    assert r["type"] == "create_entry" and r["title"] == "Mock Repeater" and r["data"] == {"host": mock_server, "key": key}
    await hass.async_block_till_done()
    # changing an option reloads: without the neighbours' sensors, without the map
    o = await hass.config_entries.options.async_init(r["result"].entry_id)
    await hass.config_entries.options.async_configure(o["flow_id"], {"neighbours": False, "map": False})
    await hass.async_block_till_done()
    assert not hass.states.async_entity_ids("geo_location")
    assert r["result"].state is ConfigEntryState.LOADED


def found(host, node=NODE):
    from ipaddress import ip_address
    ip, port = host.split(":")
    return ZeroconfServiceInfo(ip_address=ip_address(ip), ip_addresses=[ip_address(ip)], port=int(port), hostname="meshcore-ee0142aa.local.",
                               type="_meshcore-http._tcp.local.", name="meshcore-ee0142aa._meshcore-http._tcp.local.", properties={"id": node, "name": "Mock Repeater"})


async def test_found_on_the_network(hass, mock_server, key):
    r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_ZEROCONF}, data=found(mock_server))
    assert r["step_id"] == "found"
    r = await hass.config_entries.flow.async_configure(r["flow_id"], {"key": key})
    assert r["type"] == "create_entry"
    await hass.async_block_till_done()
    r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_ZEROCONF}, data=found(mock_server))
    assert r["reason"] == "already_configured"


async def test_another_node_at_the_address(hass, mock_server, key):
    e = MockConfigEntry(domain=DOMAIN, unique_id="0011223344556677", data={"host": mock_server, "key": key})
    e.add_to_hass(hass)
    await hass.config_entries.async_setup(e.entry_id)
    assert e.state is ConfigEntryState.SETUP_RETRY


async def test_unload(hass, entry):
    assert await hass.config_entries.async_unload(entry.entry_id)
    await hass.async_block_till_done()
    assert entry.state is ConfigEntryState.NOT_LOADED
