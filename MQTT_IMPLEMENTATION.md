# MQTT Observer Firmware

Observer firmware turns a MeshCore repeater or room server into an uplink that publishes
the packets it hears to up to six MQTT brokers.

## Quick Start Guide

You need the device, WiFi credentials, and a console: USB serial at 115200 baud, or a
repeater admin login from the companion app.

**1. Flash.** Use the [MeshCore Observer Flasher](https://observer.gessaman.com/): pick
**MQTT Observer Firmware** and your device, then flash from Chrome or Edge. To build it
yourself, see [Build Configuration](#build-configuration).

**2. Set the radio** on a fresh flash. These must match the rest of your mesh:

```bash
set radio 910.525,62.5,7,5    # <freq_MHz>,<bw_kHz>,<sf>,<cr>
set tx 22
```

**3. Set the identity:**

```bash
set name MyObserver
set mqtt.iata SEA
set prv.key <64_hex_chars>    # optional: keep the identity of a node you are replacing
```

**4. Set WiFi.** The value is the rest of the line; do not add quotes.

```bash
set wifi.ssid YourWiFiNetwork
set wifi.pwd YourWiFiPassword
```

**5. Optional settings:**

```bash
set mqtt3.preset meshmapper   # add a broker (slots 1 and 2 default to Let's Mesh US and EU)
set timezone America/New_York # published timestamps stay UTC either way
set repeat off                # receive-only observer
```

**6. Reboot and verify:**

```bash
reboot
get link.status
get mqtt.status
```

The node joins WiFi, connects to each configured broker, and starts publishing. Its
MQTT origin is the node name.

## Broker Presets

Each of the six slots holds one preset:

```bash
set mqtt3.preset meshmapper
set mqtt3.preset none         # disable the slot
```

Broker address, transport, and credentials ship in the firmware. The **Extra setup**
column lists the presets that need more. Every preset except `meshrank` uses the
`meshcore/{iata}/…` topic layout, so `mqtt.iata` must be set (or `mqttN.iata` for
that slot, see [Per-slot region codes](#per-slot-region-codes)).

`get mqtt.presets` lists what the running firmware ships. The table matches the current build.

| Preset | Broker | Auth | Extra setup |
|--------|--------|------|-------------|
| `analyzer-us` | `wss://mqtt-us-v1.letsmesh.net:443/mqtt` | JWT | default slot 1 |
| `analyzer-eu` | `wss://mqtt-eu-v1.letsmesh.net:443/mqtt` | JWT | default slot 2 |
| `nz-analyzer` | `wss://meshcore-mqtt-1.baird.io:443` | JWT | |
| `meshmapper` | `wss://mqtt.meshmapper.net:443/mqtt` | JWT | |
| `meshrank` | `mqtts://meshrank.net:8883` | token in topic | `set mqttN.token <token>` |
| `waev` | `wss://mqtt.waev.app:443/mqtt` | JWT | |
| `meshomatic` | `wss://us-east.meshomatic.net:443/mqtt` | JWT | |
| `cascadiamesh` | `wss://mqtt-v1.cascadiamesh.org:443/mqtt` | JWT | |
| `tennmesh` | `mqtt://mqtt.tennmesh.com:1883` | user/pass (built in) | |
| `nashmesh` | `mqtt://mqtt.nashme.sh:1883` | user/pass (built in) | |
| `ctmesh` | `mqtt://mqtt.ctmesh.org:1883` | user/pass (built in) | |
| `chimesh` | `wss://mqtt.chimesh.org:443` | JWT | |
| `meshat.se` | `wss://meshcore-mqtt.meshat.se:443` | JWT | |
| `eastidahomesh` | `mqtt://live.eastidahomesh.com:1883` | none | |
| `coloradomesh` | `wss://mqtt.meshcore.coloradomesh.org:443` | JWT | |
| `dutchmeshcore-1` | `wss://collector1.dutchmeshcore.nl:443/mqtt` | JWT | |
| `dutchmeshcore-2` | `wss://collector2.dutchmeshcore.nl:443/mqtt` | JWT | |
| `meshcore-ca-1` | `wss://mqtt1.meshcore.ca:443/mqtt` | JWT | |
| `meshcore-ca-2` | `wss://mqtt2.meshcore.ca:443/mqtt` | JWT | |
| `meshcore-fi` | `wss://mc-mqtt.meshcore.fi:443/` | JWT | |
| `okimesh-1` | `wss://mqtt1.okimesh.org:9002/mqtt` | JWT | |
| `okimesh-2` | `wss://mqtt2.okimesh.org:9002/mqtt` | JWT | |
| `inwmesh` | `mqtts://scope.inwmesh.org:8883` | user/pass (per slot) | `set mqttN.username`, `set mqttN.password` |
| `bostonmesh` | `wss://mqttmc01.bostonme.sh:443/mqtt` | JWT | |
| `rflab` | `wss://mqtt.rflab.io:443` | JWT | |
| `ipnt.uk` | `wss://mqtt.ipnt.uk:443` | JWT | |
| `flmesh` | `wss://mcmqtt.jntconnections.com:443` | JWT | |
| `corecomms` | `wss://mqtt.corecomms.net:443/mqtt` | JWT | |
| `meshtexas` | `wss://mqtt.meshtexas.org:443/mqtt` | JWT | |
| `mesh-chaun14` | `mqtt://mqtt.mesh.chaun14.fr:1884` | user/pass (username is the public key) | `set mqttN.password` |
| `wcmesh` | `wss://mqtt.wcmesh.com:443` | JWT | |
| `atvirastinklas` | `wss://mqtt-mc.atvirastinklas.lt:443` | JWT | |
| `gomesh` | `wss://mqtt.gomesh.dev:443` | JWT | |
| `idahomesh` | `wss://mqtt.idahomesh.org:443/mqtt` | JWT | |
| `ntxmesh` | `wss://ntxmesh.dhovin.me:8883` | JWT | |
| `bsmesh` | `wss://mqtt.bsmesh.de:8885` | JWT | |
| `marwoj` | `mqtts://mqtt.marwoj.net:8883` | user/pass (built in) | |
| `sacmesh` | `wss://mqtt.sacmesh.org:443/` | JWT | |
| `upstatemesh` | `wss://mqtt.upst8me.sh:443/mqtt` | JWT | |
| `comchan` | `wss://obs.comchan.net:443/` | JWT | |
| `virginiamesh` | `wss://mqtt.virginiamesh.com:8883` | none | |
| `meshcore-analyzer-eu` | `wss://mqtt.meshcore-analyzer.eu:443` | JWT | |
| `nodakmesh` | `wss://mqtt.nodakmesh.org:443` | JWT | |
| `westmichmesh` | `wss://mqtt.westmichmesh.org:443` | JWT | |
| `meshsonar` | `wss://mqtt.meshsonar.com:443/mqtt` | JWT | Any configured MQTT region code |
| `custom` | your broker | user/pass, or JWT when `mqttN.audience` is set | see [Custom Brokers](#custom-brokers) |
| `none` | slot disabled | | |

`wss://` is WebSocket over TLS, `mqtts://` is MQTT over TLS, and `mqtt://` is unencrypted.

### Slots and Memory Limits

Fresh installs use `analyzer-us` in slot 1, `analyzer-eu` in slot 2, and `none` in 3-6.

- **With PSRAM:** all six slots can be active.
- **Without PSRAM:** at most two TLS slots (`wss://` or `mqtts://`); each needs about 40 KB
  of internal heap. Extra slots show as `(inactive)` in `get mqtt.status` and stay saved,
  so they activate if the settings move to a PSRAM board.
- **Classic ESP32 without PSRAM** (Heltec V2): plan on one TLS slot. A second usually
  fails with `mbedtls_ssl_setup` / esp-tls `0x8017`. Set the other slot to `none`.

**Neighbors publication** (`WITH_MQTT_NEIGHBORS`) is on for every PSRAM board, and for the
ESP32-S3 boards without PSRAM that set `-D MQTT_NEIGHBORS_WITHOUT_PSRAM=1` (Heltec V3/WSL3,
RAK3112, Heltec Tracker v1.1/v2). Those builds cap the table at 20 entries and spend about
7.4 KB of static DRAM (9.6 KB on room servers) plus up to 13 KB per publish, from the same
heap TLS uses. Classic ESP32 builds leave it off.

## CLI Commands

Commands work over serial and over a remote admin login unless marked *serial only*.

### MQTT Slots

`N` is the slot number, 1-6.

| Command | Purpose |
|---------|---------|
| `get/set mqttN.preset <name>` | Broker preset, `custom`, or `none` |
| `get/set mqttN.server <host or URL>` | Custom broker address |
| `get/set mqttN.port <1-65535>` | Custom broker port (optional when the URL has a scheme) |
| `get/set mqttN.username <user>` | For `custom` and per-slot presets such as `inwmesh` |
| `get/set mqttN.password <pass>` | Same; `get` shows the value on serial only |
| `get/set mqttN.token <token>` | Per-slot token, e.g. MeshRank; `get` shows the value on serial only |
| `get/set mqttN.topic <template>` | Topic template, `custom` slots only |
| `get/set mqttN.audience <aud>` | Switches a `custom` slot to JWT auth; bare `set` clears it |
| `get/set mqttN.iata <code>` | Region code for this slot's topics; bare `set` clears it back to `mqtt.iata` |
| `get/set mqttN.filter <all\|none\|list>` | Packet types sent to this slot |
| `get/set mqttN.sf <all\|list>` | Spreading factors sent to this slot (Multi SF builds) |
| `get/set mqttN.neighbors auto\|on\|off` | Neighbor snapshots for this slot; `auto` follows `mqtt.neighbors` (neighbors builds) |
| `get mqttN.diag` | Last connection error and timing for the slot |

Server and port apply only to `custom` slots. The username and password apply to
`custom` and to presets that take per-device credentials (`inwmesh`, `mesh-chaun14`).

#### Packet filters

Each slot has its own allowlist of payload types, by name or number:

```bash
set mqtt1.filter txt_msg,advert   # same as: set mqtt1.filter 2,4
set mqtt1.filter none             # stay connected for status/neighbors, send no packets
set mqtt1.filter                  # back to all
```

| Type | Name | Type | Name |
|------|------|------|------|
| 0 | `req` | 8 | `path` |
| 1 | `response` | 9 | `trace` |
| 2 | `txt_msg` | 10 | `multipart` |
| 3 | `ack` | 11 | `control` |
| 4 | `advert` | 12-14 | reserved (number only) |
| 5 | `grp_txt` | 15 | `raw_custom` |
| 6 | `grp_data` | | |
| 7 | `anon_req` | | |

- The filter covers `packets` and `raw` publishes for RX and TX. It does not affect
  forwarding, status, or neighbors. Changes apply live.
- `get mqttN.filter` answers in numeric form (`all`, `none`, or an ascending list).
- Filtered packets are dropped before they reach the publish queue. `get mqtt.stats`
  counts them as `filt=<n>`, and `get mqttN.diag` shows a slot's filter when it is not
  `all`. A long diag reply shortens it to `filter:<n>/16`.
- WebConfig shows the filter as a checkbox per type.

**Rolling back:** builds from the release that added filters onward ignore filters they
don't know about. Older builds reject the longer settings file and fall back to defaults,
losing WiFi and broker settings. Set every slot back to `all` before rolling back that far.

#### Spreading factors per slot (Multi SF)

Builds with `WITH_MULTI_SF` (LR2021 boards) receive up to three extra spreading
factors besides the main one (`set extra.sf 9,10`). Each slot chooses which of
them it publishes:

```
set mqtt1.sf all      # every SF this node receives (default)
set mqtt2.sf 8        # one SF
set mqtt3.sf 9,10     # a selection
```

The change applies at once. Packets this node transmits count as
the SF they were sent on. Repeats stay on the SF they arrived on.
Status and neighbors are always sent, and the packet filter still applies on top.
In the portal: **Radio → Multi SF** and **MQTT → Spreading factors**.

Other nodes may carry packets from one SF to another ("bridges"). This node does not, and
bridges do not disturb it: every SF has a duplicate filter of its own
(`MultiSFMeshTables.h`), so a packet is repeated at most once on each SF it arrives on,
however often a bridge sends it back. `cad` checks the SF the next packet goes out on
(`CadGuard.h`; `get cad.stats` shows what it found).

#### MeshRank

```bash
set mqtt3.preset meshrank
set mqtt3.token <token from the MeshRank website>
```

MeshRank receives status, packets, and neighbors under `meshrank/uplink/{token}/{device}/`.
It never receives `raw`, and its publishes are not retained.

### Custom Brokers

```bash
set mqtt3.preset custom
set mqtt3.server your-broker.example.com
set mqtt3.port 1883
set mqtt3.username your-username
set mqtt3.password your-password
```

**JWT:** setting `audience` switches the slot to the same Ed25519 JWT scheme the built-in
presets use. The node connects as `v1_{PUBLIC_KEY}`, renews the token before it expires
(24 h lifetime), and includes `mqtt.owner` / `mqtt.email` in the token when set.

```bash
set mqtt3.server wss://my-broker.example.com:443/mqtt
set mqtt3.audience my-broker.example.com
```

**LAN broker without TLS:** `set mqtt3.server ws://192.168.1.50:9001/mqtt`. Non-TLS URLs
skip certificate checks.

With a full URL (`mqtt://`, `mqtts://`, `ws://`, `wss://`), the port comes from the URL
or the scheme's default.

#### Topic templates

`set mqttN.topic` applies to `custom` slots only. The default is
`meshcore/{iata}/{device}/{type}`.

| Placeholder | Value |
|-------------|-------|
| `{iata}` | `mqttN.iata`, else `mqtt.iata` |
| `{device}` | public key, 64 hex chars |
| `{token}` | `mqttN.token` |
| `{type}` | `status`, `packets`, `raw`, or `neighbors` |

### Per-slot region codes

Brokers don't all draw regions the same way. A code one network expects can be
unknown to another, and some brokers reject codes they don't recognize.
`mqttN.iata` lets one observer publish to each slot under the code that network
uses:

```bash
set mqtt.iata SAT          # node-wide default, used by every slot without an override
set mqtt2.iata CRP         # slot 2 publishes meshcore/CRP/... instead
get mqtt2.iata             # > CRP
set mqtt2.iata             # clear: slot 2 follows mqtt.iata again
```

The override applies to every `meshcore/{iata}/…` topic the slot publishes and to
`{iata}` in a `custom` topic template. MeshRank topics don't carry a region code, so
it has no effect there. An empty or invalid override falls back to `mqtt.iata`.

### MQTT Shared Settings

| Command | Purpose | Default |
|---------|---------|---------|
| `get/set mqtt.origin <name>` | Origin name in payloads | node name |
| `get/set mqtt.iata <code>` | 3-character location code, uppercased; bare `set` clears | blank |
| `set mqtt.status on\|off` | Status messages (periodic and on connect) | on |
| `get/set mqtt.packets on\|off` | `packets` topic | on |
| `get/set mqtt.raw on\|off` | `raw` topic | off |
| `get/set mqtt.rx on\|off` | Publish received packets | on |
| `get/set mqtt.tx on\|off\|advert` | Publish transmitted packets; `advert` sends only this node's own adverts | advert |
| `get/set mqtt.advert.verify on\|off` | Drop received adverts with bad signatures (counted as `badsig=` in `mqtt.stats`) | off |
| `get/set mqtt.interval <1-60>` | Status interval, minutes | 5 |
| `get/set mqtt.neighbors auto\|on\|off` | Periodic neighbors publish (neighbors builds); `auto` only for presets that ask for it | auto |
| `get/set mqtt.neighbors.interval <12-336>` | Neighbors interval, hours | 24 |
| `get/set mqtt.breaker.interval <10-30>` | Minutes between retries once a slot stops reconnecting | 30 |
| `get/set mqtt.selfheal on\|off` | Reboot when MQTT is stuck in a state only a reboot clears; `get` shows the last cause and count | off |
| `get/set mqtt.ntp <host\|none>` | Primary NTP server; `set` syncs once to test it | `pool.ntp.org` |
| `get mqtt.ntp.diag` | Probe every NTP server without changing the clock; returns immediately and reports the last completed probe | |
| `get/set mqtt.owner <64 hex>` | Owner public key for JWT (`get` is serial only) | |
| `get/set mqtt.email <email>` | Owner email for JWT (`get` is serial only) | |
| `get mqtt.presets [start]` | List presets, paged; continue from `next:<idx>` | |
| `get mqtt.status` | Per-slot connection state | |

RX/TX, filter, and neighbors changes apply live. `get mqtt.analyzer.us` and
`get mqtt.analyzer.eu` remain for old scripts and report whether slot 1 or 2 holds that preset.

### Network and WiFi

| Command | Purpose |
|---------|---------|
| `get/set wifi.ssid <ssid>` | Up to 31 characters |
| `get/set wifi.pwd <password>` | Up to 63 characters; `get` shows it on serial only. `set wifi.pwd ` (trailing space) for an open network |
| `get/set wifi.powersave none\|min\|max` | Default `none` |
| `get/set wifi.txpower default\|2..20` | WiFi TX power cap in whole dBm; `default` follows the build's `MQTT_WIFI_TX_POWER`. Applies at once and on every WiFi start, including the setup AP. Replies show what the radio actually applied, which the chip rounds to its own steps |
| `get link.status` | Active medium, IP, signal, uptime, or the last disconnect reason |
| `get link.diag` | Why Ethernet or WiFi was chosen |
| `get link.dns` | Live DNS servers and what each medium's DHCP lease supplied |
| `get wifi.status` | Older WiFi-only form of `link.status` |

The SSID and password take everything after the first space, so spaces are fine and
quotes are stored literally. New credentials are used on the next reconnect, no reboot needed.

### Timezone

| Command | Purpose |
|---------|---------|
| `get/set timezone <tz>` | IANA name (`America/Los_Angeles`), abbreviation (`PST`, `CET`, `BST`, ...), or offset (`UTC-8`, `+5`) |
| `get/set timezone.offset <-12..14>` | Fallback hours when `timezone` is blank |

The timezone affects local display only. Published timestamps are always UTC.

### Firmware Updates (OTA)

Observer builds update themselves from the release manifest on observer.gessaman.com.

| Command | Purpose |
|---------|---------|
| `ota check` | Start a background check or read its cached result and age. Does not flash |
| `ota update` | Download and flash the newer build, then reboot (about 30 s offline) |
| `ota branch` | Show the selected channel, the channel this build came from, and the manifest URL |
| `ota branch prod` | Follow production (alias `stable`) |
| `ota branch beta` | Follow beta (alias `dev`) |
| `ota branch poll` | Follow the repeater polling channel on supported boards |
| `ota branch default` | Follow the channel this build came from |
| `start ota` | Serve a manual upload page (ElegantOTA) on the node's IP, or a `MeshCore-OTA` hotspot when offline. Stops after 15 minutes idle |
| `start ota ap` | Always use the `MeshCore-OTA` hotspot, e.g. on networks with client isolation |
| `stop ota` | Stop the manual upload page |

Older builds need a normal update on their current channel to pick up `ota branch poll`.

`ota branch` only saves the choice. Run `ota update` afterward to switch:

```bash
ota branch beta
ota check     # check started; read again in a few seconds
ota check     # [2s ago] update available: v1.18.0.3 (...) -> v1.18.0.7 (...) (channel switch)
ota update
```

`ota check` returns immediately. The first read starts a short-lived background task;
read again in a few seconds for the result, prefixed with its age. Reads reuse the
cache for 60 seconds, then return the cached result while starting one refresh.
Errors are cached too. Changing channels requires a result for that channel.
The bridge stays up, and a check does not defer MQTT self-heal. `ota update`
refuses while a check runs; retry after it finishes.
Checks are refused while an accepted update is pending or executing.

Cached `ota check` replies include:

- `up to date: <version>`
- `update available: <current> -> <new> (<n> behind | new base | channel switch)`
- `... [partition change: cable flash]`: the new build changes the partition table,
  which OTA can't write. Flash it by cable (see [Partition Table Changes](#partition-table-changes))

`ota update` refuses a channel switch to a build that can't read this node's saved
settings or lacks a transport the node uses (Ethernet). The reply says
`channel switch refused ... cable flash`. If [fault alerts](ALERTS.md) are on, the node
also announces the start of an update and any abort on the alert channel.

**Upload from the web portal (ESP32).** Logged in to the LAN portal, open the
WiFi tab, then **Firmware**, choose the build's plain `firmware.bin` (not the
`-merged.bin`) and press **Upload & install**. The node writes it into the
inactive OTA slot while it keeps running, checks it, and reboots into it. If
anything fails, the running firmware stays. The upload is refused outright if
the file is not an ESP32 app image for this chip, is a merged image, or is
larger than the OTA slot. It asks you to confirm first when the image:

- is built for a different board (each build carries `ota-variant:<variants dir>`),
- carries no observer build tags (stock MeshCore, or an observer build from before
  this feature), so its board can't be checked, or
- is older than this node's settings format or drops Ethernet support, so its
  settings may be reset.

The upload is not offered on the setup AP, which has no login. It is also not
offered on the RAK4631 Ethernet build. That board has no room for a second image:
the app area is 796 KB, the image is about 680 KB, and the board has no external
flash. Its bootloader only takes updates over USB (UF2) or Bluetooth DFU
(`start ota`).

### Web Configuration Portal

The portal configures WiFi, radio, MQTT slots, and filters from a browser. It is off by
default on a configured node.

| Command | Purpose |
|---------|---------|
| `start webconfig` | Serve the portal on the node's LAN IP (admin password required). With no WiFi configured it raises the setup AP instead |
| `start webconfig ap` | Force the setup AP. Run `set bridge.enabled off` first when the bridge is on WiFi |
| `stop webconfig` | Stop the portal |
| `set webconfig.autostart on\|off` | Start the portal on the LAN at every boot, as soon as the network is up (default `on`; set `off` to start it only on `start webconfig`). Also a toggle on the portal's WiFi/Network tab under **Web portal**. `stop webconfig` still stops it until the next reboot |

**Setup AP.** A node with no WiFi configured starts an open AP named
`MeshCore-Setup-XXXX` with a captive portal at `http://192.168.4.1/`. The display shows
both. The wizard steps through WiFi, radio, and MQTT, then saves and reboots. The AP stops
after 10 minutes with no client. Build with `-D WEBCONFIG_AP_PASSWORD='"..."'` to add WPA2.

**Security.** The setup AP has no login and sends credentials over plain HTTP, so
provision somewhere private and use LAN mode afterward. LAN mode uses the admin password,
a 20-minute idle session, and a 30-second lockout after five failed logins.

**ThinkNode M7 on Ethernet** with no WiFi configured opens the portal on the LAN at first
boot. The serial log and display show a one-time login code, and you must set a new
admin password.

**Applying changes.** MQTT settings apply live. Radio settings apply at reboot. Changing
WiFi saves and reboots; find the node's new IP on your router. If the portal is
unreachable, the serial CLI always works.

#### Statistics tab

Builds with `WITH_STATISTICS` add a **Statistics** tab to the portal,
behind the same login. **Overview** rates the mesh as seen from this node and says in
sentences what stands out; every line leads to the view behind it:

| View | Answers |
|------|---------|
| Improve | What you could change to make the repeater safer or more useful, and why |
| Live, Map | What arrives right now, and who is where |
| Replay | How one packet spread: every copy heard, with its arrival time and relays |
| Network | Who passes packets to whom, which relays you depend on, which links get better or worse, who carries packets from one SF to another |
| My repeater | How often you were the first to repeat a packet, and how often others carried it on |
| Airtime | Which packet types and relays use the channel, who sends adverts too often, whose clock is wrong |
| Traffic, Radio | When it is busy, signal quality, noise, range by direction; on the LR2021 also the receiver's gain and which nodes are off frequency |
| Spectrum | Who else sends around your channel or in the whole band, as a live waterfall |
| Nodes, Device | Every node heard; power, memory and MQTT servers |

Everything received is
counted per spreading factor. The switch at the top applies to every view: "All SFs" is
the sum, "SF7", "SF8" and so on show only that one. Battery, memory, noise floor, MQTT and
the spectrum belong to the device as a whole and are the same for every SF; the page says so.

- Sending, repeated packets per hour, crossing packets, the reasons for not repeating and
  the signal of nodes and relays heard on several SFs are counted per SF since the firmware
  of 27 December 2026. Earlier data is kept in the totals. The page says since when a value
  is counted and shows "—" where the per-SF part is missing. Builds with
  `STATISTICS_COMPACT` do not have this part.

- Kept: 300 nodes, 24 h in 5-minute steps, 7 days in hours, an average week, 7 daily
  signal averages per relay. The last 64 flood packets for Replay are not saved. When the node list is
  full, the node not heard for the longest time is replaced.
- Saved to flash once an hour and before every orderly reboot (portal, CLI, update). A
  power cut or crash loses at most the last hour.
- "Carried on" counts only what this node can hear itself, so the real number is higher.
- Who carries packets between SFs is worked out from their paths and is a best guess.
- **Improve** compares the settings with what was counted, for example how many packets
  were not repeated and why. Every suggestion names its evidence and what speaks against
  it. "Apply this" asks once more, runs the shown `set` command and offers to undo it.
- **Improve, timing** (`txdelay`, `rxdelay`, `direct.txdelay`, `cad`): judged per SF, only
  by the packets repeated since the last change. The time between hearing a packet and
  sending it is compared with the longest pause the settings can cause. When it is longer
  and `cad` is on, switching `cad` off is suggested: hardware CAD can hold packets back
  for about 4 s, which is why MeshCore leaves it off
  ([1.17.0](https://blog.meshcore.io/2026/08/09/release-1-17-0),
  [#3121](https://github.com/meshcore-dev/MeshCore/pull/3121)). The common tables "more
  neighbours, longer `txdelay`" are not used: no measurements support them, and in
  simulations longer pauses brought more confirmations back but fewer messages through
  ([#2337](https://github.com/meshcore-dev/MeshCore/pull/2337)). `rxdelay` only delays a
  repeat, it never saves one.
- **Did it help?** The node keeps its repeat counters as they were when one of the
  settings `txdelay`, `rxdelay`, `cad`, `int.thresh`, `tx` or `radio.rxgain` changes, from
  the portal, the CLI or over the mesh (the last 8 changes, saved). Improve compares
  before and after per SF. "Better" and "worse" need 50 repeated packets and a difference
  of two standard errors, or of a quarter in the time to pass on.
- **Spectrum** measures the signal level on one frequency after the other between
  packets: 33 frequencies within 8 bandwidths around the own channel, or the whole band.
  The radio leaves its channel for at most a quarter of a packet's preamble at a time and
  only while no packet arrives. It runs only while somebody has the view open. Radios:
  LR2021 and SX1262.
- The map images come from openstreetmap.org and are loaded by your browser, so that
  server sees which area you view. Without internet the map becomes a radar view.
- The tab speaks English, German, Slovak and Hungarian. It follows the browser's language;
  the choice at the top right is kept in that browser. The rest of the portal is English.
  To change a translation, edit `webui/lang/*.json`: the key is the English text, `|`
  separates plural forms. `python3 scripts/generate_statistics_ui.py --check` finds
  missing texts, and a build stops on them.
- Relays appear in packets only as the first bytes of their key, so a relay can
  match several known nodes; the page says so.

### Display

Observer builds with a screen:

| Command | Purpose | Default |
|---------|---------|---------|
| `get/set display.timeout <0-3600>` | Seconds before the screen blanks; `0` keeps it on | 60 |
| `get/set display.flip on\|off` | Rotate 180 degrees. Survives updates, so check it if a screen looks upside down | off |

Tap the panel or press USER to wake or blank the screen.

### Home Assistant without MQTT, LED and screen

Builds with `WITH_HOME_ASSISTANT` (Wio-LR2021 Dev Kit observer) serve their statistics directly to Home
Assistant: `GET /api/home?part=state|live|nodes|history|flows` and `POST /api/home?set=NAME&value=V`, with the
header `Authorization: Bearer KEY`. The key comes from `set ha.key new` or the portal's *Smart home* view.
It opens only this route: reading, the LED and the screen. While there is a key, the node announces itself
over mDNS as `_meshcore-http._tcp`. The route belongs to the web portal, so `webconfig.autostart` should be on.

The integration is in `homeassistant/`, commands are in `docs/cli_commands.md`, and an overview of the code is at the
top of `src/helpers/HomeSettings.h`.

### Radio Watchdog

`get/set radio.watchdog <0-120>` (minutes, default 5, `0` disables). If the radio sees no
packet, interrupt, or successful TX for that long, the firmware restarts receive mode.
This recovers radios that stop reporting interrupts without a reboot. On meshes that are
silent for long stretches, raise the interval or set `0`.

### Bridge

| Command | Purpose |
|---------|---------|
| `get/set bridge.enabled on\|off` | Master switch for the bridge |
| `get/set bridge.source rx\|tx` | For RS232 and ESP-NOW bridges. For MQTT, use `mqtt.rx` / `mqtt.tx` |

### SNMP

`set snmp on|off` and `set snmp.community <string>` (default `public`) take effect after a
restart. See [MQTT_SNMP.md](MQTT_SNMP.md).

### Diagnostics

| Command | Shows |
|---------|-------|
| `get mqtt.status` | Each slot's state; while periodic neighbors run, `nbr: <next>/<last>` |
| `get mqttN.diag` | Last error for slot N (TLS, socket, clock) and its filter |
| `get mqtt.stats` | Heap, queue depth, outbox, drops, `filt=`, `badsig=` |
| `get mqtt.stacks` | Free stack bytes per task: `b=` bridge, `l=` loop, `a=` async_tcp, `mN=` slot N client task |
| `get crash` | Last panic read from the flash core dump at boot: task, `pc`, `exc` (EXCCAUSE), `va` (EXCVADDR), ELF `sha` prefix, up to 8 backtrace PCs (`!` = corrupt backtrace); `none` if there was none |
| `clear crash` | Erase the flash core dump and forget the record |
| `get mqtt.config.valid` | `valid` when the saved MQTT settings pass validation |
| `memory` | Heap, internal RAM, largest free block, PSRAM |
| `tls.bundletest <host[:port]>` | Test a TLS handshake against the built-in certificate bundle |

## MQTT Topics

| Topic | Contents |
|-------|----------|
| `meshcore/{IATA}/{PUBLIC_KEY}/status` | Node status and stats. QoS 1, retained except on `meshrank` and `waev` |
| `meshcore/{IATA}/{PUBLIC_KEY}/packets` | Decoded packet with RF data |
| `meshcore/{IATA}/{PUBLIC_KEY}/raw` | Raw packet hex |
| `meshcore/{IATA}/{PUBLIC_KEY}/neighbors` | Zero-hop repeater neighbors with SNR, age, and scopes. QoS 0 |

`{PUBLIC_KEY}` is 64 hex characters. MeshRank uses `meshrank/uplink/{token}/{PUBLIC_KEY}/<type>`.

**Neighbors** publish after `discover.scopes`, or every `mqtt.neighbors.interval` hours
when periodic neighbors run. Which slots get the periodic snapshot:

- `mqttN.neighbors on` or `off` decides for that slot.
- `mqttN.neighbors auto` (the default) follows the node: `mqtt.neighbors on` sends to
  the slot; `mqtt.neighbors auto` (the default) sends only if the slot's preset asks
  for neighbor data (`cascadiamesh`, `chimesh`, `comchan`, `meshat.se`, `meshmapper`,
  `rflab`, `virginiamesh`).
- `mqtt.neighbors off` stops periodic snapshots on every slot.

The periodic cycle runs only while at least one slot would receive it. A manual
`discover.scopes` goes to every connected slot not set `off`. A periodic run first refreshes the neighbor table for 60 s
(like `discover.neighbors`), then queries each neighbor's scopes. A manual
`discover.scopes` during a refresh waits for it and says so:
`OK - scopes queued (47s discovery remaining)`.

## JSON Message Formats

All timestamps are UTC with an explicit `+00:00` offset.

### Status

```json
{
  "status": "online|offline",
  "timestamp": "2024-01-01T12:00:00.000000+00:00",
  "origin": "Device Name",
  "origin_id": "DEVICE_PUBLIC_KEY",
  "model": "device_model",
  "firmware_version": "firmware_version",
  "radio": "radio_info",
  "client_version": "meshcore/{firmware_version}",
  "repeat": "on|off",
  "stats": {
    "battery_mv": 4100,
    "uptime_secs": 3600,
    "packets_sent": 42,
    "packets_received": 128,
    "errors": 0,
    "queue_len": 0,
    "noise_floor": -110,
    "tx_air_secs": 12,
    "rx_air_secs": 340,
    "recv_errors": 2,
    "internal_heap": 102400
  }
}
```

`stats` and its fields are omitted when no value is available. Packet counts are totals
since boot.

After a panic, every status message for the rest of that boot also carries the record
`get crash` prints, read from the flash core dump:

```json
"crash": {"task": "loopTask", "pc": "400d1a2b", "exc": 28, "va": "00000010",
          "sha": "1a2b3c4d", "bt": "400d1a2b 400d5678 40089abc"}
```

Addresses are hex without `0x`; decode them against the ELF whose SHA-256 starts with
`sha`. A trailing `!` in `bt` marks a corrupt backtrace. The field is dropped if it would
overflow the status buffer. The flash dump is erased once a status carrying it has been
published (or on `clear crash`), so it survives boots where MQTT never connects.

### Packet

```json
{
  "origin": "MeshCore-HOWL",
  "origin_id": "A1B2C3D4E5F67890...",
  "timestamp": "2024-01-01T12:00:00.000000+00:00",
  "type": "PACKET",
  "direction": "rx|tx",
  "time": "12:00:00",
  "date": "01/01/2024",
  "len": "45",
  "packet_type": "4",
  "route": "F|D|T|U",
  "payload_len": "32",
  "raw": "F5930103807E5F1E...",
  "SNR": "12.5",
  "RSSI": "-65",
  "score": "234",
  "hash": "A1B2C3D4E5F67890",
  "path": ["aa", "bb", "cc"]
}
```

- Numeric fields are JSON strings. `time` and `date` are UTC.
- `SNR`, `RSSI`, and `score` appear on RX packets only. `score` is the rebroadcast score
  ×1000 (0-1000), the same number the serial RX log prints.
- `path` appears on direct-route packets: one lowercase hex token per hop, matching
  [meshcore-packet-capture](https://github.com/agessaman/meshcore-packet-capture).

### Raw

```json
{
  "origin": "MeshCore-HOWL",
  "origin_id": "A1B2C3D4E5F67890...",
  "timestamp": "2024-01-01T12:00:00.000000+00:00",
  "type": "RAW",
  "data": "F5930103807E5F1E..."
}
```

### Neighbors

```json
{
  "timestamp": "2024-01-01T12:00:00.000000+00:00",
  "origin": "MeshCore-HOWL",
  "origin_id": "A1B2C3D4E5F67890...",
  "total_neighbors": 2,
  "queried_neighbors": 2,
  "truncated": false,
  "self": { "scopes": "DEN,APRS", "default_scope": "*" },
  "neighbors": [
    { "pubkey": "0011223344556677...", "snr": 9.75, "heard_secs_ago": 42,
      "scopes": "DEN,APRS", "status": "responded" },
    { "pubkey": "8899AABBCCDDEEFF...", "snr": 12.5, "heard_secs_ago": null,
      "scopes": "DEN", "status": "responded" }
  ]
}
```

- Entries are sorted by usefulness. The list stops early when the 10 KB buffer fills or
  the 20-entry cap applies; compare its length with `total_neighbors`.
- `queried_neighbors` counts scope requests actually sent. `status` is `responded`,
  `timeout`, or `send_failed`.
- `heard_secs_ago: null` means unknown, never zero: the neighbor was last heard before
  the clock was set. It usually clears on the next cycle.
- `self.default_scope` is the node's `region default`, or `*` when unset.

## Behavior

**Connections.** Each slot reconnects with exponential backoff, then drops to a slow
periodic retry (`mqtt.breaker.interval`, default 30 min). Packets queue while a slot is down. When the network route changes
(Ethernet to WiFi or back), every slot disconnects cleanly and retries at once on the new
route. Each medium keeps its own DHCP DNS servers. When Wi-Fi or Ethernet drops and
comes back, every slot retries at once; a session the outage cut does not count against
the broker, unless the link keeps dropping within 30 s of coming up (40 s when the slot is
still marked connected at the polled edge).

**Self-heal.** With `mqtt.selfheal on`, the node alerts and reboots 1 min later when a
bridge stop never completes (10 min), an MQTT client cannot be stopped (30 min), or every
slot is down for 2 h while an NTP reply in the last hour shows the internet is reachable.
The all-slots-down hold adds up to 30 min of per-node random delay, chosen once at boot.
Slots refused by their broker do not count. It waits for 30 min of uptime, doubles the
hold per consecutive self-heal reboot (up to 8x), and only alerts after 5 in a row.
All-slots-down gets one reboot per outage, and only if no self-heal reboot of any cause
has occurred since the last healthy period; after that it only alerts. Ten healthy
minutes resets the count and re-arms all-slots-down, either with a connected slot or
with the bridge deliberately off and clean. Until then, the status payload carries `selfheal`
(`stop_unproven`, `client_quarantined` or `all_slots_down`) and `selfheal_n` (count) next
to `reset_reason`. While no slot is connected, the bridge
probes NTP about every 20 min without changing the clock.

**Ethernet (ThinkNode M7).** The observer uses Ethernet when it has a DHCP lease at boot,
otherwise WiFi, and switches at runtime. Without a cable, boot waits about 1 s for
Ethernet. The DHCP hostname is `meshcore-<node name>` on both.

**NTP.** JWT auth needs the correct time. The node syncs hourly from `mqtt.ntp`, then
`pool.ntp.org`, `time.google.com`, `time.cloudflare.com`, `time.aws.com`, and
`time.nist.gov`. Replies from unsynced servers, the wrong address, or with a mismatched
request stamp are ignored.

**Authentication** is fixed per preset: Ed25519 JWT (username `v1_{PUBLIC_KEY}`, renewed
before expiry), username/password (built in, or per slot), or none.

## Build Configuration

Observer environments are named `<board>_repeater_observer_mqtt` and
`<board>_room_server_observer_mqtt`. List them all with:

```bash
grep -rhoE '^\[env:[^]]*observer_mqtt\]' variants
pio run -e heltec_v4_repeater_observer_mqtt
```

The LilyGo T-LoRa V2.1-1.6 observer envs are parked (trailing `_` in the env name)
because the image no longer fits its 4 MB flash.

### RAK4631 + RAK13800 Ethernet (nRF52)

```bash
pio run -e RAK_4631_repeater_ethernet_observer_mqtt
```

This env runs the observer over the RAK13800 (W5100S) module. It uses the same observer
CLI, `/mqtt.json` storage, topics, JSON payloads, packet filters and fault alerts as the
ESP32 builds. The nRF52 bridge (`src/helpers/bridges/MQTTEthernetBridge.*`) has no TLS
stack, so it speaks plain `mqtt://` only. Every `wss://`/`mqtts://` preset (LetsMesh,
MeshMapper, ...) shows `no-tls` in `get mqtt.status` and never connects. Slot 1 defaults
to `custom`:

```
set mqtt1.server 192.168.1.10      (host, IP, or mqtt://host:port)
set mqtt1.port 1883
set mqtt1.username <user>          (optional)
set mqtt1.password <pass>          (optional)
set mqtt.iata VIE                  (needed for the default meshcore/{iata}/... topics)
get mqtt.status                    -> "> msgs: on, eth: up, 1: custom (ok), q:0"
get mqtt1.diag                     -> host, uptime, last error, next retry
get link.status  (or get eth.link) -> Ethernet link, IP and uptime
```

How it differs from the ESP32 bridge:

- It runs from the main loop. A broker connect attempt can block the loop for a few
  seconds, then backs off from 5 s up to 5 min.
- NTP runs over the Ethernet link and sets the node clock. As on ESP32, no broker
  connects before the first NTP sync (`get mqtt.status` shows `ntp: wait`; check with
  `get mqtt.ntp.diag`).
- Status messages and the packet queue behave as on ESP32; `internal_heap` reports the
  free nRF52 heap. The `alert.wifi` timer, `wifi.status` and `link.*` report the
  Ethernet link.
- Neighbors publication is on with the full `MAX_NEIGHBOURS` table. The snapshot is
  streamed to the broker, so the MQTT packet buffer does not limit it.
- The web config portal is the same page and API as on ESP32, served over the W5100S
  in LAN mode only: there is no setup AP or WiFi scan, and the WiFi settings card is
  hidden. A node that has not finished onboarding opens it at first boot with a
  one-time login code (serial and display), as the ThinkNode M7 does on Ethernet.
  Every response closes its connection to free the socket, and the portal always
  leaves one socket free for DNS, NTP and MQTT reconnects. So while a telnet
  session and an MQTT broker are both connected, the portal doesn't accept
  connections; close the telnet session to use it.
- Pull-OTA (`ota check`/`ota update`) is ESP32-only.
- The W5100S has four sockets, shared with the telnet CLI, DHCP, DNS and NTP, so only
  one broker is active at a time. `-D MQTT_ETH_MAX_ACTIVE_SLOTS=2` allows two, but then
  DNS and NTP fail while a telnet session is open.

### Partition Table Changes

Some observer builds use a different partition table than the board's other MeshCore
firmware. **The first time you move to one of these, flash the merged image
(`*-merged.bin`)** so the bootloader and partition table are written too. OTA works
normally after that.

| Environment (repeater and room server) | Partition table | App slot |
|-------------|----------------|----------|
| `LilyGo_T3S3_sx1262_*_observer_mqtt` | `min_spiffs.csv` (4 MB) | 1.875 MB |
| `LilyGo_T3S3_sx1276_*_observer_mqtt` | `min_spiffs.csv` (4 MB) | 1.875 MB |
| `Ebyte_EoRa-S3_*_observer_mqtt` | `min_spiffs.csv` (4 MB) | 1.875 MB |
| `Station_G2_*_observer_mqtt` | `default_16MB.csv` | 6.25 MB |
| `Station_G3_ESP32_*_observer_mqtt` (both RF slots) | `default_16MB.csv` | 6.25 MB |
| `LilyGo_TBeam_1W_*_observer_mqtt` | `default_16MB.csv` | 6.25 MB |

**A partition change usually erases settings** (WiFi, MQTT, name, admin password), so plan
to reconfigure. A device coming from non-MeshCore firmware is always erased.

To flash: use the [web flasher](https://observer.gessaman.com/), whose Download menu
also has the merged, erase, and bootloader files, or:

```bash
pio run -t mergebin -e LilyGo_T3S3_sx1262_repeater_observer_mqtt
esptool.py write_flash 0x0 .pio/build/LilyGo_T3S3_sx1262_repeater_observer_mqtt/firmware-merged.bin
```

### Build Flags

| Flag | Purpose |
|------|---------|
| `WITH_MQTT_BRIDGE=1` | MQTT bridge (required) |
| `WITH_SNMP=1` | SNMP agent |
| `MQTT_DEBUG=1` | Debug logging |
| `MQTT_WIFI_TX_POWER` | Board default WiFi TX power (default `WIFI_POWER_11dBm`); `set wifi.txpower` overrides it per node |

These set fresh-install defaults (see `src/helpers/MQTTDefaults.h`). They don't change a
node that already has `/mqtt.json`.

| Macro | Default |
|-------|---------|
| `MQTT_DEFAULT_SLOT1_PRESET` … `SLOT6_PRESET` | `analyzer-us`, `analyzer-eu`, then `none` |
| `MQTT_DEFAULT_IATA` | blank |
| `MQTT_DEFAULT_TIMEZONE` | blank |
| `MQTT_DEFAULT_TIMEZONE_OFFSET` | `0` |
| `WEBCONFIG_AUTOSTART_DEFAULT` | `1` (web portal starts at boot); `0` ships it off. Per node: `webconfig.autostart` |
| `WITH_MULTI_SF` | `mqttN.sf` and the portal's Multi SF settings; LR2021 radios only |
| `WITH_STATISTICS` | The portal's Statistics tab; about 290 KB of PSRAM. Without PSRAM also set `STATISTICS_COMPACT=1`: shorter lists (100 nodes instead of 300), about 45 KB of internal RAM. Also add `pre:scripts/generate_statistics_ui.py` to `extra_scripts` and `+<helpers/esp32/StatisticsService.cpp>` and `+<helpers/esp32/SpectrumService.cpp>` to `build_src_filter` (see `variants/wio_lr2021_devkit`) |
| `MQTT_DEFAULT_SLOT1_HOST` / `_PORT` / `_USERNAME` / `_PASSWORD` | unset; seeds a `custom` slot 1 (e.g. own broker) |

```ini
build_flags =
  -D MQTT_DEFAULT_SLOT1_PRESET='"meshcore-ca-1"'
  -D MQTT_DEFAULT_SLOT2_PRESET='"meshcore-ca-2"'
  -D MQTT_DEFAULT_IATA='"YYZ"'
  -D MQTT_DEFAULT_TIMEZONE='"America/Toronto"'
```

WiFi credentials can't be set at build time.

## Upgrading Settings

The first boot after an update converts older settings formats, including the pre-slot
`mqtt.analyzer.us` / `mqtt.server` layout, and keeps brokers, origin, IATA, WiFi, and
timezone. Firmware old enough to predate the separate observer settings file is the
exception: re-enter MQTT and WiFi settings after that upgrade. Details are in
[MQTT_INTERNALS.md](MQTT_INTERNALS.md#settings-upgrade--migration).

## Troubleshooting

**No WiFi:**

```bash
get wifi.ssid
get link.status            # shows the disconnect reason
set wifi.powersave none
```

**No MQTT messages:**

```bash
get bridge.enabled         # must be on
get mqtt.rx                # must be on
get mqtt.iata              # must be set for meshcore/{iata}/... presets
get mqtt.status
get mqtt1.diag             # TLS, socket, or clock error for slot 1
get mqtt1.filter           # none sends no packets
```

**JWT brokers reject the login:** check the clock with `get mqtt.ntp.diag`.

**Slots connect, then drop a few seconds later and the queue stays full:** usually a weak WiFi
uplink. The small handshake frames get through, but full-size publishes do not.

```bash
get link.status            # signal below about -70 dBm is marginal
set wifi.txpower 20        # raise the TX power cap; `default` reverts
```

Most builds, the Station G3 included, start at the 11 dBm build default (`MQTT_WIFI_TX_POWER`).

## Fault Alerts

The node can post a message on a LoRa group channel when WiFi or a broker stays down. See
[ALERTS.md](ALERTS.md).

## Developer Documentation

Source layout, upstream integration points, settings file format, and local testing:
[MQTT_INTERNALS.md](MQTT_INTERNALS.md).
