"""Simulated mesh for webconfig_mock_server.py (LOCAL ADDITION, not in upstream):
answers /api/statistics the way src/helpers/NodeStatistics.h does. All nodes are made up."""

import math
import os
import random
import time

# What the node counts per spreading factor: "" = from the start, "late" = since yesterday
# (firmware updated), "none" = an older firmware without it.
SPLIT = os.environ.get("MOCK_SPLIT", "")
HOME = (39.7392, -104.9903)   # the mock node's position
_rnd = random.Random(7)
_PLACES = ["Demo North", "Demo Ridge", "Sample Hill", "Test Tower", "Example Peak", "Demo Harbour", "Sample Lake", "Test Valley", "Example Mast", "Demo Mill", "Sample Bridge",
           "Test Summit", "Example Farm", "Demo East", "Sample Forest", "Test Quarry", "Example Dam", "Demo West", "Sample Point", "Test Meadow"]   # invented, also used for the screenshots


def _node(i):
    kind = 2 if i < 20 else _rnd.choice([1, 1, 1, 1, 3, 4])
    name = _PLACES[i] if i < 20 else {1: "Companion %d", 3: "Room %d", 4: "Weather %d"}[kind] % i
    dist, ang = abs(_rnd.gauss(0, 26)) + 1.5, _rnd.random() * 6.283
    n = {"k": "%016x" % _rnd.getrandbits(64), "n": name, "t": kind, "sf": 7, "sm": _rnd.choice([1 << 7, 1 << 7, 1 << 7 | 1 << 8, 1 << 9, 1 << 7 | 1 << 8 | 1 << 9]),
         "c": _rnd.randint(1, 160), "h": 0 if dist < 22 else _rnd.randint(1, 5)}
    n["mh"] = n["h"]
    now = int(time.time())
    n["f"] = now - _rnd.randint(3600, 9 * 86400)
    n["l"] = now - int(abs(_rnd.gauss(0, 30000)))
    if i % 7 != 6:
        n["lat"] = round(HOME[0] + dist / 111 * math.cos(ang), 6)
        n["lon"] = round(HOME[1] + dist / 75 * math.sin(ang), 6)
    n["ck"] = _rnd.choice([0, 1, -2, 3, 0, 1, 2, -1, -7260, 86400 * 9]) if i % 5 else 4
    if n["h"] == 0:
        s = 12 - dist * 0.9 + _rnd.gauss(0, 2)
        sp = [int((s + _rnd.gauss(0, 1.5)) * 4) for _ in range(12)]
        n.update(d=_rnd.randint(1, 60), ld=n["l"], snr=sp[-1] / 4, best=max(sp) / 4, rssi=int(-95 - dist), sp=sp)
        n["fo"] = [n["d"], int(900 + _rnd.gauss(0, 900))]
    if SPLIT != "none" and bin(n["sm"]).count("1") > 1:
        n["s"] = _per_sf(n)
    return n


def _per_sf(n):
    """The node on each of its SFs, see nodesJson(): adds up to the totals"""
    r, sfs, out = random.Random(n["k"]), [f for f in (7, 8, 9) if n["sm"] >> f & 1], []
    left, dleft = n["c"], n.get("d", 0)
    for i, f in enumerate(sfs):
        end = i == len(sfs) - 1
        c, d = (left if end else int(left * .7)), (dleft if end else int(dleft * .7))
        left, dleft = left - c, dleft - d
        row = [f, n["f"] + i * 7200, n["l"] - i * 5400, c, n["h"] + (1 if i and n["h"] else 0)]
        if d:
            sp = [x - i * 9 + r.randint(-3, 3) for x in n["sp"]]
            row += [d, n["ld"] - i * 5400, sp[-1] / 4, max(sp) / 4, n["rssi"] - 2 * i, sp]
        out.append(row)
    return out


def split(n, snr=None):
    """n packets over three SFs, as [[sf, packets(, average snr)], ...]"""
    a, b = int(n * .7), int(n * .2)
    rows = [[7, a], [8, b], [9, n - a - b]]
    return [r if snr is None else r + [round(snr - r[0] + 7, 2)] for r in rows if r[1]]


