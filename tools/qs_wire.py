"""qs_wire.py — Python mirror of the UDP wire formats in common/quakestop.h.

Keep in step with the C header: if a struct changes there, change it here and
bump PROTO_VERSION in both places.
"""
import struct
import time

PROTO_VERSION = 1

PORT_ALERT = 47001
PORT_SHAKE = 47002
PORT_TELEM = 47010
PORT_FLEET = 47011     # aid -> other cars: peer warning (struct qs_alert)

ALERT_MAGIC = 0x31415351   # 'Q','S','A','1'
SHAKE_MAGIC = 0x31485351   # 'Q','S','H','1'

SRC_OFFICIAL = 1
SRC_ROADSIDE = 2
SRC_OWN_IMU = 3

SHAKE_SAMPLES = 20

# struct qs_alert (80 bytes, packed, little-endian)
ALERT = struct.Struct('<IHBBIIQQddfffI16s')
# struct qs_shake (100 bytes)
SHAKE = struct.Struct('<IHHIQ%df' % SHAKE_SAMPLES)

assert ALERT.size == 80, ALERT.size
assert SHAKE.size == 20 + 4 * SHAKE_SAMPLES, SHAKE.size


def now_ms(offset_ms=0):
    """Current time in ms on the QNX clock (host clock + offset)."""
    return int(time.time() * 1000) + int(offset_ms)


def pack_alert(*, source_id=SRC_OFFICIAL, seq, event_id, issued_ms, origin_ms,
               epi_lat=35.0, epi_lon=139.0, depth_km=10.0, magnitude=7.0,
               pred_intensity=5.5, s_arrival_ms=15000, cancel=False,
               mac=b'', magic=ALERT_MAGIC):
    return ALERT.pack(magic, source_id, 1 if cancel else 0, 0, seq, event_id,
                      issued_ms, origin_ms, epi_lat, epi_lon, depth_km,
                      magnitude, pred_intensity, s_arrival_ms,
                      mac.ljust(16, b'\0')[:16])


def pack_shake(*, source=SRC_OWN_IMU, rate_hz=100, seq, t0_ms, samples):
    s = list(samples)[:SHAKE_SAMPLES]
    s += [0.0] * (SHAKE_SAMPLES - len(s))
    return SHAKE.pack(SHAKE_MAGIC, source, rate_hz, seq, t0_ms, *s)
