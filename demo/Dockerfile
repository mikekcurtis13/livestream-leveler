# Livestream Leveler web demo. Build context is the repo root:
#   docker build -f demo/Dockerfile .
# Stage 1 builds only the offline renderer (the full processor chain, no
# GUI); stage 2 is Node + ffmpeg + that one binary.

FROM debian:bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build git ca-certificates pkg-config python3 \
      libasound2-dev libfreetype-dev libfontconfig1-dev libcurl4-openssl-dev \
      libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev \
      libxrandr-dev libxrender-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY source ./source
COPY tests ./tests
COPY resources ./resources
RUN CC=gcc CXX=g++ cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
      -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF \
      -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF \
 && cmake --build build --target StreamLevelerRender \
 && cp "$(find build/StreamLevelerRender_artefacts -type f \( -name StreamLevelerRender -o -name stream-leveler-render \) -perm -u+x | head -1)" /usr/local/bin/stream-leveler-render

FROM node:20-bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
      ffmpeg libfreetype6 libfontconfig1 libasound2 libcurl4 libx11-6 libxext6 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /usr/local/bin/stream-leveler-render /usr/local/bin/stream-leveler-render
WORKDIR /app
COPY demo/server.js ./
COPY demo/public ./public
ENV NODE_ENV=production DATA_DIR=/data
# Smoke-test the binary at build time so a broken link fails the deploy, not the first upload.
RUN stream-leveler-render 2>&1 | grep -q Usage
EXPOSE 8080
CMD ["node", "server.js"]
