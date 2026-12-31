#!/usr/bin/env python3
"""
Fake HDHomeRun device, for testing the hdhomerun vtuner backend without hardware.

Speaks the parts of the SiliconDust protocol that a client needs: UDP discovery
and the TCP control channel on port 65001, plus the UDP transport stream that a
tuner sends to its target. The client side is the real libhdhomerun, so the
framing has to match it byte for byte.

The packet types, tags and the device id checksum below follow Silicon Dust's
libhdhomerun (hdhomerun_pkt.h and hdhomerun_discover.c), LGPL-2.1-or-later --
the client this has to satisfy is that library itself.

Run it on a machine in the same subnet as the receiver -- broadcast discovery
does not survive NAT, so a WSL2 instance is not a useful place for it.

  ./hdhomerun_dummy.py --ts transponder.ts --tuners 2

Without --ts it serves a synthetic stream with PAT/PMT/SDT and no video.
"""

import argparse
import binascii
import errno
import logging
import os
import re
import socket
import struct
import sys
import threading
import time

DISCOVER_PORT = 65001
CONTROL_PORT = 65001
# where a current device serves the stream over http
HTTP_STREAM_PORT = 5004
# set by --refuse-native-tune, to play a device that only serves http
REFUSE_NATIVE_TUNE = False

TYPE_DISCOVER_REQ = 0x0002
TYPE_DISCOVER_RPY = 0x0003
TYPE_GETSET_REQ = 0x0004
TYPE_GETSET_RPY = 0x0005

TAG_DEVICE_TYPE = 0x01
TAG_DEVICE_ID = 0x02
TAG_GETSET_NAME = 0x03
TAG_GETSET_VALUE = 0x04
TAG_ERROR_MESSAGE = 0x05
TAG_TUNER_COUNT = 0x10
TAG_GETSET_LOCKKEY = 0x15
TAG_BASE_URL = 0x2A
TAG_DEVICE_AUTH_STR = 0x2B

DEVICE_TYPE_TUNER = 0x00000001
DEVICE_TYPE_WILDCARD = 0xFFFFFFFF
DEVICE_ID_WILDCARD = 0xFFFFFFFF

TS_PACKET_SIZE = 188
PACKETS_PER_DATAGRAM = 7
# a recording is looped, so there is no point in holding all of a multi GB file
MAX_LOAD_BYTES = 256 * 1024 * 1024

log = logging.getLogger("hdhr")


# ---------------------------------------------------------------- packet layer

def encode_tlv(tag, value):
    length = len(value)
    if length <= 127:
        header = struct.pack(">BB", tag, length)
    else:
        header = struct.pack(">BBB", tag, (length & 0x7F) | 0x80, length >> 7)
    return header + value


def decode_tlvs(payload):
    """Yield (tag, value). Truncated input is treated as end of packet."""
    pos = 0
    end = len(payload)
    while pos < end:
        tag = payload[pos]
        pos += 1
        if pos >= end:
            return
        length = payload[pos]
        pos += 1
        if length & 0x80:
            if pos >= end:
                return
            length = (length & 0x7F) | (payload[pos] << 7)
            pos += 1
        if pos + length > end:
            return
        yield tag, payload[pos:pos + length]
        pos += length


def seal(frame_type, payload):
    frame = struct.pack(">HH", frame_type, len(payload)) + payload
    return frame + struct.pack("<I", binascii.crc32(frame) & 0xFFFFFFFF)


def unseal(data):
    """Return (type, payload) or None if the frame is short or corrupt."""
    if len(data) < 8:
        return None
    frame_type, length = struct.unpack(">HH", data[:4])
    if len(data) < 4 + length + 4:
        return None
    frame = data[:4 + length]
    (crc,) = struct.unpack("<I", data[4 + length:8 + length])
    if crc != binascii.crc32(frame) & 0xFFFFFFFF:
        log.warning("crc mismatch, dropping frame")
        return None
    return frame_type, frame[4:], 8 + length


def cstr(text):
    return text.encode("utf-8") + b"\0"


# Device ids carry a checksum; libhdhomerun rejects an id that fails it.
# Table and folding from hdhomerun_discover_validate_device_id() in Silicon
# Dust's libhdhomerun (hdhomerun_discover.c), LGPL-2.1-or-later.
DEVICE_ID_LOOKUP = [0xA, 0x5, 0xF, 0x6, 0x7, 0xC, 0x1, 0xB,
                    0x9, 0x2, 0x8, 0xD, 0x4, 0x3, 0xE, 0x0]


def device_id_checksum(device_id):
    checksum = 0
    for shift in (28, 20, 12, 4):
        checksum ^= DEVICE_ID_LOOKUP[(device_id >> shift) & 0x0F]
    for shift in (24, 16, 8, 0):
        checksum ^= (device_id >> shift) & 0x0F
    return checksum


def valid_device_id(device_id):
    return device_id_checksum(device_id) == 0


def repair_device_id(device_id):
    """Rewrite the last nibble so the id passes the checksum."""
    base = device_id & ~0x0F
    return base | device_id_checksum(base)


# ------------------------------------------------------------ transport stream

