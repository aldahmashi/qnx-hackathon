#!/usr/bin/env python3
"""fetch_openeew.py — download real earthquake records from the public OpenEEW
dataset (AWS, CC BY-SA 4.0, (c) Grillo / OpenEEW) for TESTING the QuakeStop AI.

The model is never trained on these records; they only measure how well a
model trained on synthetic data recognises real earthquakes.

For each event below, every Mexican OpenEEW sensor is checked for the minutes
around the origin time; sensors whose shaking rises well above their own
background noise are saved as CSV (t_s, x, y, z in gal) in
tools/ai/data/openeew/<event>_<device>.csv  (git-ignored).

    python3 -I tools/ai/fetch_openeew.py [--max-devices N]
"""
import argparse
import json
import math
import os
import sys
import urllib.request
import xml.etree.ElementTree as ET
from datetime import datetime, timezone

BUCKET = 'https://grillo-openeew.s3.amazonaws.com'
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'openeew')

EVENTS = [  # name, origin time UTC, magnitude
    ('chiapas2017',   '2017-09-08T04:49:19', 8.2),
    ('puebla2017',    '2017-09-19T18:14:38', 7.1),
    ('pinotepa2018',  '2018-02-16T23:39:39', 7.2),
    ('oaxaca2020',    '2020-06-23T15:29:04', 7.4),
    ('acapulco2021',  '2021-09-08T01:47:47', 7.0),
    ('michoacan2022', '2022-09-19T18:05:06', 7.6),
]
NS = '{http://s3.amazonaws.com/doc/2006-03-01/}'


def get(url, timeout=60):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return r.read()


def list_prefixes(prefix):
    out, token = [], None
    while True:
        url = f'{BUCKET}/?list-type=2&delimiter=/&prefix={prefix}'
        if token:
            url += '&continuation-token=' + urllib.request.quote(token)
        root = ET.fromstring(get(url))
        out += [p.find(NS + 'Prefix').text for p in root.findall(NS + 'CommonPrefixes')]
        t = root.find(NS + 'NextContinuationToken')
        if t is None:
            return out
        token = t.text


def fetch_rows(device, t0, t1):
    """All jsonl rows of a device between t0 and t1 (unix s)."""
    rows = []
    t = t0 - (t0 % 300)
    while t < t1:
        d = datetime.fromtimestamp(t, timezone.utc)
        key = (f'records/country_code=mx/device_id={device}/year={d.year}/month={d.month:02d}/'
               f'day={d.day:02d}/hour={d.hour:02d}/{d.minute:02d}.jsonl')
        try:
            for line in get(f'{BUCKET}/{key}').decode().splitlines():
                rows.append(json.loads(line))
        except Exception:
            pass
        t += 300
    return rows


def to_samples(rows):
    """Expand rows (32 samples each, timestamp of the last sample) to (t, x, y, z)."""
    out = []
    for r in rows:
        sr = float(r.get('sr', 31.25))
        n = len(r['x'])
        tl = float(r.get('device_t') or r.get('cloud_t'))
        for i in range(n):
            out.append((tl - (n - 1 - i) / sr, r['x'][i], r['y'][i], r['z'][i]))
    out.sort()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--max-devices', type=int, default=200)
    ap.add_argument('--snr', type=float, default=8.0, help='peak / noise ratio to keep a record')
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    devices = [p.rstrip('/').split('=')[-1] for p in list_prefixes('records/country_code=mx/')][:a.max_devices]
    print(f'{len(devices)} Mexican OpenEEW devices', flush=True)
    kept = 0
    for name, origin, mag in EVENTS:
        t_or = datetime.fromisoformat(origin).replace(tzinfo=timezone.utc).timestamp()
        print(f'== {name} M{mag} {origin} UTC', flush=True)
        for dev in devices:
            path = os.path.join(OUT, f'{name}_{dev}.csv')
            if os.path.exists(path):
                kept += 1
                continue
            rows = fetch_rows(dev, t_or - 120, t_or + 300)
            if not rows:
                continue
            s = to_samples(rows)
            pre = [p for p in s if p[0] < t_or]
            post = [p for p in s if p[0] >= t_or]
            if len(pre) < 200 or len(post) < 200:
                continue
            mx = sum(p[1] for p in pre) / len(pre)
            my = sum(p[2] for p in pre) / len(pre)
            noise = math.sqrt(sum((p[1] - mx) ** 2 + (p[2] - my) ** 2 for p in pre) / len(pre))
            peak = max(math.hypot(p[1] - mx, p[2] - my) for p in post)
            if noise <= 0 or peak / noise < a.snr:
                continue
            with open(path, 'w') as f:
                f.write(f'# OpenEEW (CC BY-SA 4.0), event {name} M{mag} {origin} UTC, device {dev}, '
                        f'peak {peak:.1f} gal, noise {noise:.2f} gal\n# t_s,x_gal,y_gal,z_gal\n')
                for p in s:
                    f.write(f'{p[0] - t_or:.3f},{p[1]},{p[2]},{p[3]}\n')
            kept += 1
            print(f'  device {dev}: peak {peak:6.1f} gal ({peak / 981:.3f} g), SNR {peak / noise:5.0f}  saved',
                  flush=True)
    print(f'done: {kept} records in {OUT}')


if __name__ == '__main__':
    sys.exit(main())
