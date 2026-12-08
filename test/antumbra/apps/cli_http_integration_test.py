import functools
import http.server
import os
import pathlib
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import time


MEDIA_FILES = (
    "progressive_faststart.mp4",
    "h264_aac.ts",
    "webm_vp8_vorbis.webm",
    "cli_h264_aac.mkv",
)


class RangeHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        return

    def handle(self):
        try:
            super().handle()
        except (ConnectionResetError, ssl.SSLError):
            pass

    def do_GET(self):
        self.server.requests += 1
        self.server.request_paths.append(self.path)
        filename = pathlib.Path(self.path.lstrip("/"))
        if filename.name != self.path.lstrip("/"):
            self.send_error(404)
            return
        is_plain_manifest = (
            self.path == "/manifest" and hasattr(self.server, "manifest_fixture")
        )
        if is_plain_manifest:
            filename = pathlib.Path(self.server.manifest_fixture)
        media = pathlib.Path(self.directory) / filename
        if not media.is_file():
            self.send_error(404)
            return
        content = media.read_bytes()
        requested = self.headers.get("Range")
        if hasattr(self.server, "request_ranges"):
            self.server.request_ranges.append((self.path, requested))
        start = 0
        end = len(content) - 1
        if requested is not None:
            unit, value = requested.split("=", 1)
            if unit != "bytes":
                self.send_error(416)
                return
            bounds = value.split("-", 1)
            start = int(bounds[0])
            if bounds[1]:
                end = min(int(bounds[1]), end)
            if start > end or start >= len(content):
                self.send_error(416)
                return
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{end}/{len(content)}")
        else:
            self.send_response(200)
        content_type = (
            "text/plain"
            if is_plain_manifest or filename.name == "manifest"
            else "application/octet-stream"
        )
        self.send_header("Content-Type", content_type)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        self.wfile.write(content[start : end + 1])


def play(executable, urls, options=(), windowed=False):
    for url in urls:
        result = subprocess.run(
            [executable, *([] if windowed else ["--headless"]), *options, url],
            capture_output=True,
            check=False,
            timeout=60,
        )
        if result.returncode != 0:
            sys.stderr.write(f"Playback failed for {url}\n")
            sys.stderr.write(result.stderr.decode(errors="replace"))
            return result.returncode
    return 0


def conformance_play(executable, media, mode):
    media = pathlib.Path(media).resolve()
    if mode == "conformance-file":
        return play(executable, (media.as_uri(),))
    if mode == "conformance-http":
        handler = functools.partial(RangeHandler, directory=str(media.parent))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            address, port = server.server_address
            result = play(executable, (f"http://{address}:{port}/{media.name}",))
            if result == 0 and f"/{media.name}" not in server.request_paths:
                sys.stderr.write(f"Conformance media was not requested: {server.request_paths}\n")
                return 1
            return result
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
    if mode == "conformance-https":
        return https_test(executable, media.parent, media)
    raise SystemExit(f"Unknown conformance mode: {mode}")


def reject(executable, url, options):
    result = subprocess.run(
        [executable, "--headless", *options, url],
        capture_output=True,
        check=False,
        timeout=60,
    )
    if result.returncode != 14 or b"LUX-1009" not in result.stderr:
        sys.stderr.write(
            f"Expected source read failure for {url}, got {result.returncode}\n"
        )
        sys.stderr.write(result.stderr.decode(errors="replace"))
        return False
    return True


