# Lightweight gRPC inference server for Local WisperFlow.
#
# Layer-caching: requirements are installed BEFORE the source copy so
# code edits do not invalidate the (heavy) pip layer.
#
# D-8 (R27-9 follow-up): base tags are mutable - the FROM below is pinned to
# the multi-arch manifest-list digest of python:3.11-slim, resolved 2026-12-21
# from the Docker registry v2 API (library/python): the Docker-Content-Digest
# of the OCI image index (mediaType application/vnd.oci.image.index.v1+json,
# covering linux/{amd64,arm64,arm,386,ppc64le,riscv64,s390x}) - NOT a
# single-platform child manifest. Fetch-by-digest re-check returned 200 with
# the same media type. Re-resolve (one line, after fetching an anonymous pull
# token from auth.docker.io):
#   curl -sI -H "Authorization: Bearer $TOKEN" -H "Accept: application/vnd.oci.image.index.v1+json,application/vnd.docker.distribution.manifest.list.v2+json" https://registry-1.docker.io/v2/library/python/manifests/3.11-slim | grep -i docker-content-digest
# Bumping the pin = re-resolving the digest and updating FROM + this comment;
# requirements are already version-pinned.

FROM python@sha256:d53230baf257e695b3d3096b8bfe47bb24ebde171eb74b9d3c5164cf017849cf

ENV PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1

# Build essentials + ffmpeg cover faster-whisper's runtime needs
# (ffmpeg is only required for non-PCM inputs, but keeps the image future-proof).
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        ffmpeg \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY server/requirements.txt /app/server/requirements.txt
RUN pip install --no-cache-dir -r server/requirements.txt

COPY server/inference.proto /app/server/inference.proto
COPY server/server.py /app/server/server.py
COPY server/text_processing.py /app/server/text_processing.py

# Generate the Python stubs at image build time so the container needs
# no grpcio-tools at runtime.
RUN cd server \
    && python -m grpc_tools.protoc -I. --python_out=. --grpc_python_out=. inference.proto

WORKDIR /app/server

EXPOSE 50051

# R27-9: basic liveness check - the gRPC port must accept TCP connections.
# (start-period gives whisper time to load on first boot.) D-8 follow-up:
# upgrade to the standard gRPC health-checking protocol (grpc_health_probe or
# grpc.health) once the server implements it.
HEALTHCHECK --interval=30s --timeout=5s --start-period=60s --retries=3 \
    CMD python -c "import socket; socket.create_connection(('127.0.0.1', 50051), timeout=3).close()"

CMD ["python", "server.py"]
