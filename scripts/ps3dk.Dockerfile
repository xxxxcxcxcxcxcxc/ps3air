FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
RUN apt-get update -qq \
    && apt-get install -qy --no-install-recommends make libssl3t64 python3 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
ENTRYPOINT ["make"]
