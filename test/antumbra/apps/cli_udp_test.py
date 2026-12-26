import json
import os
import pathlib
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

TS_PACKET = 188
DATAGRAM_PACKETS = 7
DEADLINE_SECONDS = 60
FRAME_TICKS = 3000
PASSES = 40
PREBUFFER_BYTES = 262144
PRESENTED_FRAMES = 10
MULTICAST_GROUP = "239.255.42.97"
LOSS_PREBUFFER_BYTES = 65536
LOSS_FIRST_DATAGRAM = 100
LOSS_LAST_DATAGRAM = 160
LOSS_EVERY = 15
LOSS_PLAYED_US = 12000000
LOSS_PRESENTED_FRAMES = 200
FFMPEG_PLAYED_US = 6000000
SKIPPED = 77


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def read_timestamp(packet, position):
    return (((packet[position] >> 1) & 7) << 30 | packet[position + 1] << 22 |
            (packet[position + 2] >> 1) << 15 | packet[position + 3] << 7 |
            (packet[position + 4] >> 1))


def write_timestamp(packet, position, value, marker):
    packet[position] = marker << 4 | ((value >> 30) & 7) << 1 | 1
    packet[position + 1] = (value >> 22) & 0xFF
    packet[position + 2] = ((value >> 15) & 0x7F) << 1 | 1
    packet[position + 3] = (value >> 7) & 0xFF
    packet[position + 4] = (value & 0x7F) << 1 | 1


def payload_position(packet):
    adaptation = (packet[3] >> 4) & 3
    return 5 + packet[4] if adaptation & 2 else 4


def pes_timestamps(packet):
    position = payload_position(packet)
    if (packet[3] >> 4) & 1 and packet[1] & 0x40 and \
            packet[position:position + 3] == b"\x00\x00\x01":
        flags = packet[position + 7] >> 6
        return position, flags
    return None


def clip_span_ticks(media):
    stamps = []
    for index in range(0, len(media), TS_PACKET):
        found = pes_timestamps(media[index:index + TS_PACKET])
        if found and found[1] & 2:
            stamps.append(read_timestamp(media, index + found[0] + 9))
    return max(stamps) - min(stamps) + FRAME_TICKS


def restamped_stream(media, passes):
    packets = [media[i:i + TS_PACKET]
               for i in range(0, len(media) - len(media) % TS_PACKET, TS_PACKET)]
    span = clip_span_ticks(media)
    counters = {}
    stream = bytearray()
    for index in range(passes):
        offset = index * span
        for original in packets:
            packet = bytearray(original)
            pid = (packet[1] & 0x1F) << 8 | packet[2]
            adaptation = (packet[3] >> 4) & 3
            if adaptation & 2 and packet[4] >= 7 and packet[5] & 0x10:
                base = (packet[6] << 25 | packet[7] << 17 | packet[8] << 9 |
                        packet[9] << 1 | packet[10] >> 7)
                base = (base + offset) & ((1 << 33) - 1)
                packet[6] = (base >> 25) & 0xFF
                packet[7] = (base >> 17) & 0xFF
                packet[8] = (base >> 9) & 0xFF
                packet[9] = (base >> 1) & 0xFF
                packet[10] = (base & 1) << 7 | (packet[10] & 0x7F)
            found = pes_timestamps(packet)
            if found:
                position, flags = found
                if flags & 2:
                    value = read_timestamp(packet, position + 9) + offset
                    write_timestamp(packet, position + 9, value,
                                    3 if flags == 3 else 2)
                if flags == 3:
                    value = read_timestamp(packet, position + 14) + offset
                    write_timestamp(packet, position + 14, value, 1)
            if adaptation & 1:
                packet[3] = (packet[3] & 0xF0) | (counters.get(pid, 0) & 0x0F)
                counters[pid] = counters.get(pid, 0) + 1
            else:
                packet[3] = (packet[3] & 0xF0) | ((counters.get(pid, 0) - 1) & 0x0F)
            stream.extend(packet)
    return bytes(stream), span


def transport_datagrams(stream):
    size = TS_PACKET * DATAGRAM_PACKETS
    usable = len(stream) - len(stream) % TS_PACKET
    return [stream[i:i + size] for i in range(0, usable, size)]


def rtp_datagrams(payloads, ssrc):
    packets = [struct.pack(">BBHII", 0x80, 33, index & 0xFFFF, index * 900, ssrc)
               + payload for index, payload in enumerate(payloads)]
    result = []
    index = 0
    while index < len(packets):
        if index % 50 == 10 and index + 1 < len(packets):
            result.extend([packets[index + 1], packets[index]])
            index += 2
        elif index % 50 == 30:
            index += 1
        else:
            result.append(packets[index])
            index += 1
    return result


def read_records(path):
    try:
        lines = path.read_text().splitlines()
    except FileNotFoundError:
        return []
    records = []
    for line in lines:
        try:
            records.append(json.loads(line))
        except json.JSONDecodeError:
            pass
    return records