def https_test(executable, fixtures, conformance_media=None):
    with tempfile.TemporaryDirectory(prefix="cli-https-", dir=".") as directory:
        root = pathlib.Path(directory).resolve()
        config = root / "openssl.cnf"
        certificate = root / "cert.pem"
        key = root / "key.pem"
        config.write_text(
            "[req]\n"
            "distinguished_name = dn\n"
            "x509_extensions = extensions\n"
            "prompt = no\n"
            "[dn]\n"
            "CN = localhost\n"
            "[extensions]\n"
            "subjectAltName = DNS:localhost\n"
            "basicConstraints = critical,CA:TRUE\n"
            "keyUsage = critical,digitalSignature,keyCertSign\n"
        )
        subprocess.run(
            [
                "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-days", "1", "-keyout", str(key), "-out", str(certificate),
                "-config", str(config),
            ],
            check=True,
            capture_output=True,
            timeout=15,
        )
        handler = functools.partial(RangeHandler, directory=str(fixtures))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.requests = 0
        server.request_paths = []
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            port = server.server_address[1]
            local = f"https://localhost:{port}/{MEDIA_FILES[0]}"
            wrong_host = f"https://127.0.0.1:{port}/{MEDIA_FILES[0]}"
            if not reject(executable, local, ()):
                return 1
            if not reject(executable, wrong_host, ("--ca-bundle", str(certificate))):
                return 1
            if not reject(executable, local, ("--ca-bundle", str(root / "missing.pem"))):
                return 1
            if server.requests != 0:
                sys.stderr.write("Rejected TLS connections reached the HTTP server\n")
                return 1
            names = (conformance_media.name,) if conformance_media else MEDIA_FILES
            urls = (f"https://localhost:{port}/{name}" for name in names)
            result = play(executable, urls, ("--ca-bundle", str(certificate)))
            if result == 0 and not conformance_media:
                result = check_media_requests(server, names)
            if (
                conformance_media
                and result == 0
                and f"/{conformance_media.name}" not in server.request_paths
            ):
                sys.stderr.write(f"Conformance media was not requested: {server.request_paths}\n")
                return 1
            return result
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()


def hls_gap_test(executable, fixtures):
    with tempfile.TemporaryDirectory(prefix="cli-hls-gap-", dir=".") as directory:
        root = pathlib.Path(directory)
        for name in ("first.ts", "gap.ts", "last.ts"):
            shutil.copyfile(fixtures / "h264_aac.ts", root / name)
        (root / "playlist.m3u8").write_text(
            "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
            "#EXTINF:4,\nfirst.ts\n"
            "#EXT-X-GAP\n#EXTINF:4,\ngap.ts\n"
            "#EXTINF:4,\nlast.ts\n#EXT-X-ENDLIST\n",
            encoding="utf-8",
        )
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/playlist.m3u8"
            result = play(executable, (url,))
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        if result != 0:
            return result
        paths = set(server.request_paths)
        if not {"/playlist.m3u8", "/first.ts", "/last.ts"} <= paths:
            sys.stderr.write(f"Missing HLS requests: {server.request_paths}\n")
            return 1
        if "/gap.ts" in paths:
            sys.stderr.write(f"Gap segment was requested: {server.request_paths}\n")
            return 1
        return 0


def plain_manifest_test(executable, fixtures, manifest, media):
    handler = functools.partial(RangeHandler, directory=str(fixtures))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.requests = 0
    server.request_paths = []
    server.request_ranges = []
    server.manifest_fixture = manifest
    server_thread = threading.Thread(target=server.serve_forever)
    server_thread.start()
    try:
        url = f"http://127.0.0.1:{server.server_port}/manifest"
        result = play(executable, (url,))
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join()
    if result != 0:
        return result
    if not {"/manifest", f"/{media}"} <= set(server.request_paths):
        sys.stderr.write(f"Missing manifest or media requests: {server.request_paths}\n")
        return 1
    if manifest.endswith(".mpd"):
        expected = {
            (f"/{media}", "bytes=0-1276"),
            (f"/{media}", "bytes=1341-14557"),
        }
        if not expected <= set(server.request_ranges):
            sys.stderr.write(f"Missing DASH range requests: {server.request_ranges}\n")
            return 1
    return 0


