#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
project=$(pwd -P)
release=v0.33.0
release_url="https://github.com/FirebirdTA01/PS3DK/releases/download/$release"
cache="${XDG_CACHE_HOME:-"$HOME/.cache"}/ps3air/$release-linux-x86_64"
sdk="$cache/ps3dev"
image=ps3air-ps3dk:$release-python

docker_cmd()
{
    if [ -n "${PS3AIR_DOCKER_CONTEXT:-}" ]; then
        docker --context "$PS3AIR_DOCKER_CONTEXT" "$@"
    else
        docker "$@"
    fi
}

download()
{
    filename=$1
    expected=$2
    curl --fail --location --silent --show-error --retry 3 \
        "$release_url/$filename" -o "$stage/$filename"
    if command -v sha256sum >/dev/null 2>&1; then
        digest=$(sha256sum "$stage/$filename")
    else
        digest=$(shasum -a 256 "$stage/$filename")
    fi
    if [ "${digest%% *}" != "$expected" ]; then
        echo "SHA-256 mismatch for $filename" >&2
        exit 1
    fi
}

docker_cmd info --format '{{.ServerVersion}}' >/dev/null
if ! docker_cmd image inspect "$image" >/dev/null 2>&1; then
    docker_cmd build --platform linux/amd64 --tag "$image" \
        --file scripts/ps3dk.Dockerfile scripts
fi

if [ ! -d "$sdk" ]; then
    mkdir -p "$cache"
    if ! mkdir "$cache/install.lock"; then
        echo "SDK installation is already in progress at $cache" >&2
        exit 1
    fi
    stage=$(mktemp -d "$cache/install.XXXXXX")
    trap 'rm -rf "$stage"; rmdir "$cache/install.lock"' EXIT
    trap 'exit 1' HUP INT TERM
    if [ ! -d "$sdk" ]; then
        compiler=ps3dev-ppu.tar.xz
        tools_bundle=ps3-sdk-tools-$release-linux-x86_64
        target_bundle=ps3-sdk-$release-windows-x86_64
        echo "Preparing PS3DK $release (about 730 MiB of downloads)"
        download "$compiler" 6433f5aaa4151a51bab7fce7d916841d442062890390652143260157c80d2836
        download "$tools_bundle.tar.xz" cd9b58a4f436d33910e8851553abf4d88c8b8e84ad3bf2d054432c85c96fc0b5
        download "$target_bundle.zip" 724368afe0b4f1f519bc519489c80b38739bd366ece136e57775c06bcbac9148

        tar -xJf "$stage/$compiler" -C "$stage"
        tar -xJf "$stage/$tools_bundle.tar.xz" -C "$stage"
        # The complete Windows release also contains the host-independent PPU
        # headers, PRX runtime and stub archives. No Windows binaries are used.
        unzip -q "$stage/$target_bundle.zip" "$target_bundle/ppu/include/*" \
            "$target_bundle/ppu/lib/*" -d "$stage"
        mv "$stage/$tools_bundle/bin" "$stage/ps3dev/bin"
        mv "$stage/$target_bundle" "$stage/ps3dev/ps3dk"
        mv "$stage/ps3dev" "$sdk"
    fi
    rm -rf "$stage"
    rmdir "$cache/install.lock"
    trap - EXIT HUP INT TERM
fi

if [ "$#" -eq 0 ]; then
    set -- check-ps3
fi
docker_cmd run --rm --platform linux/amd64 --user "$(id -u):$(id -g)" \
    --volume "$project:/work" --volume "$sdk:/opt/ps3dev:ro" "$image" "$@"