def presented_frames(records):
    return sum(1 for r in records if r.get("kind") == "video_presented")


def media_events(records):
    return [r for r in records if r.get("kind") == "media_event"]


def played_us(records):
    events = media_events(records)
    starts = [i for i, r in enumerate(events) if r["event"] == "playing"]
    if not starts:
        return 0
    times = [r.get("current_time_us", 0) for r in events[starts[0]:]
             if r["event"] == "timeupdate"]
    return times[-1] - times[0] if times else 0


def enough_frames(records):
    return presented_frames(records) >= PRESENTED_FRAMES


def played_past_the_loss(records):
    return played_us(records) >= LOSS_PLAYED_US


def played_past_the_clip(records):
    return played_us(records) >= FFMPEG_PLAYED_US


def play(executable, url, send, log, done=enough_frames):
    process = subprocess.Popen(
        [executable, "--headless", "--evidence", str(log), url],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        deadline = time.monotonic() + DEADLINE_SECONDS
        while time.monotonic() < deadline:
            if process.poll() is not None:
                break
            send()
            if done(read_records(log)):
                break
            time.sleep(0.02)
    finally:
        if process.poll() is None:
            process.kill()
        output, _ = process.communicate(timeout=30)
    return output


def check(name, log, output):
    records = read_records(log)
    events = [r["event"] for r in records if r.get("kind") == "media_event"]
    if presented_frames(records) < PRESENTED_FRAMES:
        raise SystemExit(f"{name}: too few presented frames\n{output}")
    for event in ("loadedmetadata", "playing"):
        if event not in events:
            raise SystemExit(f"{name}: no {event} event in {events}\n{output}")
    if "error" in events:
        raise SystemExit(f"{name}: playback reported an error\n{output}")
    if "LUX-" in output:
        raise SystemExit(f"{name}: the player reported {output}")
    for text in ("127.0.0.1", MULTICAST_GROUP):
        if text in log.read_text():
            raise SystemExit(f"{name}: the log contains {text}")


def describe_loss(records, drops):
    start = next((record["t"] for record in records if "t" in record), 0)
    lines = [f"{(at - start) // 1000000} ms datagram {index} dropped" for index, at in drops]
    for record in records:
        kind = record.get("kind")
        at = (record.get("t", start) - start) // 1000000
        if kind == "media_event" and record["event"] in ("playing", "waiting"):
            lines.append(f"{at} ms {record['event']} at {record.get('current_time_us')} us")
        elif kind == "player_state" and record.get("state") == "starved":
            lines.append(f"{at} ms starved track {record.get('track')} "
                         f"clock {record.get('clock_us')} us")
        elif kind in ("audio_silence", "video_dropped"):
            lines.append(f"{at} ms {kind} {record.get('reason')} track "
                         f"{record.get('track')} pts {record.get('pts_us')} us "
                         f"{record.get('duration_us', record.get('frames'))}")
        elif kind == "lost":
            lines.append(f"{at} ms lost {record.get('count')}")
    lines.sort(key=lambda line: int(line.split(" ", 1)[0]))
    return "\n".join(lines[:80])


def check_loss(name, log, output, drops):
    dropped = len(drops)
    try:
        check(name, log, output)
    except SystemExit as failure:
        raise SystemExit(f"{failure}\n{describe_loss(read_records(log), drops)}") from None
    records = read_records(log)
    output = f"{describe_loss(records, drops)}\n{output}"
    if dropped < 2:
        raise SystemExit(f"{name}: only {dropped} datagrams were dropped\n{output}")
    if played_us(records) < LOSS_PLAYED_US:
        raise SystemExit(f"{name}: playback stopped {played_us(records)} us after playing, "
                         f"before {LOSS_PLAYED_US} us\n{output}")
    events = [r["event"] for r in media_events(records)]
    if "waiting" in events[events.index("playing"):]:
        raise SystemExit(f"{name}: playback stalled after the loss: {events}\n{output}")
    if presented_frames(records) < LOSS_PRESENTED_FRAMES:
        raise SystemExit(f"{name}: {presented_frames(records)} frames were presented, "
                         f"not {LOSS_PRESENTED_FRAMES}\n{output}")


class Pacer:
    def __init__(self, datagrams, bytes_per_second, prebuffer=PREBUFFER_BYTES):
        self.datagrams = datagrams
        self.bytes_per_second = bytes_per_second
        self.prebuffer = prebuffer
        self.started = time.monotonic()
        self.sent = 0
        self.sent_bytes = 0

    def due(self):
        allowed = self.prebuffer + (
            time.monotonic() - self.started) * self.bytes_per_second
        batch = []
        while self.sent_bytes < allowed and self.sent < len(self.datagrams):
            datagram = self.datagrams[self.sent]
            batch.append(datagram)
            self.sent += 1
            self.sent_bytes += len(datagram)
        return batch


class LossyPacer(Pacer):
    def __init__(self, datagrams, bytes_per_second):
        super().__init__(datagrams, bytes_per_second, LOSS_PREBUFFER_BYTES)
        self.drops = []

    def due(self):
        start = self.sent
        batch = super().due()
        kept = []
        for index, datagram in enumerate(batch, start):
            if (LOSS_FIRST_DATAGRAM <= index <= LOSS_LAST_DATAGRAM and
                    (index - LOSS_FIRST_DATAGRAM) % LOSS_EVERY == 0):
                self.drops.append((index, time.monotonic_ns()))
            else:
                kept.append(datagram)
        return kept


def sender(batches, destination, interface=None):
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    if interface is not None:
        udp.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF,
                       socket.inet_aton(interface))
        udp.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)

    def send():
        for datagram in batches():
            udp.sendto(datagram, destination)

    return send