def split_at_moof(data):
    moof = 0
    while moof + 8 <= len(data) and data[moof + 4 : moof + 8] != b"moof":
        size = int.from_bytes(data[moof : moof + 4], "big")
        if size < 8 or moof + size > len(data):
            raise ValueError("Invalid fixture MP4 box")
        moof += size
    if moof + 8 > len(data):
        raise ValueError("Fixture has no moof box")
    return data[:moof], data[moof:]


def first_fragment(data):
    init, media = split_at_moof(data)
    position = 0
    while position + 8 <= len(media):
        size = int.from_bytes(media[position : position + 4], "big")
        if size < 8 or position + size > len(media):
            raise ValueError("Invalid fixture MP4 box")
        if media[position + 4 : position + 8] == b"mdat":
            return init, media[: position + size]
        position += size
    raise ValueError("Fixture has no mdat box")


PACED_TOLERANCE_SECONDS = 0.3


def parse_stats(stdout):
    stats = {}
    for line in stdout.decode(errors="replace").splitlines():
        key, separator, value = line.partition("=")
        if separator:
            stats[key] = value
    return stats


def check_progress(stats, duration):
    if stats.get("timeupdate_monotonic") not in ("true", "false"):
        return f"The progress statistics are missing: {stats}"
    if stats["timeupdate_monotonic"] == "false":
        return "The timeupdate positions went backwards"
    try:
        events = int(stats.get("timeupdate_events", ""))
        last = float(stats.get("timeupdate_last_seconds", ""))
    except ValueError:
        return f"The progress statistics are missing: {stats}"
    if events < 2:
        return f"Only {events} timeupdate events were dispatched"
    if abs(last - duration) > PACED_TOLERANCE_SECONDS:
        return f"The last timeupdate position was {last:.3f} s for {duration:.3f} s of media"
    return None


def check_forced_drops(stats, total_frames):
    try:
        dropped = int(stats.get("dropped_frames", ""))
    except ValueError:
        return f"The dropped frame statistic is missing: {stats}"
    if dropped == 0:
        return "No frame was dropped although the clip is faster than the display poll"
    if dropped >= total_frames:
        return f"Every frame was dropped: {dropped} of {total_frames}"
    return None


def check_paced_playback(
    returncode, stdout, stderr, elapsed, duration, expect_audio=True,
    expect_progress=False, forced_drop_frames=None,
):
    if returncode != 0:
        return f"Playback exited with {returncode}\n{stderr.decode(errors='replace')}"
    if elapsed < duration - PACED_TOLERANCE_SECONDS:
        return (
            f"Playback took {elapsed:.2f} s for {duration:.2f} s of media; "
            "it was not paced"
        )
    if expect_audio and b"Audio output opened" not in stderr:
        return "The audio output was never opened"
    if forced_drop_frames is None:
        if b"dropped_frames=0" not in stdout:
            return f"Frames were dropped: {stdout.decode(errors='replace')}"
    else:
        problem = check_forced_drops(parse_stats(stdout), forced_drop_frames)
        if problem is not None:
            return problem
    if expect_progress:
        return check_progress(parse_stats(stdout), duration)
    return None


PACED_CLIPS = {
    "av": ("progressive_faststart.mp4", 2.0, True),
    "video-only": ("abr_baseline_160x90.mp4", 8.0, False),
    "audio-only": ("abr_audio_en.m4a", 8.021, True),
}
PACED_FORWARD_GOAL_MS = 1000
FAST_CLIP = ("video_120fps.mp4", 2.0, 240)


def clip_paced_test(executable, fixtures, kind):
    name, duration, expect_audio = PACED_CLIPS[kind]
    started = time.monotonic()
    result = subprocess.run(
        [
            executable,
            "--headless",
            "--stats",
            "--set",
            f"buffer.forward_goal_ms={PACED_FORWARD_GOAL_MS}",
            str(fixtures / name),
        ],
        capture_output=True,
        check=False,
        timeout=60,
    )
    elapsed = time.monotonic() - started
    problem = check_paced_playback(
        result.returncode,
        result.stdout,
        result.stderr,
        elapsed,
        duration,
        expect_audio=expect_audio,
        expect_progress=True,
    )
    if problem is not None:
        sys.stderr.write(problem + "\n")
        return 1
    return 0


