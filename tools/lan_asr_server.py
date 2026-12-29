#!/usr/bin/env python3
"""Minimal OpenAI /v1/audio/transcriptions compatible LAN ASR server for A7-PenOS.

Usage:
  python3 tools/lan_asr_server.py --host 0.0.0.0 --port 8089

If `faster_whisper` is installed on the host PC, runs real Whisper transcription.
Otherwise echoes WAV duration and RMS volume so you can test the full A7-PenOS
microphone -> WAV -> Wi-Fi HTTP multipart -> JSON pipeline with zero extra deps.
"""

from __future__ import annotations

import argparse
import io
import json
import math
import os
import re
import struct
import tempfile
import wave
from http.server import BaseHTTPRequestHandler, HTTPServer

MODEL = None


def try_load_whisper(model_size: str):
    global MODEL
    try:
        from faster_whisper import WhisperModel  # type: ignore

        print(f"[lan-asr] Loading faster-whisper model '{model_size}' (CPU int8)...")
        MODEL = WhisperModel(model_size, device="cpu", compute_type="int8")
        print("[lan-asr] faster-whisper ready!")
    except Exception as exc:
        print(f"[lan-asr] faster-whisper unavailable ({exc}); running in echo/diagnostic mode.")
        MODEL = None


def extract_multipart_file(body: bytes, content_type: str) -> bytes | None:
    m = re.search(r"boundary=([^;\s]+)", content_type)
    if not m:
        return None
    boundary = m.group(1).strip('"').encode("ascii", "ignore")
    delim = b"--" + boundary
    for part in body.split(delim):
        if b'name="file"' in part and b"\r\n\r\n" in part:
            payload = part.split(b"\r\n\r\n", 1)[1]
            if payload.endswith(b"\r\n"):
                payload = payload[:-2]
            return payload
    return None


def analyze_wav(wav_bytes: bytes) -> tuple[float, int, int]:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
        rate = wf.getframerate()
        chans = wf.getnchannels()
        frames = wf.getnframes()
        raw = wf.readframes(frames)
    dur = frames / float(rate) if rate > 0 else 0.0
    n_samples = len(raw) // 2
    if n_samples == 0:
        return dur, rate, 0
    samples = struct.unpack(f"<{n_samples}h", raw[: n_samples * 2])
    rms = math.sqrt(sum((s / 32768.0) ** 2 for s in samples) / n_samples)
    pct = min(100, int(math.sqrt(rms * 4.0) * 100.0 + 0.5))
    return dur, rate, pct


MAX_BODY_BYTES = 32 * 1024 * 1024


class AsrHandler(BaseHTTPRequestHandler):
    def do_POST(self):
        if not self.path.startswith("/v1/audio/transcriptions"):
            self.send_response(404)
            self.end_headers()
            return

        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(400, {"error": {"message": "invalid Content-Length"}})
            return
        if length < 0 or length > MAX_BODY_BYTES:
            self._send_json(413 if length > MAX_BODY_BYTES else 400,
                            {"error": {"message": "Content-Length out of bounds"}})
            return
        body = self.rfile.read(length) if length > 0 else b""
        wav_bytes = extract_multipart_file(body, self.headers.get("Content-Type", ""))
        if not wav_bytes:
            self._send_json(400, {"error": {"message": "missing multipart file field"}})
            return

        try:
            dur, rate, rms_pct = analyze_wav(wav_bytes)
        except (wave.Error, struct.error, EOFError):
            self._send_json(400, {"error": {"message": "invalid WAV payload"}})
            return
        if MODEL is not None:
            with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as tf:
                tf.write(wav_bytes)
                tmp_path = tf.name
            try:
                segments, _info = MODEL.transcribe(tmp_path, language="zh")
                text = "".join(seg.text for seg in segments).strip()
            finally:
                try:
                    os.unlink(tmp_path)
                except OSError:
                    pass
            if not text:
                text = f"(静音 {dur:.1f}s)"
        else:
            text = f"局域网联调成功：{dur:.1f}秒 {rate}Hz 音量{rms_pct}%"

        print(f"[lan-asr] {len(wav_bytes)} B, {dur:.2f}s, rms={rms_pct}% -> {text}")
        self._send_json(200, {"text": text})

    def _send_json(self, status: int, obj: dict):
        data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, fmt, *args):
        pass


def main() -> int:
    ap = argparse.ArgumentParser(description="A7-PenOS LAN OpenAI-compatible ASR server")
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8089)
    ap.add_argument("--model", default="tiny", help="faster-whisper model size if installed")
    ap.add_argument("--echo-only", action="store_true", help="Skip loading whisper model")
    args = ap.parse_args()

    if not args.echo_only:
        try_load_whisper(args.model)

    srv = HTTPServer((args.host, args.port), AsrHandler)
    print(f"[lan-asr] Listening on http://{args.host}:{args.port}/v1/audio/transcriptions")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
