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
    assert state(hass, "binary_sensor", "on_battery").state == "on"
    assert float(state(hass, "sensor", "battery_left").state) == pytest.approx((33000 - 7500) / 3600, abs=.01)
    assert state(hass, "sensor", "watchdog").state == "2" and state(hass, "sensor", "rejected").state == "12"
    assert state(hass, "sensor", "radio_temp").state == "31.4" and state(hass, "sensor", "gain_reduced").state == "2.83"
    full, noise = state(hass, "binary_sensor", "channel_full"), state(hass, "binary_sensor", "noise_high")
    assert full.attributes["limit"] == 50 and full.state == ("on" if full.attributes["value"] >= 50 else "off")
    assert noise.attributes["limit"] == -100 and noise.state == ("on" if noise.attributes["value"] >= -100 else "off")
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
    await hass.config_entries.options.async_configure(o["flow_id"], {"neighbours": False, "map": False, "activity": True, "busy_limit": 1, "noise_limit": -130})
    await hass.async_block_till_done()
    for what, limit in (("channel_full", 1), ("noise_high", -130)):      # the limits from the settings apply
        s = hass.states.get(er.async_get(hass).async_get_entity_id("binary_sensor", DOMAIN, f"{NODE}_{what}"))
        assert s.attributes["limit"] == limit and s.state == ("on" if s.attributes["value"] >= limit else "off"), what
    assert s.state == "on"                                               # any noise value is above -130
    assert not hass.states.async_entity_ids("geo_location")
    assert r["result"].state is ConfigEntryState.LOADED

    def ids():
        return {e.unique_id for e in er.async_entries_for_config_entry(er.async_get(hass), r["result"].entry_id)}
    assert f"{NODE}_sf_last_7" in ids() and f"{NODE}_node_latest" in ids()
    assert not [i for i in ids() if "neighbour_snr" in i] and f"{NODE}_neighbours" in ids()
    # off again: they also disappear from the registry
    o = await hass.config_entries.options.async_init(r["result"].entry_id)
    await hass.config_entries.options.async_configure(o["flow_id"], {"neighbours": True, "map": False, "activity": False})
    await hass.async_block_till_done()
    assert not [i for i in ids() if "sf_last" in i or "node_latest" in i]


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


async def test_nothing_fills_the_activity_list(hass, entry):
    """Sensors without unit and state class appear there with every change."""
    from datetime import UTC, datetime
    before = {s.entity_id: s for s in hass.states.async_all("sensor")}
    for _ in range(2):
        await entry.runtime_data.async_refresh()
        await hass.async_block_till_done()
    noisy = [i for i, s in before.items() if hass.states.get(i).state != s.state and "unit_of_measurement" not in s.attributes and "state_class" not in s.attributes]
    assert not noisy, datetime.now(UTC)


async def test_panel(hass, entry, hass_ws_client, hass_client, mock_server):
    panel = hass.data["frontend_panels"]["meshcore-observer"].to_response()
    assert panel["title"] == "MeshCore" and panel["config"]["_panel_custom"]["module_url"].startswith("/meshcore_observer_files/panel.js?v=")
    web = await hass_client()
    for name in ("panel.js", "view.html", "host.js", "statistics.js", "lang/de.json"):
        assert (await web.get(f"/meshcore_observer_files/{name}")).status == 200, name
    ws = await hass_ws_client(hass)

    async def ask(**msg):
        await ws.send_json_auto_id(msg)
        return await ws.receive_json()
    nodes = (await ask(type="meshcore_observer/nodes"))["result"]
    assert nodes[0]["online"] and nodes[0]["state"]["name"] == "Mock Repeater" and "key" not in json.dumps(list(nodes[0]))
    eid_ = entry.entry_id
    for part, field in (("live", "events"), ("nodes", "nodes"), ("history", "slots"), ("flows", "flows")):
        assert field in (await ask(type="meshcore_observer/get", entry_id=eid_, part=part))["result"]
    assert (await ask(type="meshcore_observer/get", entry_id=eid_, part="setup"))["error"]["code"] == "invalid_format"
    assert (await ask(type="meshcore_observer/set", entry_id=eid_, name="display.brightness", value="40"))["success"]
    assert hass.states.get(eid(hass, "number", "display_brightness")).state == "40.0"
    assert (await ask(type="meshcore_observer/set", entry_id=eid_, name="led", value="disco"))["error"]["code"] == "unavailable"
    assert (await ask(type="meshcore_observer/set", entry_id=eid_, name="tx_power", value="1"))["error"]["code"] == "invalid_format"