def mpeg_crc32(data):
    """CRC-32/MPEG-2, as PSI/SI sections use it. Not zlib's reflected variant."""
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte << 24
        for _ in range(8):
            if crc & 0x80000000:
                crc = (crc << 1) ^ 0x04C11DB7
            else:
                crc <<= 1
            crc &= 0xFFFFFFFF
    return crc


def ts_section(pid, table_id, table_id_ext, body, continuity, version=0):
    """Wrap a PSI section body into transport packets."""
    data = struct.pack(">HBBB", table_id_ext, 0xC1 | (version << 1), 0, 0) + body
    sec = struct.pack(">BH", table_id, 0xB000 | (len(data) + 4)) + data
    sec += struct.pack(">I", mpeg_crc32(sec))
    sec = b"\0" + sec  # pointer field

    packets = b""
    first = True
    while sec:
        chunk = sec[:184]
        sec = sec[184:]
        counter = continuity.get(pid, 0)
        continuity[pid] = counter + 1
        header = struct.pack(">BHB", 0x47,
                             (0x4000 if first else 0x0000) | pid,
                             0x10 | (counter & 0x0F))
        packets += header + chunk + b"\xff" * (184 - len(chunk))
        first = False
    return packets


def build_sdt(ts_id, services, provider, continuity, network_id=0x2114):
    """An SDT for [(service_id, name), ...]; recordings carry none."""
    provider = provider.encode("utf-8")[:200]
    body = struct.pack(">H", network_id) + b"\xff"

    for service_id, name in services:
        name = name.encode("utf-8")[:200]
        descriptor = (struct.pack(">BBB", 0x48,
                                  len(name) + len(provider) + 3, 0x01)
                      + struct.pack(">B", len(provider)) + provider
                      + struct.pack(">B", len(name)) + name)
        body += (struct.pack(">HBH", service_id, 0x00,
                             0x8000 | len(descriptor))
                 + descriptor)

    return ts_section(0x0011, 0x42, ts_id, body, continuity)


def read_pat(buffer):
    """Return (transport_stream_id, [(service_id, pmt_pid), ...]) or None."""
    for index in range(0, min(len(buffer), 8 << 20) - TS_PACKET_SIZE, TS_PACKET_SIZE):
        packet = buffer[index:index + TS_PACKET_SIZE]
        if packet[0] != 0x47:
            continue
        if (((packet[1] & 0x1F) << 8) | packet[2]) != 0x0000:
            continue
        if not packet[1] & 0x40:
            continue

        start = 4 + 1 + packet[4]  # header + pointer field
        if start + 12 > len(packet) or packet[start] != 0x00:
            continue

        section_length = ((packet[start + 1] & 0x0F) << 8) | packet[start + 2]
        ts_id = (packet[start + 3] << 8) | packet[start + 4]

        # skip the fixed part, then walk program_number/pid pairs
        programs = []
        pos = start + 8
        end = start + 3 + section_length - 4
        while pos + 4 <= min(end, len(packet)):
            program = (packet[pos] << 8) | packet[pos + 1]
            pid = ((packet[pos + 2] & 0x1F) << 8) | packet[pos + 3]
            if program != 0:  # 0 is the NIT, not a service
                programs.append((program, pid))
            pos += 4

        if programs:
            return ts_id, programs

    return None


def present_pids(buffer):
    """Which pids actually carry packets in this stream."""
    seen = set()
    for index in range(0, len(buffer) - TS_PACKET_SIZE, TS_PACKET_SIZE):
        if buffer[index] != 0x47:
            continue
        seen.add(((buffer[index + 1] & 0x1F) << 8) | buffer[index + 2])
    return seen


def find_programs(buffer):
    """(service_id, pid) of every PMT in the stream, ignoring the PAT."""
    found = {}
    for index in range(0, len(buffer) - TS_PACKET_SIZE, TS_PACKET_SIZE):
        if buffer[index] != 0x47 or not buffer[index + 1] & 0x40:
            continue

        pid = ((buffer[index + 1] & 0x1F) << 8) | buffer[index + 2]
        if pid in (0x0000, 0x1FFF) or pid in found:
            continue

        start = index + 4 + 1 + buffer[index + 4]  # header + pointer field
        if start + 8 > index + TS_PACKET_SIZE:
            continue
        if buffer[start] != 0x02:  # table_id of a PMT
            continue

        service_id = (buffer[start + 3] << 8) | buffer[start + 4]
        if service_id:
            found[pid] = service_id

    return [(service_id, pid) for pid, service_id in sorted(found.items())]


def build_pat(ts_id, programs, continuity):
    body = b""
    for service_id, pmt_pid in programs:
        body += struct.pack(">HH", service_id, 0xE000 | pmt_pid)
    return ts_section(0x0000, 0x00, ts_id, body, continuity)


