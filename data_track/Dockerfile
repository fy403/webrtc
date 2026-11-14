# Dockerfile for data_track WebRTC control application
FROM alifys/ubuntu:arm64

# Metadata
LABEL maintainer="webrtc-data-track"
LABEL description="WebRTC Data Track control application with motor and GSM support"

# Set working directory
WORKDIR /app/data_track

# Copy source files
COPY include/ ./include/
COPY src/ ./src/
COPY CMakeLists.txt ./

# Copy entrypoint script
COPY docker-entrypoint.sh ./

# BLE 串口通过 GDBus (BlueZ) 实现，需要 glib/gio 开发头文件
RUN apt-get update && \
    apt-get install -y --no-install-recommends libglib2.0-dev && \
    rm -rf /var/lib/apt/lists/*

# Build the application
RUN mkdir -p build && \
    cd build && \
    cmake .. && \
    make -j$(nproc)

# Make entrypoint executable
RUN chmod +x docker-entrypoint.sh

# Health check
HEALTHCHECK --interval=30s --timeout=10s --start-period=5s --retries=3 \
    CMD pgrep -f webrtc_publisher || exit 1

# Set entrypoint
ENTRYPOINT ["./docker-entrypoint.sh"]
