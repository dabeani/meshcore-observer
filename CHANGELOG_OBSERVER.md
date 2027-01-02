# MeshCore Observer firmware (dabeani) — Changelog

What this firmware adds to or changes in the firmware it is built on. Newest version at the top.

**Version numbers:** `v1.19.X.Y`

- `1.19`: the MeshCore version
- `X`: the build number of the upstream observer firmware this is based on ([agessaman/MeshCore](https://github.com/agessaman/MeshCore), whose own versions read `v1.19.0.X`; its changes are in [CHANGELOG.md](CHANGELOG.md))
- `Y`: the number of this firmware on top of it, counted up with every change listed here

The version is set in [src/helpers/ObserverVersion.h](src/helpers/ObserverVersion.h). The `ver` command, the web page and Home Assistant show it.

**Legend:** **New** = new capability · **Fix** = bug fix · **Improvement** = enhancement to existing behavior · **Internal** = under the hood · **Docs** = documentation · **Build** = build system.

## v1.19.3.27 — 2027-01-02

- **New** — WiFi tab: "Save power automatically". The WiFi receiver, which is on all the time as standard (88 mA according to the data sheet), sleeps between the beacons of the router, and the node sends only as loud as the router needs. It adjusts by itself, one step a minute: every step is tested with pings to the router and the router's confirmations, and taken back if it fails (next try after 1, 2, 4 … 48 hours). If the connection is lost, beacons are missed or frames stay unconfirmed, it goes back to full power with the receiver always on at once. `wifi.txpower` is the upper limit. Off as standard; `set wifi.autosave on`, no reboot. Dev Kit and Heltec V3.
- **New** — WiFi tab: a small statistic of it: what the WiFi draws now, what is or could be saved, how long the receiver is really on (measured), transmit power, signal at both ends, frames the router did not confirm, and the last adjustments with their reason.

## v1.19.3.26 — 2027-01-02

- **Improvement** — Statistics tab: light or dark is now decided by the page around it. The tab was always dark; now it is light when the web page is light and dark when it is dark, and changes along while it is open. That goes for everything in it: cards, charts, map, network, replay and spectrum. Only the waterfall picture of the Spectrum view keeps its dark colours, since there brighter means stronger. In Home Assistant the same page follows Home Assistant's theme (integration 1.4.9).

## v1.19.3.25 — 2027-01-02

- **New** — Multi SF (LR2021): a coding rate for sending on each extra spreading factor. Until now the node sent on every extra SF with the coding rate of the main one; meshes often differ, for example 4/5 on SF7 and 4/8 on SF8. In the Multi SF box of the Radio tab there is one choice per extra SF ("like the main SF", 4/5 to 4/8), or `set extra.cr 8:8` and `get extra.cr`. It applies to repeats, answers and the node's own adverts on that SF, from the next packet on, without a reboot. Standard is as before: like the main SF.
- **Improvement** — The airtime the node counts for its own packets on an extra SF, the duty cycle and the wait after a busy channel use the coding rate that is sent there.

## v1.19.3.24 — 2027-01-01

- **New** — Improve view: "Keep as it is". Every setting in the table that the page can make a proposal for has this button; the page then proposes nothing for it until "Allow proposals again" is pressed. For values that are set on purpose.
- **New** — Improve view: a proposal that was applied and taken back with "Undo" is not made again. It comes back only when 30 days have passed, the radio settings changed, or half or twice as many repeaters are heard directly; the table shows it as "undone by you" and tells why.
- **New** — Both are stored on the repeater in a small file of their own (`/improve.keep`, at most 24 entries), so every browser shows the same. `set improve.keep ID KIND [VALUE [REPEATERS [RADIO]]]` and `get improve.keep` are what the page uses.

## v1.19.3.23 — 2027-01-01

- **New** — Statistics tab, Improve view: a table of all settings that shape how the repeater serves the mesh (21 commands in the groups timing, hops and adverts, radio and sending). Each row shows the value now, the standard value, what the page would set, what that rests on (measured here, the law, seen in your mesh, usual practice without measurements, agreed in your mesh, your decision) and its state. A tap opens the rule in one sentence and, where there is a proposal, the button to apply it.
- **New** — Improve view: "How this page decides" lists the rules behind all proposals. Every rule points toward one value only, so following the page cannot go back and forth.
- **Improvement** — Improve view: after a change of `txdelay`, `rxdelay`, `cad` or `radio.rxgain` the page proposes nothing for that setting until a full day and 50 repeated packets are in (seven days at most). The table shows it as "being measured".

## v1.19.3.22 — 2027-01-01

- **Improvement** — Statistics tab, Improve view: one "Did it help?" card per setting. A setting that was switched several times, such as `cad` on, off and on again, got a card for each switch, which read like a fault that keeps coming back. Only the newest change of a setting is judged now.

## v1.19.3.21 — 2027-01-01

- **New** — Statistics tab, Radio view: the noise of this moment as tiles at the top. "Noise now, 869.618 MHz" is the noise floor on the node's own channel, refreshed with every reading of the page, with the value steadied over 5 minutes below it. On LR2021 boards a second tile shows the noise at 2.4 GHz, the chip's other band, and the strongest signal seen there.
- **New** — LR2021: the 2.4 GHz noise is measured only while the Radio view is open (web page or Home Assistant panel). Every two seconds the radio leaves its channel for about 11 ms, a third of the preamble of the shortest packets here, and reads the level in the middle of Wi-Fi channel 1, 6 or 11 in turn; the lowest of the latest six readings is shown as the noise. `get chip.band` does one such look at each of the three and tells how long the radio was away.
- **Fix** — Boards that cannot measure them showed empty values: a "Radio chip 0.0 °C" tile on SX1262 boards since v1.19.3.19, and "This node itself is +0 Hz off its set frequency … over 0 hours" since v1.19.3.20 on every board until the measurement was there. The "not known" markers were wiped when the statistics were set up. Home Assistant showed the same 0.0 °C.

## v1.19.3.20 — 2027-01-01

- **New** — Version numbers of this firmware: `v1.19.X.Y`, with the MeshCore version, the build of the upstream observer firmware and the number of this firmware on top of it. `ver`, the web page and Home Assistant show it. This changelog lists every version.
- **New** — Statistics tab, "Transmitters off frequency": a sentence tells how far the node's own frequency is off and how exact that number is, once six hours of network time answers are there (LR2021 boards with the MQTT observer; from `get chip.clock`).
- **New** — LR2021: `get chip.status` and `get chip.status.noise` compare the chip's packet status of packets that cannot be MeshCore with that of all others. The LR2021 board counted hundreds of packets of types that do not exist, the SX1262 board next to it two in the same six days; this was to find the bit that tells them apart. There is none: the status byte with the "checksum present" bit only ever gains bits on this chip. `get chip.fit` therefore counts, from the exact number of symbols the chip timed, whether each packet's length fits one with a checksum or one without. Counting only.

## v1.19.3.19 — 2026-12-31

- **New** — Statistics tab, Device view: the temperature of the radio chip with its lowest and highest value since the restart (LR2021 boards; the chip measures it itself). The Home Assistant panel shows the same tile.
- **New** — LR2021: `get chip.clock` measures how far the node's own radio frequency is off. The radio's crystal is compared with the processor's clock through the chip's time counter, and the processor's clock with network time through the hourly time answer the observer fetches anyway. Reads only; nothing is corrected.

## v1.19.3.18 — 2026-12-31

- **Fix** — LR2021: good packets were dropped as "rejected". When the driver found a header error left over from an earlier false packet start, it also cleared the chip's "header valid" flag of the packet that was arriving, and that packet was thrown away at its end although the chip had found no fault. On a Wio-LR2021 at a busy site this was 22 of 22 rejected receptions in 25 minutes, and about 1,700 in a day (4 % of the good ones, most of them on the extra SF8). The flag is now kept; in the 25 minutes after the change none was rejected. Same direction as upstream's draft #3512. `get rx.wipe` shows the counters, `get rx.empty` the latest receptions the chip ended without data  <sub>2026-12-31</sub>

## v1.19.3.17 — 2026-12-31

- **Improvement** — LR2021: the radio chip is asked for what the firmware had to estimate. Packet starts it could not read are counted by the chip itself (polling had found about a third of them, so the number in the Statistics tab rises); the coding rate of each packet comes from the chip's timestamps, exact to a few microseconds; `get chip` shows the chip's temperature, `get chip.rx` its counters next to the firmware's, `get chip.gain` how often strong signals made the receiver turn itself down. All of it only reads from the chip. Home Assistant (integration 1.4.7): sensors for the radio chip's temperature and the turned-down share  <sub>2026-12-31</sub>

## v1.19.3.16 — 2026-12-31

- **Improvement** — Web page with several clients: commands that only read (`get …`, `stats-…`) wait in their own queue on the node instead of the one shared slot. Six clients reading without a pause got every answer, in 0.2 seconds on average; before, some ended as "busy" after several seconds  <sub>2026-12-31</sub>
- **New** — Statistics tab, Radio: how many packets arrived without an error since the restart but could not be used, by reason  <sub>2026-12-31</sub>
- **Improvement** · **Upstream** — Taken over from `observer-firmware`: the marwoj MQTT preset logs in with the node's own key (JWT) instead of a shared username and password  <sub>2026-12-31</sub>
- **New** — Home Assistant (integration 1.4.5, page updated in 1.4.6): sensors "Running on battery", "On battery since", "Battery time left (by the last run)", "Last run on battery", "Radio watchdog restarts" and "Received but unusable packets"; warning sensors "Channel full" and "Noise high" with limits in the integration's settings (50 % and −100 dBm by default), for automations and notifications  <sub>2026-12-30</sub>

## v1.19.3.15 — 2026-12-30

- **New** — Statistics tab, Device: backup of the statistics. "Save to a file" downloads everything the node has collected; "Restore from a file" puts it back, for example after a full erase. The upload is checked completely before anything is replaced, and what the node had stays in its second file until the save after the next  <sub>2026-12-30</sub>

## v1.19.3.14 — 2026-12-30

- **New** — `get rx.reject`: packets the radio received without an error but the mesh could not use, by reason and spreading factor, with the latest one; `get rx.reject.last` shows the first bytes of the latest three. Counting only  <sub>2026-12-30</sub>

## v1.19.3.13 — 2026-12-30

- **Improvement** — get rx.reject: packets received without an error that the mesh could not use, by reason and SF.

## v1.19.3.12 — 2026-12-30

- **New** — Statistics tab, Device: runs on battery. The node notes when it left the charger, how far the voltage fell and whether the charger came back or the node went off, and keeps this across restarts. While on battery the page says for how long, and how much is left by the last run from such a charge. On battery the statistics are saved every 15 minutes  <sub>2026-12-30</sub>
- **Improvement** — German, Slovak and Hungarian texts of the Statistics tab reviewed entry by entry: one form of address and one word for the same thing in each language, wrong or unclear sentences corrected. A command that meets "busy" is tried again after a random pause  <sub>2026-12-30</sub>

## v1.19.3.11 — 2026-12-30

- **Fix** — Web page with several clients: a command's result is kept for the client that sent it until it was fetched (3 seconds at most). Before, a second client sending at that moment took the slot over and the first got "404 unknown request"; with two clients at once, 42 of 60 commands failed that way. The other client now gets "busy" and the Statistics tab tries again by itself  <sub>2026-12-30</sub>
- **New** — `get rx.watchdog`: how often the radio watchdog restarted listening since boot, when, and after how long a silence. The noise value on the Stats tab is steadied like the stored one  <sub>2026-12-30</sub>

## v1.19.3.10 — 2026-12-30

- **Fix** — Statistics tab: "Channel busy", the airtime chart and "Room on the channel" now include failed receptions, each with the average airtime of the readable packets on its spreading factor (an estimate; before, they counted as free air, which showed about 25 % where it was about 36 %). The stored noise floor is the median of the readings of 5 minutes instead of one reading, which a beginning packet could lift by many dB  <sub>2026-12-30</sub>

## v1.19.3.9 — 2026-12-30

- **New** — Statistics tab, Radio: how many packet starts the radio could not read (too weak, disturbed, another LoRa network, or noise), a lower bound, on SX1262 and LR2021; `get rx.unread`. Improve and the Radio tab note that extra spreading factors from SF9 on use a shorter packet start than SF7 and SF8, for which the LR2021 has one setting only  <sub>2026-12-30</sub>

## v1.19.3.8 — 2026-12-29

- **New** — Statistics tab, Radio: failed receptions of the last 24 hours by reason (too weak, disturbed, broken off, rejected) and their share per hour over 7 days, per spreading factor; `get rx.fail` lists the latest ones  <sub>2026-12-29</sub>

## v1.19.3.7 — 2026-12-29

- **Fix** · **Upstream** — Taken over early from MeshCore `dev`: bounds checks for PATH, TRACE, CONTROL and anonymous requests (malformed packets could make the node read outside its buffers), the SX1262 AGC lock-up under strong interference, restart of receiving after a change of the radio settings, lost packet buffers, floods with 64 hops, ACKs delivered twice, `setperm` with an empty key, transmit budget rounding, ESP32 temperature below 0 °C  <sub>2026-12-29</sub>
- **New** — The coding rate of each received packet, measured from how long it lasted (`get rx.cr`, `get rx.cr.last`, Statistics tab: Airtime). The received airtime uses it, on SX1262 and LR2021. Seen on a real mesh: 4/5 on SF7, but mostly 4/8 on SF8, whose airtime was shown about a quarter too low  <sub>2026-12-29</sub>
- **New** — Statistics tab, Device: how often the node had to send although the channel had not become free for 4 seconds  <sub>2026-12-29</sub>
- **Fix** — Heltec V3 with the Statistics tab: the battery voltage is averaged over many readings, and "no battery" is recognised instead of shown as a voltage jumping between 3.7 and 4.7 V  <sub>2026-12-29</sub>
- **Improvement** — Airtime in the Statistics tab follows the settings the radio runs on at the moment (spreading factor, bandwidth, coding rate, preamble), also during `tempradio`; before, it used the saved ones.  <sub>2026-12-28</sub>

## v1.19.3.6 — 2026-12-28

- **Improvement** — Statistics: airtime follows the radio's current settings, the chip's coding rate is for diagnosis only.

## v1.19.3.5 — 2026-12-28

- **Fix** — Statistics tab: own packets that came back on another SF no longer count as heard again (it showed "15 of 14"); a node whose announced position does not fit its signal is left out of the ranges and named in the overview; a short relay ID that also fits an unnamed relay is no longer shown under a name; with a full node list, the nodes of 24 hours are marked as a minimum and none are called new; a single wrong battery reading is ignored; the node's position is no longer missing when the settings load slowly. Home Assistant: the same (integration 1.4.1)  <sub>2026-12-28</sub>

## v1.19.3.4 — 2026-12-27

- **Fix** — LR2021: bytes left over from a broken-off reception no longer get into the next packet, and packets the radio reports as received although it holds no data for them are dropped; before, they went on as garbage and were counted as received. `get rx.stats` counts both  <sub>2026-12-27</sub>
- **New** — Statistics tab, Radio (LR2021): the gain the receiver chose for each packet, and which nodes transmit off frequency. Both use what https://github.com/beala/lr2021-re found out about the chip  <sub>2026-12-27</sub>

## v1.19.3.3 — 2026-12-27

- **Fix** — After a firmware upload in the web portal, the node restarts only when the statistics are saved completely; before, it could restart in the middle of it and lose up to an hour  <sub>2026-12-27</sub>

## v1.19.3.2 — 2026-12-27

- **New** — Statistics tab: one switch at the top shows every view for all spreading factors together or for a single one. Nodes, relays, sending, repeating, crossing packets and the reasons for not repeating are now counted per SF as well; statistics collected so far are kept. Home Assistant has the same switch (integration 1.3.0)  <sub>2026-12-27</sub>

## v1.19.3.1 — 2026-12-26

- **Fix** — With extra spreading factors set, a repeater repeats each packet only on the SF it arrived on and answers on the SF of the request; before, everything went out on the main SF, which carried traffic from one SF to another  <sub>2026-12-25</sub>
- **New** — Home Assistant: choose for each repeater which users may open the MeshCore page (integration 1.2.0)  <sub>2026-12-26</sub>
- **New** — Icon and logo for the Home Assistant integration (1.1.1), drawn by `scripts/home_assistant_brand.py`  <sub>2026-12-26</sub>
- **New** — Page in the sidebar of Home Assistant with the same Statistics views as the web portal (integration 1.1.0); `/api/home` now also has `part=flows` and the position of the node  <sub>2026-12-26</sub>
- **New** — Up to 8 browsers can be signed in to the web portal at once; a new login no longer ends the others  <sub>2026-12-25</sub>
- **New** — With extra spreading factors set, a repeater sends its own adverts on every one of them, not only on the main SF  <sub>2026-12-25</sub>
- **New** — Statistics tab in the web portal (Wio-LR2021 Dev Kit, `WITH_STATISTICS`): an overview in plain sentences, live packets, node map with radar fallback, packet replay, network graph, usefulness of the repeater, airtime, traffic, radio, nodes and device health, counted per spreading factor and saved hourly  <sub>2026-12-25</sub>
- **New** — Choose per MQTT slot which spreading factors it publishes (`mqttN.sf`, also in the portal), and set `extra.sf` in the portal, on Multi SF builds  <sub>2026-12-25</sub>
- **New** · `platformio` — Seeed Wio-LR2021 Dev Kit: repeater and MQTT observer repeater, with Multi SF receive  <sub>2026-12-25</sub>
- **Improvement** — Statistics tab: 40 % less memory, replies are streamed instead of built in RAM, the page fetches only what changed; now also on the Heltec V3 (shorter lists, `STATISTICS_COMPACT`)  <sub>2026-12-26</sub>
- **New** — Statistics tab: *Improve* suggests settings that make the repeater safer or more useful, with the evidence, and can apply and undo them; *Spectrum* shows the band around the node as a live waterfall (LR2021, SX1262)  <sub>2026-12-26</sub>
- **Fix** — With extra spreading factors set, the node no longer takes a packet on a slower SF for finished while it is still arriving, and does not send into it  <sub>2026-12-26</sub>
- **Fix** — Receive airtime (`stats`, portal, MQTT) counts packets on extra spreading factors at their own length on Multi SF builds  <sub>2026-12-26</sub>
- **New** — Statistics tab in English, German, Slovak and Hungarian: it follows the browser's language and can be switched at the top right  <sub>2026-12-26</sub>
- **Fix** — Statistics tab: texts that said something else than what is measured (watchdog, `cad`, time to pass on, "today" for the last 24 hours, listen-only nodes), and the colours of the weekly heat maps  <sub>2026-12-26</sub>
- **New** — Statistics tab, Improve: "Did it help?" compares before and after for every change of `txdelay`, `rxdelay`, `cad`, `int.thresh`, `tx` and `radio.rxgain`  <sub>2026-12-26</sub>
- **Fix** — Statistics tab, Improve: advice on delays now follows the measured time per spreading factor instead of the number of neighbours, and no longer recommends switching `cad` on  <sub>2026-12-26</sub>
- **Improvement** — With extra spreading factors set, each SF has its own duplicate filter with the full 160 places, so a busy SF no longer shortens the memory of the others; MeshCore's own filter is unchanged again  <sub>2026-12-26</sub>
- **Fix** — `cad` on LR2021 radios: with extra spreading factors set, the scan ran with a detector setup the chip allows only for receiving, and always on the main SF. It now checks the SF the packet is sent on, confirms "busy", never waits longer than one packet can last and adjusts its sensitivity; `get cad.stats` shows the result. A packet that has just arrived is no longer lost to the scan  <sub>2026-12-26</sub>
- **New** — Home Assistant without MQTT (Wio-LR2021 Dev Kit observer, `WITH_HOME_ASSISTANT`): the integration in `homeassistant/` finds the repeater on the network and shows its statistics as sensors; access needs a key of its own  <sub>2026-12-26</sub>
- **New** — Blue LED of the Wio-LR2021 Dev Kit: off, sending, receiving, both, sign of life or only on problems (`led`, `led.flash`); screen always on, off or automatic, with adjustable brightness (`display.mode`, `display.brightness`). Also in the portal's new *Smart home* view  <sub>2026-12-26</sub>
- **New** — Firmware upload in the web portal (ESP32): pick a `firmware.bin` on the WiFi tab and the node installs it and reboots. It refuses merged images and wrong-chip files, and asks for confirmation before flashing an image for another board, an untagged image, or one older than the node's settings format  <sub>2026-11-07</sub>
- **New** — `webconfig.autostart` (also a switch in the portal): the web portal starts at boot as soon as the network is up, on by default; turn it off per node, or per build with `-D WEBCONFIG_AUTOSTART_DEFAULT=0`  <sub>2026-11-07</sub>
- **New** — Web portal on the RAK4631 + RAK13800 Ethernet observer, the same page and API served over the W5100S (LAN mode)  <sub>2026-11-07</sub>
- **New** · `platformio` — MQTT observer repeater and room-server configs for Heltec V2  <sub>2026-11-07</sub>
- **Fix** — With powersaving on and the bridge off, a repeater could sleep while the web portal was open  <sub>2026-11-07</sub>