NODES = [_node(i) for i in range(64)]
RELAYS = [n for n in NODES if n["t"] == 2]
DIRECT = [n for n in RELAYS if n["h"] == 0]


class Sim:
    def __init__(self):
        self.seq, self.events, self.last = 0, [], time.time() - 170
        self.t0 = int(time.time()) - 6 * 86400
        self.tx = 9120
        types = [310, 280, 5200, 3900, 14100, 9800, 120, 90, 2600, 410, 60, 4200, 0, 0, 0, 160]
        hops = [8200, 9100, 7400, 5200, 3000, 1700, 800, 400, 200, 80, 30, 0, 0, 0, 0, 0, 0]
        hist = [30, 90, 260, 700, 1500, 2400, 3300, 4100, 4700, 5000, 4900, 4300, 3600, 2700, 1800, 1000, 500, 220, 90, 40]
        self.sfs = {}
        for sf, k, snr in ((7, .7, 2.1), (8, .2, -1.4), (9, .1, -5.2)):
            t, h, g = ([int(v * k) for v in a] for a in (types, hops, hist))
            n, now = sum(t), int(time.time())
            self.sfs[sf] = {"sf": sf, "rx": n, "dup": n // 5, "flood": sum(h), "bytes": n * 61, "air": n * 90 * 2 ** (sf - 7),
                            "last": now, "snr": snr, "weak": -7.5 - 2.5 * (sf - 6), "weak_at": now - 40000,
                            "strong": 13.25 - sf + 7, "strong_at": now - 200000, "mh": 10 - sf + 7, "mh_at": now - 90000,
                            "types": t, "hops": h, "hist": g, "tx": int(9120 * k),
                            "tair": [v * w * 2 ** (sf - 7) for v, w in zip(t, (90, 80, 120, 45, 190, 140, 150, 130, 85, 70, 60, 60, 60, 60, 60, 90))]}
        self.flows = []
        self.rep = [[7, 5210, 2890, 1640, 940, 24, 21], [8, 1380, 410, 160, 1610, 24, 15], [9, 420, 300, 40, 2300, 24, 3]]
        self.edges = {}
        for _ in range(900):
            p = self.path()
            for a, b in zip(p, p[1:]):
                self.edges[(a, b)] = self.edges.get((a, b), 0) + 1

    @staticmethod
    def path():
        n = min(6, int(random.expovariate(0.6)))
        p = random.sample(RELAYS, n)
        if p:
            p[-1] = DIRECT[min(len(DIRECT) - 1, int(random.expovariate(0.5)))]
        return [x["k"][:4] for x in p]

    def flow(self, t):
        """One flood packet with all its copies, arriving over a few seconds"""
        stem = [x["k"][:4] for x in random.sample(RELAYS, random.randint(1, 5))]
        own, ty, sf = random.random() < .08, random.choice([2, 4, 4, 5, 5, 8]), random.choice([7, 7, 7, 8, 9])
        copies, ms, rep = [], 0, []
        for k in range(random.choice([1, 1, 2, 3, 4, 5, 7, 9])):
            path = stem[:random.randint(0, len(stem))] + [x["k"][:4] for x in random.sample(DIRECT, random.randint(1, 2))]
            if rep and random.random() < .3:
                path = rep_path + [random.choice(DIRECT)["k"][:4]]
            path = list(dict.fromkeys(path)) or [DIRECT[0]["k"][:4]]
            copies.append([ms, sf if random.random() < .93 else 8, round(random.gauss(0, 5), 2), "".join(path)])
            if not rep and not own:
                rep, rep_path = [[sf, ms + 700, len(path) + 1]], path + [SELF[:4]]
            ms += random.randint(200, 2600)
        if own:
            ty, rep = 4, [[sf, 0, 0]]
        src = random.choice(NODES)["k"][:8] if ty == 4 and not own else ""
        return [len(self.flows) + 1, t, ty, random.randint(30, 150), int(own), src, 2, len(copies), rep, copies]

    def run(self):
        while len(self.flows) < 30 or self.flows[-1][1] < time.time() - 6:
            self.flows.append(self.flow(int(time.time()) - max(0, (30 - len(self.flows)) * 7)))
        while self.last < time.time():
            self.last += random.expovariate(0.45)
            self.seq += 1
            t = int(self.last)
            if random.random() < 0.15:
                self.tx += 1
                self.events.append([self.seq, t, 1, 4, 1, 0, 7, 0, 0, 90, 0, "", 2, ""])
                continue
            ty = random.choice([2, 3, 4, 4, 4, 5, 5, 8, 11])
            p, sf, snr = self.path(), random.choice([7, 7, 7, 7, 8, 8, 9]), round(random.gauss(0, 6) * 4) / 4
            snr = max(-19, min(13, snr))
            dup = int(random.random() < 0.2)
            src = random.choice(NODES)["k"][:8] if ty == 4 else ""
            f = self.sfs[sf]
            f["rx"] += 1
            f["dup"] += dup
            f["flood"] += 1
            f["types"][ty] += 1
            f["tair"][ty] += 120
            f["hops"][len(p)] += 1
            f["last"] = t
            self.events.append([self.seq, t, 0, ty, 1, len(p), sf, snr, int(-105 + snr * 2 + random.gauss(0, 5)),
                                random.randint(12, 180), dup, src, 2, "".join(p)])
        self.events = self.events[-128:]

    def live(self, since):
        self.run()
        since = 0 if since > self.seq else since
        now = int(time.time())
        fate = [[now // 86400 - k, 900 - 60 * k, 0, 12, 210, 4, 30, 2, 0] for k in range(5)]
        more = {} if SPLIT == "none" else {
            "split": now - 86400 if SPLIT == "late" else self.t0,
            "by": [[7, 6380, 371, 5210, 2890, 1640], [8, 1990, 380, 1380, 410, 160], [9, 1152, 53, 420, 300, 40]],
            "fates": [[d[0], sf] + [int(x * k) for x in d[1:]] for d in fate[:1 if SPLIT == "late" else 5] for sf, k in ((7, .7), (8, .2), (9, .1))]}
        if not os.environ.get("MOCK_OLD_FIRMWARE"):  # firmware from 2026-12-29 on
            more = {**more, "chip_temp": [31.4, 24.8, 33.1], "own_freq": [305, 300, 16], "noise_now": [-109, 869618], "noise_band2": [-101, -58], "forced": 1, "rejected": [0, 9, 2, 1, 0], "cr": [[7, 934, 0, 1, 35, 6], [8, 141, 0, 0, 1585, 6]]}
        return {**more, "now": now, "seq": self.seq, "since": self.t0, "gain_since": self.t0,
                "gain": [[sf] + [int(k * v) for v in (4, 9, 20, 60, 90, 160, 300, 520, 900, 1700, 3900, 8800, 21000)] for sf, k in ((7, .7), (8, .2), (9, .1))], "tx": self.tx, "tx_fail": 2, "bytes_tx": self.tx * 70,
                "hour": now // 3600 * 3600 - 72000, "hour_rx": 512, "sfs": list(self.sfs.values()), "self": SELF, "floods": 9120,
                # cad switched off 30 h ago (and on and off before: only the newest gets a card), txdelay changed long before
                "changes": [[now - 108000, 2, 1, 0, [[7, 4700, 2400, 1400, 4700 * 2900], [8, 1050, 210, 100, 1050 * 4200]]],
                            [now - 200000, 2, 0, 1, [[7, 3100, 1500, 900, 3100 * 2900]]],
                            [now - 300000, 2, 1, 0, [[7, 2500, 1200, 700, 2500 * 2900]]],
                            [now - 900000, 0, 100, 50, [[7, 1900, 940, 560, 1900 * 3000]]]], "fate": fate, "crossed": 402, "rep": self.rep,
                "cross": [[1, DIRECT[2]["k"][:4], 7, 8, 251, now - 60, 120.5], [1, DIRECT[2]["k"][:4], 8, 7, 51, now - 90, 20.5],
                          [1, RELAYS[9]["k"][:4], 7, 8, 140, now - 60, 44.0], [2, "", 7, 8, 40, now - 900, 40.0], [0, "", 8, 9, 41, now - 4000, 41]],
                "events": [e for e in self.events if e[0] > since][-100:]}

    def nodes(self):
        rel = {}
        for (a, b), c in self.edges.items():
            rel[b] = rel.get(b, 0) + c
        now = int(time.time())
        r, today = random.Random(5), now // 86400
        relays = []
        for i, n in enumerate(DIRECT):
            drop = {1: -6, 3: 5}.get(i, 0)
            relays.append([n["k"][:4], [x + [x[1] * 150 * 2 ** (x[0] - 7)] for x in split(rel.get(n["k"][:4], 1), n["snr"])], n["best"],
                           now - (30000 if i == 4 else 60 * i),
                           [[today - k, 60, round(n["snr"] + r.gauss(0, .5) + (0 if k else drop), 1)] for k in range(6)]])
            row = relays[-1]
            if SPLIT != "none" and len(row[1]) > 1:
                row.append([[x[0], row[2] - 2.5 * j, row[3] - 900 * j, [[a, max(1, b >> 2 * j), round(c - 2.5 * j, 1)] for a, b, c in row[4]]] for j, x in enumerate(row[1])])
            else:
                row.append([])
            row.append([200 - 9 * i, {2: 8300, 5: -14900}.get(i, int(900 + r.gauss(0, 700)))])
        relays.append([DIRECT[0]["k"][:2], [[7, 40, 3.0, 4000]], 5.0, now - 90, []])   # same relay, shorter ID
        return {"now": now, "max": 300, "nodes": NODES, "relays": relays,
                "edges": [[a, b, split(c), now - 60] for (a, b), c in list(self.edges.items())[:192]]}

    def history(self):
        now = int(time.time())
        r = random.Random(3)

        def load(t):
            h = time.localtime(t).tm_hour
            return 0.35 + 0.65 * max(0, math.sin((h - 5) / 18 * math.pi)) if 5 <= h <= 23 else 0.3
        slots, hours = [], []
        for k in range(287, -1, -1):
            t = (now // 300 - k) * 300
            rx = int(30 * load(t) * r.uniform(0.7, 1.3))
            slots.append([t, rx // 4, rx // 5, int(rx * .9), rx * 60, int(-112 + r.gauss(0, 1.5) + 4 * load(t)),
                          int(3900 + 250 * load(t + 9000)), 140 + r.randint(-6, 6),
                          [[sf, n, n * 90 * 2 ** (sf - 7), round(r.gauss(s, .8), 1)] for (sf, n), s in zip(split(rx), (2.1, -1.4, -5.2))]])
            if SPLIT == "" or SPLIT == "late" and k < 288 * .8:
                own = rx * 60
                slots[-1].append([[sf, n, int(own * w)] for (sf, n), w in zip(split(rx // 4), (.5, .27, .23))])
        for k in range(167, -1, -1):
            t = (now // 3600 - k) * 3600
            rep = int(90 * load(t) * r.uniform(0.7, 1.1))
            hours.append([t, split(int((290 if k > 24 else 480) * load(t) * r.uniform(0.7, 1.1))), rep, int(rep * .55), int(rep * .3)])
            if SPLIT == "" or SPLIT == "late" and k < 24:
                hours[-1].append([[sf, n, int(n * .55), int(n * .3)] for sf, n in split(rep)])
        week = [[(t // 3600 + 72) % 168, 3, [[x[0], x[1] * 3] for x in rows]] for t, rows, *_ in hours]
        out = {"now": now, "step": 300, "slots": slots, "hours": hours, "week": week}
        if not os.environ.get("MOCK_OLD_FIRMWARE"):  # [time, [[sf, too weak, disturbed, broken off, rejected] ...]]
            def fail(rows):
                return [[sf, int(n * r.uniform(.08, .16)), int(n * r.uniform(.05, .3)), int(n * .2) if sf == 7 else 0, int(n * .08) if sf == 8 else 0] for sf, n in rows]
            out["fail"] = [[s[0], fail([x[:2] for x in s[8]])] for s in slots[-200:]]
            out["fail_hours"] = [[h[0], fail(h[1])] for h in hours[-60:]]
            out["unread"] = [[s[0], int(sum(x[1] for x in s[8]) * r.uniform(.1, .3))] for s in slots[-120:]]   # counted later than "fail"
            out["unread_hours"] = [[h[0], int(sum(x[1] for x in h[1]) * .2)] for h in hours[-30:]]
            t = slots[-1][0]
            out["batt_runs"] = [[t - 200000, t - 167000, 4168, 2940, 2], [t - 90000, t - 80000, 4010, 3650, 1], [t - 7500, t, 4160, 3810, 0]]
        return out


SELF = "ee0142"
SIM = Sim()


SETUP = {"password": 1, "guest": -1, "owner": 0, "direct_txdelay": 0.3, "int_thresh": 0, "agc": 0,
         "hash_mode": 0, "multi_acks": 1, "powersaving": 0, "watchdog": 5, "alerts": 0,
         # the owner keeps loop.detect as it is, and took "multi.acks 1" back once (src/helpers/ImproveKeep.h)
         "keep": [["loop", 1, int(time.time()) - 86400, "", 0, 0], ["ack", 2, int(time.time()) - 7200, "1", 6, 999]]}


class Spectrum:
    """/api/spectrum, see src/helpers/Spectrum.h"""
    def __init__(self):
        self.band, self.rows, self.seq, self.last, self.busy = 0, [], 0, 0, 0

    def plan(self):
        home, bw = 869618000, 62500
        if not self.band:
            return home, bw, home - 8 * bw, bw // 2, 33
        return home, bw, home - (home - 863000000) // bw * bw, bw, 112

    def row(self, t):
        home, bw, f0, step, n = self.plan()
        v = []
        noise = -119
        if self.busy <= 0 and random.random() < .12:
            self.busy, self.level = random.randint(1, 3), random.randint(-112, -72)
        self.busy -= 1
        for i in range(n):
            f = f0 + i * step
            x = noise + random.gauss(0, 1.2)
            if abs(f - 869525000) < 130000 and t % 7 < 1.6:       # a wide neighbour
                x = -84 + random.gauss(0, 2)
            if abs(f - 869880000) < 20000:                        # a constant carrier
                x = -101 + random.gauss(0, 1)
            if abs(f - 868100000) < 70000 and random.random() < .15:
                x = -92 + random.gauss(0, 4)
            if self.busy >= 0 and abs(f - home) * 2 <= bw:
                x = self.level
            v.append(max(1, min(255, int(-x))))
        hi = -self.level if self.busy >= 0 else 114
        self.seq += 1
        tx = t % 23 < .7
        return [self.seq, t, 1 if self.busy >= 0 else 2 if tx else 0, 121, hi, "".join("%02x" % x for x in v), 80 if self.busy >= 0 or tx else 0]

    def reply(self, query):
        now, step_s = time.time(), .55
        if "band" in query and int(query["band"][0]) != self.band:
            self.band, self.rows = int(query["band"][0]), []
        self.last = max(self.last, now - 6)
        while self.last + step_s < now:
            self.last += step_s
            self.rows.append(self.row(self.last))
        self.rows = self.rows[-64:]
        since = int((query.get("since") or ["0"])[0])
        since = 0 if since > self.seq else since
        home, bw, f0, step, n = self.plan()
        rows = [[r[0], int((now - r[1]) * 1000)] + r[2:] for r in self.rows if r[0] > since][-8:]
        return {"f0": f0, "step": step, "n": n, "home": home, "bw": bw, "band": self.band, "cost": 1800, "seq": self.seq, "rows": rows}


SPECTRUM = Spectrum()


def reply(query):
    part = (query.get("part") or ["live"])[0]
    if part == "setup":
        return SETUP
    since = int((query.get("since") or ["0"])[0])
    if part == "nodes":
        d = SIM.nodes()
        d["nodes"] = [n for n in d["nodes"] if n["l"] >= since]
        d["relays"] = [x for x in d["relays"] if x[3] >= since]
        d["edges"] = [x for x in d["edges"] if x[3] >= since]
        return d
    if part == "history":
        d = SIM.history()
        d["slots"] = [x for x in d["slots"] if x[0] + 300 > since]
        d["hours"] = [x for x in d["hours"] if x[0] + 3600 > since]
        if "fail" in d:
            d["fail"] = [x for x in d["fail"] if x[0] + 300 > since]
            d["fail_hours"] = [x for x in d["fail_hours"] if x[0] + 3600 > since]
        if "unread" in d:
            d["unread"] = [x for x in d["unread"] if x[0] + 300 > since]
            d["unread_hours"] = [x for x in d["unread_hours"] if x[0] + 3600 > since]
        if since:
            d["week"] = [x for x in d["week"] if x[0] == (d["now"] // 3600 + 72) % 168]
        return d
    if part == "flows":
        SIM.run()
        return {"flows": SIM.flows[-64:][::-1]}
    return SIM.live(since)


class Home:
    """/api/home and its CLI commands, see src/helpers/HomeSettings.h"""
    CHOICES = {"led": ["off", "tx", "rx", "activity", "heartbeat", "problem"], "led.flash": ["normal", "short"], "display.mode": ["auto", "on", "off"]}

    def __init__(self):
        self.key = ""
        self.set_ = {"led": "off", "led.flash": "normal", "display.mode": "auto", "display.brightness": 100}

    def put(self, name, value):
        if name in self.CHOICES and value in self.CHOICES[name]:
            self.set_[name] = value
        elif name == "display.brightness" and value.isdigit() and 1 <= int(value) <= 100:
            self.set_[name] = int(value)
        else:
            return False
        return True

    def cli(self, cmd):
        """The reply, or None: not one of these commands."""
        verb, _, rest = cmd.partition(" ")
        name, _, value = rest.partition(" ")
        if verb == "get" and name in self.set_:
            return "> %s" % self.set_[name]
        if cmd == "get ha.key":
            return "> on, not used since the restart" if self.key else "> off"
        if verb != "set" or not (name in self.set_ or name == "ha.key"):
            return None
        if name == "ha.key":
            if value not in ("new", "off"):
                return "Error: ha.key must be new or off"
            self.key = "".join(random.choice("abcdefghijkmnpqrstuvwxyz23456789") for _ in range(20)) if value == "new" else ""
            return "OK - key: " + self.key if self.key else "OK - access off"
        return "OK" if self.put(name, value) else "Error: %s has another range" % name

    def request(self, method, headers, query, stats):
        """(status, answer)"""
        def arg(k):
            return (query.get(k) or [""])[0]
        if not self.key:
            return 403, {"error": "off"}
        if headers.get("Authorization") != "Bearer " + self.key:
            return 401, {"error": "key"}
        if method == "POST":
            ok = arg("set") == "identify" or self.put(arg("set"), arg("value"))
            return (200, {"ok": True}) if ok else (400, {"error": "value"})
        if arg("part") in ("live", "nodes", "history", "flows"):
            return 200, reply(query)
        if arg("part") not in ("", "state"):
            return 404, {"error": "part"}
        return 200, {"age_ms": 1200, "lat": HOME[0], "lon": HOME[1], "settings": dict(self.set_, has_led=True), "api": 2, "id": "ee0142aabbccddee", "name": "Mock Repeater",
                     "fw": "v1.19.0-mock", "board": "Wio-LR2021 Dev Kit", "reset": "Power on", "freq": 869.618, "bw": 62.5, "sf": 7, "cr": 5,
                     "extra_sf": [8, 9], "tx_power": 22, "repeat": 1, "cad": 1, "errors": 2, "direct_dups": 31, "flood_dups": 940, "neighbours": 6, "watchdog": 2, "rejected": 12, **({} if os.environ.get("MOCK_OLD_FIRMWARE") else {"radio_temp": 31.4, "gain_reduced": 2.83}),
                     "cpu_temp": 47.5, "checks": [[7, 200, 30, 1, 2], [8, 90, 3, 0, 0]],
                     # battery 4.02 V, outside 21.5 °C and 48 %, a voltage on channel 2, chip 47.5 °C
                     "lpp": "01740192" + "016700d7" + "016860" + "027404e2" + "016701db", "stats": stats}


HOME_API = Home()
