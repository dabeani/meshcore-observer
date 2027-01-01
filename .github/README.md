# MeshCore Observer

Repeater firmware for [MeshCore](https://github.com/meshcore-dev/MeshCore) that also shows what happens in
the mesh around it: in its own web portal, over MQTT, and in Home Assistant.

![Overview in the web portal](../docs/_assets/observer/portal-overview.jpg)

<p align="center">
  <a href="https://buymeacoffee.com/bmks"><img src="https://img.shields.io/badge/Buy%20me%20a%20coffee-Support%20MeshCore%20Observer-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black" alt="Buy me a coffee"></a>
</p>

This is a fork of [agessaman/MeshCore](https://github.com/agessaman/MeshCore), which adds the MQTT observer to
MeshCore. The general description of MeshCore is in the [original README](../README.md).

## What this fork adds

- **Statistics in the web portal**, in English, German, Slovak and Hungarian: overview, live packets, map,
  replay of single packets, network graph, airtime, radio, nodes and device
- **Suggestions for better settings**, based on what the repeater measured
- **Spectrum** with a waterfall of the channel and its surroundings
- **Several spreading factors at once** on the LR2021 (Multi SF). Packets are repeated only on the
  spreading factor they arrived on, never carried over to another one
- **Seeed Wio-LR2021 Dev Kit** as a new board
- **Home Assistant**, directly over the local network, with
  [meshcore-observer-ha](https://github.com/dabeani/meshcore-observer-ha)

| | |
|---|---|
| ![Suggestions](../docs/_assets/observer/portal-improve.jpg) | ![Spectrum](../docs/_assets/observer/portal-spectrum.jpg) |
| ![Replay of a packet](../docs/_assets/observer/portal-replay.jpg) | ![What the repeater contributes](../docs/_assets/observer/portal-repeater.jpg) |
| ![Home Assistant](../docs/_assets/observer/ha-overview.jpg) | ![Map in Home Assistant](../docs/_assets/observer/ha-map.jpg) |
| ![The device: battery runs and memory](../docs/_assets/observer/portal-device.jpg) | ![The device in Home Assistant](../docs/_assets/observer/ha-device.jpg) |

*All pictures come from the simulator in this repository. Names, positions and values are invented.*

## Firmware

Ready-made files are under [Releases](https://github.com/dabeani/meshcore-observer/releases). *Latest build* follows
every change.

Versions read `v1.19.X.Y`: `1.19` is the MeshCore version, `X` the build of the upstream observer firmware this is
based on, `Y` the number of this firmware on top of it. The `ver` command, the web page and Home Assistant show it;
[the changelog](../CHANGELOG_OBSERVER.md) lists every version.

| Board | File |
|---|---|
| Seeed Wio-LR2021 Dev Kit | `Wio_LR2021_DevKit_repeater_observer_mqtt`, without MQTT and portal `Wio_LR2021_DevKit_repeater` |
| Heltec V3 | `Heltec_v3_repeater_observer_mqtt` |
| Heltec V4 | `heltec_v4_repeater_observer_mqtt` |
| Seeed Xiao S3 WIO | `Xiao_S3_WIO_repeater_observer_mqtt` |
| RAK4631 with Ethernet | `RAK_4631_repeater_ethernet_observer_mqtt` |

- `-firmware-merged.bin`: first installation over USB, at address `0x0`
- `-firmware.bin`: update through the web portal; the settings stay
- `-firmware.zip`: RAK4631

Statistics and Spectrum are in the firmware for the Dev Kit and the Heltec V3. Multi SF, the light settings and
Home Assistant need the Dev Kit for now. `ota update` does not work with these files, so please update through
the portal.

## Documentation

- [Settings and commands](../docs/cli_commands.md)
- [MQTT observer](../MQTT_IMPLEMENTATION.md)
- [What changed in this firmware](../CHANGELOG_OBSERVER.md), version by version
- [What changed in the observer firmware it is built on](../CHANGELOG.md)

Try the portal without a device: `python3 scripts/webconfig_mock_server.py`, password `password`.
