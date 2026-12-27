#!/bin/sh
# Runs the lcs.exe of the current folder through Proton. Give each run its own PREFIX: two games cannot share one.
#   PREFIX  Proton's folder for this run (default ~/.cache/lcs-proton)      LOG  the game's output (default lcs-proton.log)
#   PROTON  the proton script (default: proton-cachyos-slr)
export STEAM_COMPAT_DATA_PATH="${PREFIX:-$HOME/.cache/lcs-proton}" STEAM_COMPAT_CLIENT_INSTALL_PATH="$HOME/.local/share/Steam"
export SteamAppId=0 SteamGameId=0 UMU_ID=umu-default
mkdir -p "$STEAM_COMPAT_DATA_PATH"
# through cmd.exe: Proton drops what the game prints
exec python3 "${PROTON:-/usr/share/steam/compatibilitytools.d/proton-cachyos-slr/proton}" waitforexitandrun cmd.exe /c "lcs.exe $* > ${LOG:-lcs-proton.log} 2>&1"