def synthetic_ts():
    """A looping mux with PAT, PMT and SDT and no video."""
    service_id = 0x0001
    pmt_pid = 0x0100
    video_pid = 0x0200
    audio_pid = 0x0201
    ts_id = 0x0001
    network_id = 0x2114
    continuity = {}

    pat_body = struct.pack(">HH", service_id, 0xE000 | pmt_pid)
    pat = ts_section(0x0000, 0x00, ts_id, pat_body, continuity)

    # without an elementary stream enigma2 files the service under DATA
    pmt_body = (struct.pack(">HH", 0xE000 | video_pid, 0xF000)
                + struct.pack(">BHH", 0x02, 0xE000 | video_pid, 0xF000)
                + struct.pack(">BHH", 0x03, 0xE000 | audio_pid, 0xF000))
    pmt = ts_section(pmt_pid, 0x02, service_id, pmt_body, continuity)

    sdt = build_sdt(ts_id, [(service_id, "HDHomeRun Dummy")], "dummy",
                    continuity, network_id)

    def es_packet(pid):
        counter = continuity.get(pid, 0)
        continuity[pid] = counter + 1
        return (struct.pack(">BHB", 0x47, pid, 0x10 | (counter & 0x0F))
                + b"\xff" * 184)

    # filler payload on the declared pids
    body = b""
    for _ in range(100):
        body += es_packet(video_pid) + es_packet(audio_pid)

    # pad to a sane mux rate so the pacer has something to chew on
    null = struct.pack(">BHB", 0x47, 0x1FFF, 0x10) + b"\xff" * 184
    return pat + pmt + sdt + body + null * 100