def clip_drops_test(executable, fixtures):
    name, duration, frames = FAST_CLIP
    started = time.monotonic()
    result = subprocess.run(
        [executable, "--headless", "--stats", str(fixtures / name)],
        capture_output=True,
        check=False,
        timeout=60,
    )
    elapsed = time.monotonic() - started
    problem = check_paced_playback(
        result.returncode,
        result.stdout,
        result.stderr,
        elapsed,
        duration,
        expect_audio=False,
        forced_drop_frames=frames,
    )
    if problem is not None:
        sys.stderr.write(problem + "\n")
        return 1
    return 0


def hls_paced_test(executable, fixtures, kind):
    with tempfile.TemporaryDirectory(prefix="cli-hls-paced-", dir=".") as directory:
        root = pathlib.Path(directory)
        if kind == "ts":
            shutil.copyfile(fixtures / "h264_aac.ts", root / "segment.ts")
            duration = 2.02
            playlist = (
                "#EXTM3U\n#EXT-X-TARGETDURATION:3\n"
                "#EXTINF:2.02,\nsegment.ts\n#EXT-X-ENDLIST\n"
            )
        else:
            init, media = split_at_moof((fixtures / "fragmented_sidx.mp4").read_bytes())
            (root / "init.mp4").write_bytes(init)
            (root / "segment.m4s").write_bytes(media)
            duration = 2.08
            playlist = (
                "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:3\n"
                '#EXT-X-MAP:URI="init.mp4"\n'
                "#EXTINF:2.08,\nsegment.m4s\n#EXT-X-ENDLIST\n"
            )
        (root / "index.m3u8").write_text(playlist, encoding="utf-8")
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/index.m3u8"
            started = time.monotonic()
            result = subprocess.run(
                [executable, "--headless", "--stats", url],
                capture_output=True,
                check=False,
                timeout=60,
            )
            elapsed = time.monotonic() - started
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        problem = check_paced_playback(
            result.returncode, result.stdout, result.stderr, elapsed, duration
        )
        if problem is not None:
            sys.stderr.write(problem + "\n")
            return 1
        return 0


def hls_master_test(executable, fixtures):
    with tempfile.TemporaryDirectory(prefix="cli-hls-master-", dir=".") as directory:
        root = pathlib.Path(directory)
        for name in ("low.ts", "high.ts"):
            shutil.copyfile(fixtures / "h264_aac.ts", root / name)
        for name, segment in (("low", "low.ts"), ("high", "high.ts")):
            (root / f"{name}.m3u8").write_text(
                "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:3\n"
                f"#EXTINF:2.02,\n{segment}\n#EXT-X-ENDLIST\n",
                encoding="utf-8",
            )
        (root / "master.m3u8").write_text(
            "#EXTM3U\n#EXT-X-VERSION:3\n"
            "#EXT-X-STREAM-INF:BANDWIDTH=400000,RESOLUTION=320x180\nlow.m3u8\n"
            "#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=640x360\nhigh.m3u8\n",
            encoding="utf-8",
        )
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/master.m3u8"
            result = play(executable, (url,))
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        if result != 0:
            return result
        paths = set(server.request_paths)
        if "/master.m3u8" not in paths:
            sys.stderr.write(f"The master playlist was not requested: {paths}\n")
            return 1
        played = {"/low.m3u8", "/low.ts"} <= paths or {"/high.m3u8", "/high.ts"} <= paths
        if not played:
            sys.stderr.write(f"No variant was played: {server.request_paths}\n")
            return 1
        return 0


