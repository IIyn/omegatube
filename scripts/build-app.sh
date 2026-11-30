#!/usr/bin/env bash
# Builds the .tpk (core + C# shell) and re-signs it with the Samsung certificate profile.
set -euo pipefail
cd "$(dirname "$0")/.."

PROFILE="${TIZEN_PROFILE:-omegatube}"
TIZEN="${TIZEN_STUDIO:-$HOME/tizen-studio}/tools/ide/bin/tizen"

# Single version source: VERSION -> manifest (the core embeds it at compile time).
VERSION=$(head -n1 VERSION)
# (" version=" with a leading space, so api-version is left alone)
sed -i -E "/<manifest /s/ version=\"[^\"]*\"/ version=\"$VERSION\"/" app/OmegaTube/tizen-manifest.xml

# Dev builds: OMEGA_DEV_LOG=host:port mirrors the core log to scripts/serve-test-media.sh;
# OMEGA_DEV_PLUGINS=http://host:port/index.json lists local plugins as official ones (tools/plugin-index/serve_dev.py).
# Never set them for a release build (res/dev.json is git-ignored).
DEV_JSON=app/OmegaTube/res/dev.json
rm -f "$DEV_JSON"
if [ -n "${OMEGA_DEV_LOG:-}${OMEGA_DEV_PLUGINS:-}" ]; then
  mkdir -p "$(dirname "$DEV_JSON")"
  DEV_FIELDS=()
  if [ -n "${OMEGA_DEV_LOG:-}" ]; then
    DEV_FIELDS+=("\"logHost\": \"${OMEGA_DEV_LOG%:*}\", \"logPort\": ${OMEGA_DEV_LOG##*:}")
    echo "dev log -> $OMEGA_DEV_LOG"
  fi
  if [ -n "${OMEGA_DEV_PLUGINS:-}" ]; then
    DEV_FIELDS+=("\"pluginIndex\": \"$OMEGA_DEV_PLUGINS\"")
    echo "dev plugins -> $OMEGA_DEV_PLUGINS"
  fi
  (IFS=,; printf '{%s}\n' "${DEV_FIELDS[*]}") > "$DEV_JSON"
fi

scripts/build-core.sh
rm -rf app/OmegaTube/bin/Release
dotnet build app/OmegaTube/OmegaTube.csproj -c Release

TPK=$(find app/OmegaTube/bin/Release -name '*.tpk' | head -n1)
# OMEGA_NO_SIGN=1 (CI): keep the SDK's test signature, users re-sign for their TV (scripts/install-tv.sh).
if [ -z "${OMEGA_NO_SIGN:-}" ]; then
  "$TIZEN" package -t tpk -s "$PROFILE" -- "$TPK"
fi
echo "-> $TPK"