class TsSource:
    """Reads a TS file (or the synthetic stream) and hands out timed chunks."""

    def __init__(self, path, bitrate, service_name=None, max_bytes=MAX_LOAD_BYTES):
        self.path = path
        self.bitrate = bitrate
        self.buffer = None
        self.si_packets = b""
        self.pat_packets = b""
        self.si_continuity = {}
        if path:
            # the stream loops, and a recording can be several GB
            with open(path, "rb") as fh:
                self.buffer = fh.read(max_bytes)
            if len(self.buffer) < TS_PACKET_SIZE:
                raise ValueError("%s is too short to be a transport stream" % path)
            if len(self.buffer) == max_bytes:
                log.info("using the first %d MiB of the file", max_bytes // 1048576)
            offset = self.buffer.find(b"\x47")
            if offset > 0:
                self.buffer = self.buffer[offset:]
            log.info("loaded %s (%.1f MiB)", path, len(self.buffer) / 1048576.0)
            self.prepare_si(service_name or os.path.splitext(
                os.path.basename(path))[0])
        else:
            self.buffer = synthetic_ts()
            log.info("no --ts given, serving the synthetic stream")

        packets = len(self.buffer) // TS_PACKET_SIZE
        self.buffer = self.buffer[:packets * TS_PACKET_SIZE]
        if not self.bitrate:
            self.bitrate = self.measure_bitrate()
        log.info("%d packets, pacing at %.2f Mbit/s", packets, self.bitrate / 1e6)

    def prepare_si(self, service_name):
        """Announce only the programs the file really carries, and name them.

        A recording keeps the whole transponder's PAT but holds the pids of one
        service, which costs the receiver a section filter per missing program.
        """
        found = read_pat(self.buffer)
        if not found:
            log.warning("no PAT found, a scan will not see a service")
            return

        ts_id, programs = found
        available = present_pids(self.buffer)
        live = [(sid, pid) for sid, pid in programs if pid in available]

        if not live:
            # the PAT does not describe this stream -- find the PMTs directly
            live = find_programs(self.buffer)
            if not live:
                log.warning("none of the %d announced programs carry a PMT, "
                            "and no PMT was found either", len(programs))
                return

            log.info("the PAT does not match this stream, found %d program(s) "
                     "by looking for PMTs", len(live))

        if len(live) != len(programs):
            log.info("PAT announces %d programs, %d are in the file -- "
                     "rewriting it", len(programs), len(live))

        # one service keeps the given name, several get numbered after it
        if len(live) == 1:
            services = [(live[0][0], service_name)]
        else:
            services = [(sid, "%s %d" % (service_name, n))
                        for n, (sid, _pid) in enumerate(live, 1)]

        self.pat_packets = build_pat(ts_id, live, self.si_continuity)
        self.si_packets = build_sdt(ts_id, services, "dummy",
                                    self.si_continuity)
        for service_id, name in services:
            log.info("service 0x%04x on tsid 0x%04x, announced as %r",
                     service_id, ts_id, name)

    def measure_bitrate(self):
        """Derive the mux rate from the first two PCRs we can find."""
        first = None
        for index in range(0, len(self.buffer), TS_PACKET_SIZE):
            packet = self.buffer[index:index + TS_PACKET_SIZE]
            pcr = read_pcr(packet)
            if pcr is None:
                continue
            if first is None:
                first = (pcr, index)
                continue
            pcr_delta = pcr - first[0]
            if pcr_delta <= 0:
                first = (pcr, index)
                continue
            byte_delta = index - first[1]
            return byte_delta * 8 * 27000000.0 / pcr_delta
        log.warning("no usable PCR pair found, falling back to 20 Mbit/s")
        return 20000000.0


def read_pcr(packet):
    """PCR in 27 MHz units, or None."""
    if len(packet) < TS_PACKET_SIZE or packet[0] != 0x47:
        return None
    if not packet[3] & 0x20:  # adaptation field present?
        return None
    af_len = packet[4]
    if af_len < 7:
        return None
    if not packet[5] & 0x10:  # PCR flag
        return None
    base = (packet[6] << 25 | packet[7] << 17 | packet[8] << 9
            | packet[9] << 1 | packet[10] >> 7)
    ext = (packet[10] & 0x01) << 8 | packet[11]
    return base * 300 + ext


def packet_pid(packet):
    return ((packet[1] & 0x1F) << 8) | packet[2]


# ------------------------------------------------------------------- the tuner

# what an HDHR5 DVB-T names in /sys/features, and the only prefixes it takes
# measured on an HDHR5-4DT: lock after about a second, full rate after three
LOCK_SECONDS = 1.0

AUTO_MODULATIONS = ("auto", "auto8t", "auto7t", "auto6t",
                    "auto8c", "auto7c", "auto6c")
MODULATIONS = tuple("t%ddvbt2" % n for n in range(8, 0, -1))
MODULATIONS += tuple("t%ddvbt" % n for n in range(8, 0, -1))
MODULATIONS += tuple("a%dqam%d-*" % (b, q) for b in (8, 7, 6)
                     for q in (256, 128, 64))


def channel_is_valid(channel):
    """A device answers ERROR: invalid channel to anything else."""
    if channel == "none":
        return True

    prefix = channel.rsplit(":", 1)[0] if ":" in channel else channel
    if prefix in AUTO_MODULATIONS:
        return True

    return prefix in tuple(m.rstrip("-*") for m in MODULATIONS)


def channel_frequency(channel):
    """Hz out of a channel string like "auto7t:177500000" or "auto:474000000"."""
    text = channel.rsplit(":", 1)[-1]
    try:
        value = int(text)
    except ValueError:
        return None

    # a channel number rather than a frequency
    return value if value > 1000000 else None


class Tuner:
    def __init__(self, index, default_source, frequencies=None, muxes=None):
        self.index = index
        # what to serve when no per frequency file was configured
        self.default_source = default_source
        # None: lock on anything, otherwise only on these
        self.frequencies = frequencies
        # {frequency: TsSource}, each frequency carrying its own recording
        self.muxes = muxes
        self.source = default_source
        # guards the fields below; self.locked is about the signal
        # guards the fields below against the control threads; not to be
        # confused with self.locked, which is about the signal
        self.lock = threading.Lock()
        self.locked = True

        self.channel = "none"
        self.lock_at = 0.0
        self.program = "0"
        self.target = "none"
        self.channelmap = "au-bcast"
        self.filter = "0x0000-0x1FFF"
        self.lockkey = None
        self.lockkey_owner = None
        self.lockkey_conn = None
        self.stream_thread = None
        self.stream_stop = threading.Event()

    def select_source(self, frequency):
        """What this frequency carries, or None if there is nothing there."""
        if self.muxes is not None:
            return self.muxes.get(frequency)

        if self.frequencies is not None and frequency not in self.frequencies:
            return None

        return self.default_source

    # -- pid filter

    def parse_filter(self):
        """Return a set of passed pids, or None for pass-all."""
        text = self.filter.strip()
        if not text or text in ("0x0000-0x1FFF", "0x0000-0x1fff"):
            return None
        pids = set()
        for token in text.replace(",", " ").split():
            if "-" in token:
                low, high = token.split("-", 1)
                pids.update(range(int(low, 0), int(high, 0) + 1))
            else:
                pids.add(int(token, 0))
        return pids

    # -- streaming

    def restart_stream(self):
        self.stop_stream()
        if (self.channel == "none" or self.target == "none"
                or not self.locked or self.source is None):
            return
        host, port = parse_target(self.target)
        if not host:
            log.warning("tuner%d: cannot use target %r", self.index, self.target)
            return
        self.stream_stop = threading.Event()
        self.stream_thread = threading.Thread(
            target=self.stream, args=(host, port, self.stream_stop),
            name="tuner%d-tx" % self.index, daemon=True)
        self.stream_thread.start()

    def stop_stream(self):
        if self.stream_thread:
            self.stream_stop.set()
            self.stream_thread.join(timeout=2.0)
            self.stream_thread = None

    def stream(self, host, port, stop):
        pids = self.parse_filter()
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        buffer = self.source.buffer
        total = len(buffer)
        bytes_per_second = self.source.bitrate / 8.0
        log.info("tuner%d: streaming to %s:%d (%s)", self.index, host, port,
                 "all pids" if pids is None else "%d pids" % len(pids))

        si = self.source.si_packets + self.source.pat_packets
        si_every = max(1, int(bytes_per_second / TS_PACKET_SIZE / 5))  # ~5x a second
        # our PAT replaces the one in the file
        drop_pat = bool(self.source.pat_packets)

        start = time.monotonic()
        sent_bytes = 0
        index = 0
        counted = 0
        datagram = bytearray()
        while not stop.is_set():
            # the recording carries no SDT of its own
            if si and counted % si_every == 0:
                for at in range(0, len(si), TS_PACKET_SIZE):
                    datagram += si[at:at + TS_PACKET_SIZE]
            counted += 1

            packet = buffer[index:index + TS_PACKET_SIZE]
            index += TS_PACKET_SIZE
            if index >= total:
                index = 0

            if drop_pat and packet_pid(packet) == 0x0000:
                continue

            if pids is None or packet_pid(packet) in pids:
                datagram += packet
                if len(datagram) >= PACKETS_PER_DATAGRAM * TS_PACKET_SIZE:
                    try:
                        sock.sendto(bytes(datagram), (host, port))
                    except OSError as exc:
                        if exc.errno not in (errno.ECONNREFUSED, errno.ENETUNREACH):
                            raise
                    datagram = bytearray()

            # pace against the wall clock, on the unfiltered stream position
            sent_bytes += TS_PACKET_SIZE
            due = start + sent_bytes / bytes_per_second
            drift = due - time.monotonic()
            if drift > 0.002:
                time.sleep(drift)
            elif drift < -1.0:
                # we fell behind badly (debugger, loaded host), resync
                start = time.monotonic()
                sent_bytes = 0

        sock.close()
        log.info("tuner%d: stream stopped", self.index)

    def stream_http(self, conn, stop):
        """The same stream over a http connection, where the url tuned us."""
        pids = self.parse_filter()
        buffer = self.source.buffer
        total = len(buffer)
        bytes_per_second = self.source.bitrate / 8.0
        log.info("tuner%d: streaming over http", self.index)

        si = self.source.si_packets + self.source.pat_packets
        si_every = max(1, int(bytes_per_second / TS_PACKET_SIZE / 5))
        drop_pat = bool(self.source.pat_packets)

        start = time.monotonic()
        sent_bytes = 0
        index = 0
        counted = 0
        chunk = bytearray()
        try:
            while not stop.is_set():
                if si and counted % si_every == 0:
                    for at in range(0, len(si), TS_PACKET_SIZE):
                        chunk += si[at:at + TS_PACKET_SIZE]
                counted += 1

                packet = buffer[index:index + TS_PACKET_SIZE]
                index += TS_PACKET_SIZE
                if index >= total:
                    index = 0

                if drop_pat and packet_pid(packet) == 0x0000:
                    continue

                if pids is None or packet_pid(packet) in pids:
                    chunk += packet
                    if len(chunk) >= PACKETS_PER_DATAGRAM * TS_PACKET_SIZE:
                        conn.sendall(bytes(chunk))
                        chunk = bytearray()

                sent_bytes += TS_PACKET_SIZE
                due = start + sent_bytes / bytes_per_second
                drift = due - time.monotonic()
                if drift > 0.002:
                    time.sleep(drift)
                elif drift < -1.0:
                    start = time.monotonic()
                    sent_bytes = 0
        except OSError:
            pass

        log.info("tuner%d: http stream stopped", self.index)

    # -- control variables

    def get(self, name):
        if name == "channel":
            return self.channel
        if name == "program":
            return self.program
        if name == "target":
            return self.target
        if name == "channelmap":
            return self.channelmap
        if name == "filter":
            return self.filter
        if name == "lockkey":
            return self.lockkey_owner or "none"
        if name == "status":
            return self.status()
        if name == "streaminfo":
            return "1: 1 dummy\n"
        if name == "debug":
            return "tun: dummy\n"
        return None

    def status(self):
        if self.channel == "none":
            return "ch=none lock=none ss=0 snq=0 seq=0 bps=0 pps=0"

        if time.monotonic() < self.lock_at:
            # a device reports no lock for about a second after a tune, and
            # tuning again restarts that wait
            return ("ch=%s lock=none ss=100 snq=0 seq=0 bps=0 pps=0"
                    % self.channel)

        if not self.locked:
            # tuned, but nothing on that frequency
            return ("ch=%s lock=none ss=12 snq=0 seq=0 bps=0 pps=0"
                    % self.channel)

        modulation = self.channel.split(":", 1)[0]
        bps = int(self.source.bitrate) if self.stream_thread and self.source else 0
        return ("ch=%s lock=%s ss=85 snq=78 seq=100 bps=%d pps=0"
                % (self.channel, modulation, bps))

    def set(self, name, value):
        if name == "channel":
            if REFUSE_NATIVE_TUNE and value != "none":
                return "unsupported"

            if not channel_is_valid(value):
                log.info("tuner%d: invalid channel %s", self.index, value)
                return "ERROR: invalid channel"

            self.channel = value
            self.lock_at = time.monotonic() + LOCK_SECONDS
            # a real device resets the filter to pass-all on a channel change
            self.filter = "0x0000-0x1FFF"

            # a device accepts any tune and then reports whether it locked
            frequency = channel_frequency(value)
            self.source = None if value == "none" else self.select_source(frequency)
            self.locked = self.source is not None
            if not self.locked:
                log.info("tuner%d: no lock on %s", self.index, value)
            elif self.muxes is not None:
                log.info("tuner%d: %s carries %s", self.index, value,
                         os.path.basename(self.source.path or "synthetic"))

            self.restart_stream()
            return None
        if name == "program":
            self.program = value
            return None
        if name == "target":
            self.target = value
            self.restart_stream()
            return None
        if name == "channelmap":
            self.channelmap = value
            return None
        if name == "filter":
            self.filter = value
            if self.stream_thread:
                self.restart_stream()
            return None
        return "unknown variable"


def parse_target(target):
    """udp://1.2.3.4:5000 or rtp://... or 1.2.3.4:5000 -> (host, port)"""
    text = target
    for prefix in ("udp://", "rtp://"):
        if text.startswith(prefix):
            text = text[len(prefix):]
            break
    if ":" not in text:
        return None, 0
    host, _, port = text.rpartition(":")
    try:
        return host, int(port)
    except ValueError:
        return None, 0


# ------------------------------------------------------------------ the device

class Device:
    def __init__(self, device_id, model, tuner_count, source, base_url,
                 frequencies=None, muxes=None):
        self.device_id = device_id
        self.model = model
        self.base_url = base_url
        self.tuners = [Tuner(i, source, frequencies, muxes)
                       for i in range(tuner_count)]
        self.lock = threading.Lock()

    def discover_reply(self):
        payload = b""
        payload += encode_tlv(TAG_DEVICE_TYPE, struct.pack(">I", DEVICE_TYPE_TUNER))
        payload += encode_tlv(TAG_DEVICE_ID, struct.pack(">I", self.device_id))
        payload += encode_tlv(TAG_TUNER_COUNT, struct.pack(">B", len(self.tuners)))
        payload += encode_tlv(TAG_DEVICE_AUTH_STR, cstr("DUMMYDUMMYDUMMYDUMMYDUMM"))
        payload += encode_tlv(TAG_BASE_URL, cstr(self.base_url))
        return seal(TYPE_DISCOVER_RPY, payload)

    def release_locks(self, conn_id):
        """Drop the locks of a client that is gone, as a device would."""
        for tuner in self.tuners:
            with tuner.lock:
                if tuner.lockkey_conn is not None and tuner.lockkey_conn == conn_id:
                    log.info("tuner%d: releasing lock of the closed connection",
                             tuner.index)
                    tuner.lockkey = None
                    tuner.lockkey_owner = None
                    tuner.lockkey_conn = None

    def getset(self, name, value, lockkey, conn_id=None):
        """Return (value, error). Mirrors the real device's variable tree."""
        if name.startswith("/tuner"):
            rest = name[len("/tuner"):]
            number, _, variable = rest.partition("/")
            try:
                tuner = self.tuners[int(number)]
            except (ValueError, IndexError):
                return None, "invalid tuner"

            with tuner.lock:
                if variable == "lockkey":
                    return self.handle_lockkey(tuner, value, lockkey, conn_id)

                if value is None:
                    result = tuner.get(variable)
                    if result is None:
                        return None, "unknown variable"
                    return result, None

                if tuner.lockkey is not None and lockkey != tuner.lockkey:
                    return None, "resource locked by dummy"
                error = tuner.set(variable, value)
                if error:
                    return None, error
                return value, None

        if name == "/sys/model":
            return self.model, None
        if name == "/sys/hwmodel":
            return self.model, None
        if name == "/sys/version":
            return "20201023", None
        if name == "/sys/features":
            return ("channelmap: au-bcast eu-bcast eu-cable\n"
                    "modulation: %s\n"
                    "auto-modulation: %s\n"
                    % (" ".join(MODULATIONS), " ".join(AUTO_MODULATIONS))), None
        if name == "/sys/copyright":
            return "Silicon Dust (dummy)", None
        if name == "/sys/debug":
            return "dummy\n", None
        return None, "unknown variable"

    def handle_lockkey(self, tuner, value, lockkey, conn_id=None):
        if value is None:
            return tuner.lockkey_owner or "none", None
        if value == "force":
            # what a real device offers to break someone else's lock
            tuner.lockkey = None
            tuner.lockkey_owner = None
            tuner.lockkey_conn = None
            return "none", None
        if value == "none":
            if tuner.lockkey is not None and lockkey != tuner.lockkey:
                return None, "resource locked by dummy"
            tuner.lockkey = None
            tuner.lockkey_owner = None
            tuner.lockkey_conn = None
            return "none", None
        if tuner.lockkey is not None and lockkey != tuner.lockkey:
            return None, "resource locked by dummy"
        tuner.lockkey = int(value, 0) if value.isdigit() else value
        tuner.lockkey_owner = value
        tuner.lockkey_conn = conn_id
        return value, None


# ------------------------------------------------------------------- listeners

def discovery_loop(device, bind_address, stop):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.bind((bind_address, DISCOVER_PORT))
    sock.settimeout(0.5)
    log.info("discovery listening on %s:%d", bind_address or "0.0.0.0",
             DISCOVER_PORT)

    while not stop.is_set():
        try:
            data, peer = sock.recvfrom(2048)
        except socket.timeout:
            continue
        except OSError as exc:
            log.error("discovery socket: %s", exc)
            break

        frame = unseal(data)
        if not frame:
            continue
        frame_type, payload, _ = frame
        if frame_type != TYPE_DISCOVER_REQ:
            continue

        wanted_type = DEVICE_TYPE_WILDCARD
        wanted_id = DEVICE_ID_WILDCARD
        for tag, value in decode_tlvs(payload):
            if tag == TAG_DEVICE_TYPE and len(value) == 4:
                wanted_type = struct.unpack(">I", value)[0]
            elif tag == TAG_DEVICE_ID and len(value) == 4:
                wanted_id = struct.unpack(">I", value)[0]

        if wanted_type not in (DEVICE_TYPE_WILDCARD, DEVICE_TYPE_TUNER):
            continue
        if wanted_id not in (DEVICE_ID_WILDCARD, device.device_id):
            continue

        log.info("discovery request from %s:%d", peer[0], peer[1])
        sock.sendto(device.discover_reply(), peer)

    sock.close()


def control_connection(device, conn, peer):
    log.info("control connection from %s:%d", peer[0], peer[1])
    conn.settimeout(60.0)
    pending = b""
    try:
        while True:
            try:
                data = conn.recv(4096)
            except socket.timeout:
                break
            if not data:
                break
            pending += data

            while True:
                frame = unseal(pending)
                if not frame:
                    break
                frame_type, payload, consumed = frame
                pending = pending[consumed:]
                if frame_type != TYPE_GETSET_REQ:
                    continue

                name = value = lockkey = None
                for tag, raw in decode_tlvs(payload):
                    if tag == TAG_GETSET_NAME:
                        name = raw.rstrip(b"\0").decode("utf-8", "replace")
                    elif tag == TAG_GETSET_VALUE:
                        value = raw.rstrip(b"\0").decode("utf-8", "replace")
                    elif tag == TAG_GETSET_LOCKKEY and len(raw) == 4:
                        lockkey = struct.unpack(">I", raw)[0]

                if name is None:
                    continue

                result, error = device.getset(name, value, lockkey, id(conn))
                log.info("%s %s%s -> %s", "set" if value is not None else "get",
                         name, "=" + value if value is not None else "",
                         error or (result if len(result or "") < 60
                                   else result[:57] + "..."))

                reply = encode_tlv(TAG_GETSET_NAME, cstr(name))
                if error:
                    reply += encode_tlv(TAG_ERROR_MESSAGE, cstr(error))
                else:
                    reply += encode_tlv(TAG_GETSET_VALUE, cstr(result or ""))
                conn.sendall(seal(TYPE_GETSET_RPY, reply))
    except OSError as exc:
        log.info("control connection %s:%d: %s", peer[0], peer[1], exc)
    finally:
        device.release_locks(id(conn))
        conn.close()
        log.info("control connection from %s:%d closed", peer[0], peer[1])


def control_loop(device, bind_address, stop):
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_address, CONTROL_PORT))
    sock.listen(8)
    sock.settimeout(0.5)
    log.info("control listening on %s:%d", bind_address or "0.0.0.0",
             CONTROL_PORT)

    while not stop.is_set():
        try:
            conn, peer = sock.accept()
        except socket.timeout:
            continue
        except OSError as exc:
            log.error("control socket: %s", exc)
            break
        threading.Thread(target=control_connection, args=(device, conn, peer),
                         daemon=True).start()

    sock.close()


