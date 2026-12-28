"""InferenceService gRPC server for Local WisperFlow.

Implements the two RPCs from inference.proto:
  - Transcribe: decodes float32 PCM bytes and runs speech-to-text with
    faster-whisper. The mock stand-in is OPT-IN (LWF_ALLOW_MOCK=1); without
    it, a failed whisper load makes Transcribe fail with UNAVAILABLE
    instead of silently returning stand-in text (R27-7).
  - ProcessText: applies an LLM transform. With no real backend it returns
    UNIMPLEMENTED; the prefix mock is OPT-IN (LWF_ALLOW_MOCK=1).

Run locally:
    python -m grpc_tools.protoc -I. --python_out=. --grpc_python_out=. inference.proto
    python server.py

Binds 127.0.0.1 by default (R27-3/R30-1): this server has NO
authentication, so the old wildcard [::] bind exposed it to the network.
Set LWF_LISTEN_HOST (e.g. "[::]" or "0.0.0.0") to serve other interfaces
explicitly, e.g. behind an authenticating proxy or on a private box.
"""

import logging
import os
import struct

import grpc

import inference_pb2
import inference_pb2_grpc

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
LOG = logging.getLogger("inference-server")

LISTEN_HOST = os.environ.get("LWF_LISTEN_HOST", "127.0.0.1")
LISTEN_PORT = 50051

# R27-7: mock transcriptions only when explicitly opted in - a silent
# "[N bytes]" stand-in leaking into real transcripts is worse than a red RPC.
ALLOW_MOCK = os.environ.get("LWF_ALLOW_MOCK", "") == "1"

# Attempt to import faster-whisper once; with LWF_ALLOW_MOCK unset the server
# still starts, but Transcribe fails loudly until the model loads and
# ProcessText returns UNIMPLEMENTED. The mock below only ever runs with explicit opt-in.
try:
    from faster_whisper import WhisperModel  # noqa: N813

    _WHISPER_MODEL = WhisperModel("base.en", device="cpu", compute_type="int8")
    WHISPER_AVAILABLE = True
    LOG.info("faster-whisper loaded (base.en, cpu/int8)")
except Exception as exc:  # pragma: no cover - depends on environment
    WHISPER_AVAILABLE = False
    if ALLOW_MOCK:
        LOG.warning(
            "faster-whisper unavailable (%s); LWF_ALLOW_MOCK=1 set - serving "
            "MOCK transcriptions (explicitly marked as such)",
            exc,
        )
    else:
        LOG.error("faster-whisper failed to load: %s", exc)
        LOG.error(
            "Transcribe RPCs will FAIL (UNAVAILABLE) until the model loads. "
            "Set LWF_ALLOW_MOCK=1 to opt into mock responses for CI or "
            "synthetic environments."
        )


def pcm_bytes_to_floats(raw: bytes):
    """Decode little-endian float32 PCM bytes into a list of floats."""
    count = len(raw) // 4
    return list(struct.unpack("<%df" % count, raw[: count * 4]))


class InferenceService(inference_pb2_grpc.InferenceServiceServicer):
    """Servicer implementing InferenceService."""

    def Transcribe(self, request, context):
        samples = pcm_bytes_to_floats(request.audio_data)
        LOG.info(
            "Transcribe: %d bytes (%d samples), language=%s",
            len(request.audio_data),
            len(samples),
            request.language or "auto",
        )

        if not WHISPER_AVAILABLE:
            if not ALLOW_MOCK:
                # R27-7: fail the RPC loudly instead of silently returning
                # a mock transcript the caller cannot distinguish from real.
                context.abort(
                    grpc.StatusCode.UNAVAILABLE,
                    "faster-whisper is not loaded on this server (see startup "
                    "log); refusing to return a mock transcription",
                )
            # Explicit opt-in mock: proves the wire format without weights.
            text = f"Remote Transcription: [{len(request.audio_data)} bytes] (LWF_ALLOW_MOCK=1)"
        elif samples:
            # "" (proto3 unset) means auto-detect - the wire contract of the
            # C++ gRPC client (removed in issue #42, which sent
            # SetLanguage("")) - and passing "" to faster-whisper would
            # raise ValueError.
            segments, _info = _WHISPER_MODEL.transcribe(
                samples, language=request.language or None
            )
            text = " ".join(segment.text.strip() for segment in segments).strip()
        else:
            text = ""  # no audio -> no transcript

        return inference_pb2.TranscribeResponse(text=text, confidence=0.9)

    def ProcessText(self, request, context):
        LOG.info("ProcessText: %d chars, prompt=%d chars",
                 len(request.text), len(request.system_prompt))

        # No real backend is wired in: fail loudly rather than alter the user's
        # text, unless mocking was explicitly requested (same rule as Transcribe).
        if not ALLOW_MOCK:
            context.abort(grpc.StatusCode.UNIMPLEMENTED,
                          "no LLM backend; set LWF_ALLOW_MOCK=1 for the mock")

        result = f"Remote Processed: {request.text}"

        return inference_pb2.ProcessResponse(result=result)


def build_and_serve():
    from concurrent import futures

    server = grpc.server(futures.ThreadPoolExecutor(max_workers=8))
    inference_pb2_grpc.add_InferenceServiceServicer_to_server(InferenceService(), server)
    # R27-3/R30-1: loopback by default (no authentication on this server);
    # LWF_LISTEN_HOST (e.g. "[::]") widens the bind deliberately.
    bound = server.add_insecure_port(f"{LISTEN_HOST}:{LISTEN_PORT}")
    if bound == 0:
        raise RuntimeError(f"failed to bind {LISTEN_HOST}:{LISTEN_PORT}")
    server.start()
    LOG.info("InferenceService listening on %s:%d", LISTEN_HOST, LISTEN_PORT)
    server.wait_for_termination()


if __name__ == "__main__":
    build_and_serve()