def hls_master_invalid_test(executable, fixtures):
    with tempfile.TemporaryDirectory(prefix="cli-hls-invalid-", dir=".") as directory:
        root = pathlib.Path(directory)
        (root / "master.m3u8").write_text(
            "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000\nbroken.m3u8\n",
            encoding="utf-8",
        )
        (root / "broken.m3u8").write_text(
            "#EXTM3U\n#EXT-X-TARGETDURATION:3\n#EXTINF:abc,\nx.ts\n#EXT-X-ENDLIST\n",
            encoding="utf-8",
        )
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/master.m3u8"
            result = subprocess.run(
                [executable, "--headless", url],
                capture_output=True,
                check=False,
                timeout=60,
            )
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        stderr = result.stderr.decode(errors="replace")
        if result.returncode == 0 or "  detail: " not in stderr:
            sys.stderr.write(f"Exit {result.returncode} without a detail: {stderr}\n")
            return 1
        if "/broken.m3u8" not in server.request_paths:
            sys.stderr.write(f"The media playlist was not requested: {server.request_paths}\n")
            return 1
        return 0


def dash_split_paced_test(executable, fixtures):
    with tempfile.TemporaryDirectory(prefix="cli-dash-split-", dir=".") as directory:
        root = pathlib.Path(directory)
        for prefix, name in (("video", "abr_baseline_160x90.mp4"), ("audio", "abr_audio_en.m4a")):
            init, media = first_fragment((fixtures / name).read_bytes())
            (root / f"{prefix}_init.mp4").write_bytes(init)
            (root / f"{prefix}_segment.m4s").write_bytes(media)
        manifest = (
            "<MPD type='static' mediaPresentationDuration='PT2S'>"
            "<Period id='p' duration='PT2S'>"
            "<AdaptationSet id='v'><Representation id='video' "
            "mimeType='video/mp4' bandwidth='1000'>"
            "<SegmentList duration='2'><Initialization sourceURL='video_init.mp4'/>"
            "<SegmentURL media='video_segment.m4s'/></SegmentList>"
            "</Representation></AdaptationSet>"
            "<AdaptationSet id='a'><Representation id='audio' "
            "mimeType='audio/mp4' bandwidth='100'>"
            "<SegmentList duration='2'><Initialization sourceURL='audio_init.mp4'/>"
            "<SegmentURL media='audio_segment.m4s'/></SegmentList>"
            "</Representation></AdaptationSet></Period></MPD>"
        )
        (root / "manifest").write_text(manifest, encoding="utf-8")
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/manifest"
            started = time.monotonic()
            result = subprocess.run(
                [executable, "--headless", "--stats", url],
                capture_output=True,
                check=False,
                timeout=60,
            )
            elapsed = time.monotonic() - started
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        problem = check_paced_playback(
            result.returncode, result.stdout, result.stderr, elapsed, 2.0
        )
        if problem is not None:
            sys.stderr.write(problem + "\n")
            return 1
        expected = {
            "/manifest",
            "/video_init.mp4",
            "/video_segment.m4s",
            "/audio_init.mp4",
            "/audio_segment.m4s",
        }
        if not expected <= set(server.request_paths):
            sys.stderr.write(f"Missing DASH requests: {server.request_paths}\n")
            return 1
        return 0