async def test_panel_needs_admin_to_change(hass, entry, hass_ws_client, hass_read_only_access_token):
    ws = await hass_ws_client(hass, hass_read_only_access_token)
    await ws.send_json_auto_id({"type": "meshcore_observer/set", "entry_id": entry.entry_id, "name": "led", "value": "off"})
    assert (await ws.receive_json())["error"]["code"] == "unauthorized"


async def test_icon_and_logo(hass, entry, hass_ws_client, hass_client):
    """Home Assistant 2026.3 and newer takes them from the folder brand/."""
    import struct
    from pathlib import Path
    from homeassistant.setup import async_setup_component
    import custom_components.meshcore_observer as integration
    assert await async_setup_component(hass, "brands", {})
    ws, web = await hass_ws_client(hass), await hass_client()
    await ws.send_json_auto_id({"type": "brands/access_token"})
    token = (await ws.receive_json())["result"]["token"]
    folder = Path(integration.__file__).parent / "brand"
    for name, height in (("icon.png", 256), ("icon@2x.png", 512), ("logo.png", 256), ("logo@2x.png", 512), ("dark_logo.png", 256), ("dark_logo@2x.png", 512)):
        r = await web.get(f"/api/brands/integration/{DOMAIN}/{name}", params={"token": token})
        data = await r.read()
        assert r.status == 200 and data == (folder / name).read_bytes(), name
        w, h = struct.unpack(">II", data[16:24])
        assert h == height and (w == h) == name.startswith("icon"), name


async def test_page_for_chosen_users(hass, entry, hass_ws_client, hass_read_only_access_token, hass_read_only_user, hass_access_token):
    admin, guest = await hass_ws_client(hass, hass_access_token), await hass_ws_client(hass, hass_read_only_access_token)

    async def ask(ws, **msg):
        await ws.send_json_auto_id(msg)
        return await ws.receive_json()

    async def sees(ws):
        """In the sidebar, in the list, and the data itself."""
        panel = "meshcore-observer" in (await ask(ws, type="get_panels"))["result"]
        nodes = bool((await ask(ws, type="meshcore_observer/nodes"))["result"])
        data = await ask(ws, type="meshcore_observer/get", entry_id=entry.entry_id, part="live")
        assert data["success"] or data["error"]["code"] == "unauthorized"
        assert panel == nodes == data["success"]
        return panel

    async def choose(**options):
        o = await hass.config_entries.options.async_init(entry.entry_id)
        r = await hass.config_entries.options.async_configure(o["flow_id"], options)
        await hass.async_block_till_done()
        assert r["type"] == "create_entry"
    updates = []
    hass.bus.async_listen("panels_updated", updates.append)
    assert await sees(admin) and await sees(guest)                   # as before the option existed
    await choose(page_all=False)
    assert updates and await sees(admin) and not await sees(guest)
    await choose(page_all=False, page_users=[hass_read_only_user.id])
    assert await sees(admin) and await sees(guest)
    assert (await ask(guest, type="meshcore_observer/set", entry_id=entry.entry_id, name="led", value="off"))["error"]["code"] == "unauthorized"
    # everyone and single users together: the dialog explains instead of ignoring the choice
    o = await hass.config_entries.options.async_init(entry.entry_id)
    r = await hass.config_entries.options.async_configure(o["flow_id"], {"page_all": True, "page_users": [hass_read_only_user.id]})
    assert r["errors"] == {"page_users": "all_or_chosen"}
    hass.config_entries.options.async_abort(o["flow_id"])
    # a deleted user does not block the dialog
    hass.config_entries.async_update_entry(entry, options={**entry.options, "page_users": ["gone"]})
    await choose(page_all=False)
    assert entry.options["page_users"] == [] and not await sees(guest)
    await choose(page_all=True)
    assert await sees(guest)