class FfmpegSender:
    def __init__(self, ffmpeg, source, destination, log):
        self.command = [
            ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-re",
            "-stream_loop", "-1", "-i", source, "-map", "0", "-c", "copy",
            "-f", "mpegts", destination]
        self.log = log
        self.process = None

    def send(self):
        if self.process is None:
            with self.log.open("wb") as errors:
                self.process = subprocess.Popen(
                    self.command, stdout=subprocess.DEVNULL, stderr=errors)
        elif self.process.poll() is not None:
            raise SystemExit(f"ffmpeg stopped with {self.process.returncode}: "
                             f"{self.log.read_text(errors='replace')}")

    def close(self):
        if self.process is not None:
            self.process.kill()
            self.process.wait(timeout=30)


def routed_address(destination):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.connect(destination)
        return probe.getsockname()[0]


def play_ffmpeg_multicast(executable, source):
    if os.environ.get("LUX_RUN_FFMPEG_MULTICAST") != "1":
        print("skipped: LUX_RUN_FFMPEG_MULTICAST is disabled")
        return SKIPPED
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        print("skipped: ffmpeg is not on the path")
        return SKIPPED
    with tempfile.TemporaryDirectory(prefix="lux-cli-udp-ffmpeg-") as directory:
        root = pathlib.Path(directory)
        port = free_port()
        log = root / "multicast.jsonl"
        interface = routed_address((MULTICAST_GROUP, port))
        ffmpeg_log = root / "ffmpeg.log"
        sending = FfmpegSender(
            ffmpeg, source, f"udp://{MULTICAST_GROUP}:{port}?pkt_size=1316&ttl=0",
            ffmpeg_log)
        try:
            output = play(executable,
                          f"udp://@{MULTICAST_GROUP}:{port}?interface={interface}",
                          sending.send, log, played_past_the_clip)
        finally:
            sending.close()
        if ffmpeg_log.exists():
            output = f"{output}\nffmpeg: {ffmpeg_log.read_text(errors='replace')}"
        check("ffmpeg multicast", log, output)
        played = played_us(read_records(log))
        if played < FFMPEG_PLAYED_US:
            raise SystemExit(f"ffmpeg multicast: playback stopped {played} us after "
                             f"playing, before {FFMPEG_PLAYED_US} us\n{output}")
    return 0


def main():
    executable = str(pathlib.Path(sys.argv[1]).resolve())
    source = pathlib.Path(sys.argv[2]).resolve()
    if sys.argv[3:] == ["--ffmpeg-multicast"]:
        sys.exit(play_ffmpeg_multicast(executable, str(source)))
    media = source.read_bytes()
    stream, span = restamped_stream(media, PASSES)
    rate = len(media) / (span / 90000)
    payloads = transport_datagrams(stream)
    with tempfile.TemporaryDirectory(prefix="lux-cli-udp-") as directory:
        root = pathlib.Path(directory)

        port = free_port()
        log = root / "udp.jsonl"
        output = play(executable, f"udp://@127.0.0.1:{port}",
                      sender(Pacer(payloads, rate).due, ("127.0.0.1", port)), log)
        check("udp", log, output)

        port = free_port()
        log = root / "rtp.jsonl"
        output = play(
            executable, f"rtp://@127.0.0.1:{port}",
            sender(Pacer(rtp_datagrams(payloads, 0x1234), rate).due,
                   ("127.0.0.1", port)),
            log)
        check("rtp", log, output)

        port = free_port()
        log = root / "loss.jsonl"
        lossy = LossyPacer(payloads, rate)
        output = play(executable, f"udp://@127.0.0.1:{port}",
                      sender(lossy.due, ("127.0.0.1", port)), log,
                      played_past_the_loss)
        check_loss("loss", log, output, lossy.drops)

        port = free_port()
        log = root / "multicast.jsonl"
        try:
            multicast = sender(Pacer(payloads, rate).due,
                               (MULTICAST_GROUP, port), "127.0.0.1")
        except OSError as error:
            print(f"multicast skipped: {error}")
            return
        output = play(
            executable,
            f"udp://@{MULTICAST_GROUP}:{port}?interface=127.0.0.1",
            multicast, log)
        check("multicast", log, output)


if __name__ == "__main__":
    main()