def adaptive_plain_test(executable, fixtures, kind, windowed=False):
    with tempfile.TemporaryDirectory(prefix="cli-adaptive-", dir=".") as directory:
        root = pathlib.Path(directory)
        if kind == "hls":
            shutil.copyfile(fixtures / "h264_aac.ts", root / "segment.ts")
            manifest = (
                "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
                "#EXTINF:4,\nsegment.ts\n#EXT-X-ENDLIST\n"
            )
            expected = {"/manifest", "/segment.ts"}
        else:
            init, media = split_at_moof((fixtures / "fragmented_sidx.mp4").read_bytes())
            (root / "init.mp4").write_bytes(init)
            (root / "segment.m4s").write_bytes(media)
            manifest = (
                "<MPD type='static' mediaPresentationDuration='PT4S'>"
                "<Period id='p' duration='PT4S'><AdaptationSet id='v' "
                "mimeType='video/mp4'><Representation id='r' bandwidth='1000'>"
                "<SegmentList duration='4'><Initialization sourceURL='init.mp4'/>"
                "<SegmentURL media='segment.m4s'/></SegmentList>"
                "</Representation></AdaptationSet></Period></MPD>"
            )
            expected = {"/manifest", "/init.mp4", "/segment.m4s"}
        (root / "manifest").write_text(manifest, encoding="utf-8")
        handler = functools.partial(RangeHandler, directory=directory)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        server.daemon_threads = False
        server.requests = 0
        server.request_paths = []
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}/manifest"
            result = play(executable, (url,), windowed=windowed)
        finally:
            server.shutdown()
            server.server_close()
            server_thread.join()
        if result != 0:
            return result
        if not expected <= set(server.request_paths):
            sys.stderr.write(f"Missing adaptive requests: {server.request_paths}\n")
            return 1
        return 0


def check_media_requests(server, names):
    missing = [name for name in names if f"/{name}" not in server.request_paths]
    if missing:
        sys.stderr.write(f"Missing media GET requests: {', '.join(missing)}\n")
        return 1
    return 0


def main():
    executable = sys.argv[1]
    fixtures = pathlib.Path(sys.argv[2])
    mode = sys.argv[3] if len(sys.argv) > 3 else "http"
    if mode.startswith("conformance-"):
        if len(sys.argv) < 5:
            raise SystemExit("Conformance mode requires a media path")
        return conformance_play(executable, sys.argv[4], mode)
    if mode == "file":
        urls = ((fixtures / name).resolve().as_uri() for name in MEDIA_FILES)
        return play(executable, urls)
    if mode == "https":
        return https_test(executable, fixtures)
    if mode == "hls-gap":
        return hls_gap_test(executable, fixtures)
    if mode == "hls-master":
        return hls_master_test(executable, fixtures)
    if mode == "hls-master-invalid":
        return hls_master_invalid_test(executable, fixtures)
    if mode in ("hls-paced-ts", "hls-paced-fmp4"):
        return hls_paced_test(executable, fixtures, mode.split("-")[2])
    if mode.startswith("clip-paced-") and mode[len("clip-paced-"):] in PACED_CLIPS:
        return clip_paced_test(executable, fixtures, mode[len("clip-paced-"):])
    if mode == "clip-drops":
        return clip_drops_test(executable, fixtures)
    if mode == "dash-split-paced":
        return dash_split_paced_test(executable, fixtures)
    if mode == "plain-dash":
        return plain_manifest_test(
            executable, fixtures, "cli_plain_dash.mpd", "fragmented_sidx.mp4"
        )
    if mode in ("hls-plain", "dash-plain"):
        return adaptive_plain_test(executable, fixtures, mode.split("-")[0])
    if mode in ("hls-plain-windowed", "dash-plain-windowed"):
        if os.environ.get("LUX_RUN_WINDOWED_CONFORMANCE") != "1":
            print("Set LUX_RUN_WINDOWED_CONFORMANCE=1 to run windowed playback")
            return 77
        return adaptive_plain_test(executable, fixtures, mode.split("-")[0], True)
    if mode != "http":
        raise SystemExit(f"Unknown test mode: {mode}")
    handler = functools.partial(RangeHandler, directory=str(fixtures))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.requests = 0
    server.request_paths = []
    server_thread = threading.Thread(target=server.serve_forever)
    server_thread.start()
    try:
        address, port = server.server_address
        urls = (f"http://{address}:{port}/{name}" for name in MEDIA_FILES)
        result = play(executable, urls)
        return result or check_media_requests(server, MEDIA_FILES)
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join()


if __name__ == "__main__":
    sys.exit(main())
