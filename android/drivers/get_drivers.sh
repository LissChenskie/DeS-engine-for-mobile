#!/usr/bin/env bash
# The PanVK packages of drivers/README.md, by exact version and SHA-256, into the folder given (the APK's assets).
# A package that cannot be downloaded is left out: the launcher shows only what is there.
set -u
out=${1:?usage: get_drivers.sh <assets folder>}
cache=${DES_DRIVER_CACHE:-$(cd "$(dirname "$0")" && pwd)/cache}
mkdir -p "$out" "$cache"
get() {   # id sha256 url
  local f=$cache/$1-${2:0:12}.zip
  if [ ! -f "$f" ]; then
    curl -fsSL --retry 2 -m 180 "$3" -o "$f.part" || { echo "driver $1: download failed, left out" >&2; rm -f "$f.part" "$out/$1.zip"; return; }
    [ "$(sha256sum "$f.part" | cut -c1-64)" = "$2" ] || { echo "driver $1: wrong checksum, left out" >&2; rm -f "$f.part" "$out/$1.zip"; return; }
    mv "$f.part" "$f"
  fi
  cmp -s "$f" "$out/$1.zip" || cp "$f" "$out/$1.zip"
}
get a51 346d68adc80ed64e47489dfbff9341ccebcdeba0144bd10c52563e9116ad6417 \
  https://github.com/soulexit/panvk-exynos9611/releases/download/v0.08/panvk-g72-exynos9611-0.08.zip
get soulexit 71613fec59e5d2c857d88302113d467965943d7bfd822118acfb4275b1114961 \
  https://github.com/soulexit/panvk-bifrost-soulexit/releases/download/v1.0.004/soulexit-panvk-1.0.004.zip
get jim fb2ddaa2456988e458fc39ece5ede507729c22f138477f481e185d38596b8dc3 \
  https://github.com/JimVulkan/mali-panvk/releases/download/v1.7.0/mali-panvk-27.0.0-devel-r11.zip
rm -f "$out/zenith.zip"      # zenithblue 27.0.0: starts without an error, but the level stays black on the A51
exit 0
