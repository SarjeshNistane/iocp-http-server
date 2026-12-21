# Stage 1: Build the React/Vite operations console into web/
FROM node:20-alpine AS frontend
WORKDIR /app/frontend
COPY frontend/package*.json ./
RUN npm ci
COPY frontend/ ./
RUN npm run build

# Stage 2: Build the C++20 Linux epoll server (shares HttpParser, Router, TaskExecutor, Streaming)
FROM debian:bookworm-slim AS backend
RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake \
    g++ \
    make \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY CMakeLists.txt ./
COPY include/ ./include/
COPY src/ ./src/
COPY tests/ ./tests/
COPY --from=frontend /app/web ./web
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    && cmake --build build -j \
    && ctest --test-dir build --output-on-failure

# Stage 3: Minimal runtime image
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=backend /app/build/http_server ./http_server
COPY --from=backend /app/build/web ./web

ENV PORT=10000
ENV BIND_ADDRESS=0.0.0.0
EXPOSE 10000

CMD ["./http_server"]