# ------------------------------------------------------------------------ main

def http_connection(device, conn, peer, stop):
    """GET /auto/chHZ or /tunerN/chHZ, the way a current device serves it."""
    try:
        request = b""
        while b"\r\n\r\n" not in request and len(request) < 4096:
            data = conn.recv(1024)
            if not data:
                return
            request += data

        line = request.split(b"\r\n", 1)[0].decode("utf-8", "replace")
        log.info("http request from %s: %s", peer[0], line)
        parts = line.split()
        if len(parts) < 2 or parts[0] != "GET":
            conn.sendall(b"HTTP/1.1 400 Bad Request\r\n\r\n")
            return

        path = parts[1]
        match = re.match(r"^/(auto|tuner(\d+))/ch(\d+)$", path)
        if not match:
            conn.sendall(b"HTTP/1.1 404 Not Found\r\n\r\n")
            return

        frequency = int(match.group(3))
        wanted = int(match.group(2)) if match.group(2) else None

        tuner = None
        if wanted is not None:
            if wanted < len(device.tuners):
                tuner = device.tuners[wanted]
        else:
            tuner = device.tuners[0]

        if tuner is None:
            conn.sendall(b"HTTP/1.1 404 Not Found\r\n\r\n")
            return

        source = tuner.select_source(frequency)
        if source is None:
            # a device answers, then delivers nothing from a dead frequency
            log.info("http: nothing on %.3f MHz", frequency / 1e6)
            conn.sendall(b"HTTP/1.1 503 Service Unavailable\r\n\r\n")
            return

        tuner.source = source
        conn.sendall(b"HTTP/1.1 200 OK\r\n"
                     b"Content-Type: video/mp2t\r\n"
                     b"Connection: close\r\n\r\n")
        tuner.stream_http(conn, stop)
    except OSError as exc:
        log.info("http connection from %s ended: %s", peer[0], exc)
    finally:
        try:
            conn.close()
        except OSError:
            pass


