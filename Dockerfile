ARG FASTUPSI_IMAGE=ghcr.io/qqqqyyy/fastupsi@sha256:47610af00af65d354f8523305ab8bb61649d53bece2fcc7b989ce9c2f94da586
FROM python:3.12.12-slim-bookworm@sha256:593bd06efe90efa80dc4eee3948be7c0fde4134606dd40d8dd8dbcade98e669c AS reference
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1
WORKDIR /app
COPY requirements.txt .
RUN python -m pip install --no-cache-dir -r requirements.txt
COPY align ./align
COPY tests ./tests
COPY examples ./examples
COPY bench ./bench
ENTRYPOINT ["python"]

FROM ${FASTUPSI_IMAGE} AS native-build
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1
WORKDIR /app
COPY native/prepare.py ./native/prepare.py
RUN mkdir -p /opt/align-rr22 && python3 native/prepare.py /opt/align-rr22
RUN cmake -S /home/fastupsi/libOTe -B /home/fastupsi/libOTe/out/build/linux \
      -DENABLE_CIRCUITS=ON -DENABLE_IKNP=ON -DENABLE_SOFTSPOKEN_OT=ON \
 && cmake --build /home/fastupsi/libOTe/out/build/linux --target libOTe -j 4
COPY native/align_bench.cpp ./native/align_bench.cpp
RUN cmake -S /opt/align-rr22/source -B /opt/align-rr22/build \
      -DCMAKE_BUILD_TYPE=Release -DFETCH_AUTO=OFF \
      -DlibOTe_DIR=/home/fastupsi/libOTe/out/build/linux \
      -Dcoproto_DIR=/home/fastupsi/libOTe/out/build/linux/coproto/coproto \
      -Dmacoro_DIR=/home/fastupsi/libOTe/out/build/linux/macoro/macoro \
      '-DCMAKE_PREFIX_PATH=/home/fastupsi/libOTe/out/build/linux;/home/fastupsi/libOTe/out/install/linux' \
      -DSPARSEHASH_INCLUDE_DIRS=/opt/align-rr22/sparsehash \
      -DVOLE_PSI_ENABLE_BOOST=ON -DVOLE_PSI_ENABLE_GMW=ON -DVOLE_PSI_ENABLE_CPSI=ON \
      -DVOLE_PSI_ENABLE_OPPRF=ON -DVOLE_PSI_ENABLE_BITPOLYMUL=OFF \
 && cmake --build /opt/align-rr22/build --target align-native -j 4 \
 && install -m 0755 "$(find /opt/align-rr22/build -type f -name align-native -print -quit)" /usr/local/bin/align-native
COPY bench ./bench
ENTRYPOINT []
CMD ["python3", "-m", "bench.run", "--help"]
FROM native-build AS network
USER root
RUN apt-get update \
 && apt-get install -y --no-install-recommends iproute2 iputils-ping \
 && rm -rf /var/lib/apt/lists/*
CMD ["python3", "-m", "bench.network", "--help"]

FROM native-build AS experiment
