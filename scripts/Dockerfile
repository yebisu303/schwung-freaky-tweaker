# Dockerfile — aarch64 クロスビルド用のイメージ
#
# 毎回 apt-get すると数十秒かかるので、一度イメージを作っておく。
#
# 作成 (初回のみ):
#   docker build --platform linux/amd64 -t freakytweaker-build -f scripts/Dockerfile .
#
# 以後は deploy.ps1 の $UseCachedImage = $true にするか、手動で:
#   docker run --rm --platform linux/amd64 -v "${PWD}:/work" -w /work freakytweaker-build \
#       sh -c "CROSS_PREFIX=aarch64-linux-gnu- ./scripts/build.sh"

FROM debian:bookworm
RUN apt-get update -qq && \
    apt-get install -y -qq gcc-aarch64-linux-gnu file nodejs && \
    rm -rf /var/lib/apt/lists/*
WORKDIR /work