def http_loop(device, bind_address, stop):
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_address or "", HTTP_STREAM_PORT))
    sock.listen(8)
    sock.settimeout(0.5)
    log.info("http stream server on port %d", HTTP_STREAM_PORT)

    while not stop.is_set():
        try:
            conn, peer = sock.accept()
        except socket.timeout:
            continue
        except OSError:
            break

        threading.Thread(target=http_connection,
                         args=(device, conn, peer, stop),
                         name="http", daemon=True).start()

    sock.close()


def local_address():
    """Best guess at the LAN address, for the advertised base URL."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect(("192.0.2.1", 9))
        return sock.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        sock.close()


def main():
    parser = argparse.ArgumentParser(
        description="Fake HDHomeRun tuner for testing without hardware")
    parser.add_argument("--ts", metavar="FILE",
                        help="transport stream to serve, looped "
                             "(default: a synthetic PAT/PMT/SDT stream)")
    parser.add_argument("--tuners", type=int, default=2,
                        help="number of tuners to advertise (default 2)")
    # 0x101xxxxx and friends are classified as legacy by libhdhomerun, which
    # then rules out http; 0x105 is one of the ranges it treats as current
    parser.add_argument("--device-id", default="10500009",
                        help="hex device id, checksum corrected if needed")
    parser.add_argument("--model", default="hdhomerun5_dvbt",
                        help="model string reported as /sys/model")
    parser.add_argument("--bind", default="",
                        help="address to bind to (default: all interfaces)")
    parser.add_argument("--mux", metavar="HZ=FILE", action="append",
                        help="serve this recording on that frequency, may be "
                             "given more than once -- an automatic scan then "
                             "finds one transponder per entry")
    parser.add_argument("--frequency", metavar="HZ", action="append", type=int,
                        help="only lock on this frequency, may be given more "
                             "than once (default: lock on anything, which "
                             "makes an automatic scan find the same service "
                             "on every frequency it tries)")
    parser.add_argument("--max-mib", type=int, default=MAX_LOAD_BYTES // 1048576,
                        help="how much of the file to hold in memory, it loops "
                             "anyway (default %d)" % (MAX_LOAD_BYTES // 1048576))
    parser.add_argument("--service-name", metavar="NAME",
                        help="name to announce for the recording's service "
                             "(default: the file name)")
    parser.add_argument("--bitrate", type=float, default=0,
                        help="pacing rate in bit/s (default: taken from the "
                             "stream's PCRs)")
    parser.add_argument("--refuse-native-tune", action="store_true",
                        help="reject /tunerN/channel, leaving only the http "
                             "stream, to exercise a client's fallback")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(name)s %(message)s", datefmt="%H:%M:%S")

    try:
        device_id = int(args.device_id, 16)
    except ValueError:
        parser.error("--device-id must be hex, e.g. 1010000C")

    if not valid_device_id(device_id):
        repaired = repair_device_id(device_id)
        log.warning("device id %08X fails the checksum libhdhomerun expects, "
                    "using %08X instead", device_id, repaired)
        device_id = repaired

    muxes = None
    source = None
    try:
        if args.mux:
            # share the memory budget between the recordings
            per_mux = max(16, args.max_mib // len(args.mux)) * 1048576
            muxes = {}
            for entry in args.mux:
                if "=" not in entry:
                    parser.error("--mux wants HZ=FILE, got %r" % entry)
                frequency, path = entry.split("=", 1)
                try:
                    frequency = int(frequency)
                except ValueError:
                    parser.error("--mux frequency must be in Hz, got %r" % frequency)
                log.info("%.3f MHz -> %s", frequency / 1e6, path)
                muxes[frequency] = TsSource(path, args.bitrate,
                                            args.service_name, per_mux)
        else:
            source = TsSource(args.ts, args.bitrate, args.service_name,
                              args.max_mib * 1048576)
    except (OSError, ValueError) as exc:
        log.error("%s", exc)
        return 1

    global REFUSE_NATIVE_TUNE
    REFUSE_NATIVE_TUNE = args.refuse_native_tune
    if REFUSE_NATIVE_TUNE:
        log.info("refusing /tunerN/channel, http only")

    address = args.bind or local_address()
    frequencies = set(args.frequency) if args.frequency else None
    if frequencies:
        log.info("locking only on %s",
                 ", ".join("%.3f MHz" % (f / 1e6) for f in sorted(frequencies)))

    device = Device(device_id, args.model, args.tuners, source,
                    "http://%s" % address, frequencies, muxes)

    log.info("device %08X, model %s, %d tuner(s), base url %s",
             device_id, args.model, args.tuners, device.base_url)

    stop = threading.Event()
    threads = [
        threading.Thread(target=discovery_loop, args=(device, args.bind, stop),
                         name="discovery"),
        threading.Thread(target=control_loop, args=(device, args.bind, stop),
                         name="control"),
        threading.Thread(target=http_loop, args=(device, args.bind, stop),
                         name="http-server"),
    ]
    for thread in threads:
        thread.start()

    try:
        while any(thread.is_alive() for thread in threads):
            time.sleep(0.5)
    except KeyboardInterrupt:
        log.info("shutting down")
    finally:
        stop.set()
        for tuner in device.tuners:
            tuner.stop_stream()
        for thread in threads:
            thread.join(timeout=2.0)

    return 0


if __name__ == "__main__":
    sys.exit(main())
