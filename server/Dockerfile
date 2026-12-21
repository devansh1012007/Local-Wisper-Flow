# Lightweight gRPC inference server for Local WisperFlow.
#
# Layer-caching: requirements are installed BEFORE the source copy so
# code edits do not invalidate the (heavy) pip layer.
#
# D-8 follow-up (R27-9): base tags are mutable - pin this image by digest
# (`python@sha256:...` recorded from one verified build) once the server
# image is released; requirements are already version-pinned.

FROM python:3.11-slim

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
