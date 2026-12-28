#!/usr/bin/env bash
# Launch WSLg mgba-poketopia with automatic worktree pairing, Windows XInput
# Bluetooth bridge resolution/probing, and rotated JSONL diagnostic play logs.
#
# Exit codes:
#   0  Success (--help / --list / --dry-run / background launch / normal exit)
#   1  Missing executable, ROM, or runtime failure
#   2  Invalid CLI arguments
set -euo pipefail

DEV_ROOT="${POKE_DEV_ROOT:-$HOME/dev}"
LOG_DIR="${POKE_WSL_LOG_DIR:-$HOME/.local/state/mgba-poketopia/logs}"
KEEP_LOGS=20
NO_LOG=0
DRY_RUN=0
BG_MODE=0
LIST_MODE=0
WT_NAME=""
MGBA_ARG=""
ROM_ARG=""
BRIDGE_ARG=""
EXTRA_ARGS=()

# Print CLI usage summary and exit 0.
usage() {
	cat <<'EOF'
Usage: launch-poketopia.sh [options] [rom.gba] [-- <mgba-qt args...>]

Options:
  -w, --wt <name>       Select paired worktrees mgba-poketopia-wt-<name> and
                        emerald-poketopia-wt-<name> (each falls back to main repo)
      --mgba <path>     Path to mgba-qt binary or mgba-poketopia* repo directory
      --rom <path>      Path to GBA ROM (default: paired or main pokeemerald.gba)
      --bridge <path>   Override POKE_XINPUT_BRIDGE (use "off" or "0" to disable)
      --log-dir <dir>   Directory for play-*.jsonl logs (default: ~/.local/state/mgba-poketopia/logs)
      --keep-logs <n>   Max play-*.jsonl files to retain (default: 20, 0 disables rotation)
      --no-log          Launch without setting POKE_PLAY_LOG_PATH
      --bg              Start mgba-qt in the background and return immediately
      --dry-run         Print resolved paths, XInput probe state, and command without launching
      --list            List detected mgba-poketopia / emerald-poketopia worktrees and recent logs
  -h, --help            Show this help message
EOF
}

# Resolve an executable mgba-qt path from either a binary path or a repo root.
# Args: $1 = path to mgba-qt binary or repo directory
# Returns: prints resolved path on stdout, exit 0 if executable found else 1.
resolve_mgba_from_path() {
	local input="$1"
	if [[ -f "$input" && -x "$input" ]]; then
		printf '%s\n' "$input"
		return 0
	fi
	if [[ -x "$input/build/qt/mgba-qt" ]]; then
		printf '%s\n' "$input/build/qt/mgba-qt"
		return 0
	fi
	return 1
}

# Detect worktree suffix when invoked from inside a *-wt-<name> directory.
# Args: $1 = current working directory
# Returns: prints "<name>" if inside mgba-poketopia-wt-<name> or emerald-poketopia-wt-<name>, else empty.
detect_cwd_wt_name() {
	local cwd="$1"
	local rel
	# Match directories directly under DEV_ROOT so unrelated folders are ignored
	case "$cwd" in
		"$DEV_ROOT"/mgba-poketopia-wt-*)
			rel="${cwd#"$DEV_ROOT"/mgba-poketopia-wt-}"
			printf '%s\n' "${rel%%/*}"
			;;
		"$DEV_ROOT"/emerald-poketopia-wt-*)
			rel="${cwd#"$DEV_ROOT"/emerald-poketopia-wt-}"
			printf '%s\n' "${rel%%/*}"
			;;
		*)
			printf '\n'
			;;
	esac
}

# Locate poketopia_xinput_bridge.exe using the same priority order as C++ PoketopiaXInputBridge.
# Args: $1 = resolved mgba-qt binary path, $2 = explicit bridge override (may be empty)
# Returns: prints resolved exe path (or empty when disabled/unavailable).
resolve_bridge_exe() {
	local mgba_bin="$1"
	local override="$2"
	local app_dir

	# Explicit override (CLI --bridge or inherited POKE_XINPUT_BRIDGE) takes precedence
	if [[ -n "$override" ]]; then
		case "${override,,}" in
			0|off)
				printf '\n'
				return 0
				;;
		esac
		if [[ -e "$override" ]]; then
			printf '%s\n' "$override"
			return 0
		fi
		echo "Error: POKE_XINPUT_BRIDGE path not found: $override" >&2
		return 1
	fi

	# Auto-discovery only applies under WSL2 interop
	if [[ ! -e /proc/sys/fs/binfmt_misc/WSLInterop && ! -e /proc/sys/fs/binfmt_misc/WSLInterop-late ]]; then
		printf '\n'
		return 0
	fi

	app_dir="$(cd "$(dirname "$mgba_bin")" && pwd)"
	local candidates=(
		"$app_dir/../poketopia_xinput_bridge.exe"
		"$app_dir/poketopia_xinput_bridge.exe"
		"$DEV_ROOT/mgba-poketopia/build/poketopia_xinput_bridge.exe"
		"$HOME/.local/libexec/poketopia_xinput_bridge.exe"
		"$HOME/.local/bin/poketopia_xinput_bridge.exe"
	)
	local cand
	for cand in "${candidates[@]}"; do
		if [[ -f "$cand" && -x "$cand" ]]; then
			readlink -f "$cand"
			return 0
		fi
	done

	# No bridge executable found; mgba-qt still launches with keyboard input
	printf '\n'
	return 0
}

# Probe Windows XInput state via `poketopia_xinput_bridge.exe --once` (16-byte PXI1 frame).
# Args: $1 = path to poketopia_xinput_bridge.exe
# Output: prints a single human-readable status string on stdout (never fails the launch).
probe_xinput_status() {
	local bridge_exe="$1"
	local hex magic slot connected
	# Read first 6 bytes: 4-byte magic ("PXI1" = 50584931) + slot + connected
	if ! hex="$("$bridge_exe" --once 2>/dev/null | od -An -tx1 -N6 | tr -d ' \n')"; then
		printf 'probe-failed\n'
		return 0
	fi
	if [[ "${#hex}" -lt 12 ]]; then
		printf 'probe-empty\n'
		return 0
	fi
	magic="${hex:0:8}"
	slot="${hex:8:2}"
	connected="${hex:10:2}"
	if [[ "$magic" != "50584931" ]]; then
		printf 'unexpected-header(%s)\n' "$magic"
		return 0
	fi
	if [[ "$connected" == "01" ]]; then
		printf 'connected (slot=0x%s)\n' "$slot"
	else
		printf 'disconnected (waiting for XInput controller)\n'
	fi
}

# Rotate oldest play-*.jsonl logs so at most (KEEP_LOGS - 1) remain before a new session.
# Args: $1 = log directory, $2 = max files to retain
prune_old_logs() {
	local dir="$1"
	local keep="$2"
	if [[ "$keep" -le 0 ]]; then
		return 0
	fi
	local -a files=()
	local f
	# Sort by mtime descending via ls -1t on null-free play-*.jsonl names
	while IFS= read -r f; do
		[[ -n "$f" ]] && files+=("$f")
	done < <(find "$dir" -maxdepth 1 -type f -name 'play-*.jsonl' -printf '%T@ %p\n' 2>/dev/null | sort -rn | cut -d' ' -f2-)

	local count="${#files[@]}"
	if [[ "$count" -ge "$keep" ]]; then
		local i
		for (( i = keep - 1; i < count; ++i )); do
			rm -f "${files[$i]}"
		done
	fi
}

# List available worktrees and recent WSL play logs.
list_environment() {
	local d
	echo "mGBA worktrees ($DEV_ROOT/mgba-poketopia*):"
	for d in "$DEV_ROOT"/mgba-poketopia*; do
		[[ -d "$d" ]] || continue
		if [[ -x "$d/build/qt/mgba-qt" ]]; then
			printf '  [built]   %s\n' "$d"
		else
			printf '  [unbuilt] %s\n' "$d"
		fi
	done

	echo "ROM worktrees ($DEV_ROOT/emerald-poketopia*):"
	for d in "$DEV_ROOT"/emerald-poketopia*; do
		[[ -d "$d" ]] || continue
		if [[ -f "$d/pokeemerald.gba" ]]; then
			printf '  [rom]     %s/pokeemerald.gba\n' "$d"
		else
			printf '  [no-rom]  %s\n' "$d"
		fi
	done

	echo "Recent WSL play logs ($LOG_DIR):"
	if [[ -d "$LOG_DIR" ]]; then
		local logs
		logs="$(find "$LOG_DIR" -maxdepth 1 -type f -name 'play-*.jsonl' -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -n 5 | cut -d' ' -f2- || true)"
		if [[ -n "$logs" ]]; then
			printf '%s\n' "$logs" | sed 's/^/  /'
		else
			echo "  (none)"
		fi
	else
		echo "  (directory not created yet)"
	fi
}

# Parse CLI flags and positional ROM path.
while [[ $# -gt 0 ]]; do
	case "$1" in
		-w|--wt)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			WT_NAME="$2"
			shift 2
			;;
		--mgba)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			MGBA_ARG="$2"
			shift 2
			;;
		--rom)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			ROM_ARG="$2"
			shift 2
			;;
		--bridge)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			BRIDGE_ARG="$2"
			shift 2
			;;
		--log-dir)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			LOG_DIR="$2"
			shift 2
			;;
		--keep-logs)
			[[ $# -ge 2 ]] || { echo "Error: $1 requires a value" >&2; exit 2; }
			if [[ ! "$2" =~ ^[0-9]+$ ]]; then
				echo "Error: --keep-logs must be a non-negative integer" >&2
				exit 2
			fi
			KEEP_LOGS="$2"
			shift 2
			;;
		--no-log)
			NO_LOG=1
			shift
			;;
		--bg)
			BG_MODE=1
			shift
			;;
		--dry-run)
			DRY_RUN=1
			shift
			;;
		--list)
			LIST_MODE=1
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		--)
			shift
			EXTRA_ARGS+=("$@")
			break
			;;
		-*)
			echo "Error: unknown option: $1" >&2
			usage >&2
			exit 2
			;;
		*)
			if [[ -n "$ROM_ARG" ]]; then
				echo "Error: unexpected extra argument: $1 (pass mgba-qt args after --)" >&2
				exit 2
			fi
			ROM_ARG="$1"
			shift
			;;
	esac
done

if [[ "$LIST_MODE" -eq 1 ]]; then
	list_environment
	exit 0
fi

# Auto-detect active worktree suffix from current directory if --wt was not supplied.
if [[ -z "$WT_NAME" ]]; then
	WT_NAME="$(detect_cwd_wt_name "$PWD")"
fi

# Resolve mgba-qt binary.
MGBA_BIN=""
if [[ -n "$MGBA_ARG" ]]; then
	if ! MGBA_BIN="$(resolve_mgba_from_path "$MGBA_ARG")"; then
		echo "Error: mgba-qt binary not found at: $MGBA_ARG" >&2
		exit 1
	fi
elif [[ -n "$WT_NAME" && -x "$DEV_ROOT/mgba-poketopia-wt-$WT_NAME/build/qt/mgba-qt" ]]; then
	MGBA_BIN="$DEV_ROOT/mgba-poketopia-wt-$WT_NAME/build/qt/mgba-qt"
elif [[ -x "$DEV_ROOT/mgba-poketopia/build/qt/mgba-qt" ]]; then
	MGBA_BIN="$DEV_ROOT/mgba-poketopia/build/qt/mgba-qt"
else
	echo "Error: mgba-qt binary not found under $DEV_ROOT/mgba-poketopia*" >&2
	exit 1
fi

# Resolve GBA ROM path.
ROM_PATH=""
if [[ -n "$ROM_ARG" ]]; then
	ROM_PATH="$ROM_ARG"
elif [[ -n "$WT_NAME" && -f "$DEV_ROOT/emerald-poketopia-wt-$WT_NAME/pokeemerald.gba" ]]; then
	ROM_PATH="$DEV_ROOT/emerald-poketopia-wt-$WT_NAME/pokeemerald.gba"
elif [[ -f "$DEV_ROOT/emerald-poketopia/pokeemerald.gba" ]]; then
	ROM_PATH="$DEV_ROOT/emerald-poketopia/pokeemerald.gba"
else
	echo "Error: pokeemerald.gba not found under $DEV_ROOT/emerald-poketopia*" >&2
	exit 1
fi

if [[ ! -f "$ROM_PATH" ]]; then
	echo "Error: ROM file not found: $ROM_PATH" >&2
	exit 1
fi

# Resolve Windows XInput bridge helper (CLI --bridge > inherited env > auto-discovery).
EFFECTIVE_BRIDGE_OVERRIDE="${BRIDGE_ARG:-${POKE_XINPUT_BRIDGE:-}}"
BRIDGE_EXE="$(resolve_bridge_exe "$MGBA_BIN" "$EFFECTIVE_BRIDGE_OVERRIDE")"
BRIDGE_STATUS="disabled"
if [[ -n "$BRIDGE_EXE" ]]; then
	BRIDGE_STATUS="$(probe_xinput_status "$BRIDGE_EXE")"
elif [[ -z "$EFFECTIVE_BRIDGE_OVERRIDE" ]]; then
	BRIDGE_STATUS="not-found"
fi

# Prepare per-session JSONL diagnostic log path unless --no-log is set.
PLAY_LOG_FILE=""
if [[ "$NO_LOG" -eq 0 ]]; then
	STAMP="$(date +%Y%m%d-%H%M%S)"
	PLAY_LOG_FILE="$LOG_DIR/play-$STAMP.jsonl"
	if [[ "$DRY_RUN" -eq 0 ]]; then
		mkdir -p "$LOG_DIR"
		prune_old_logs "$LOG_DIR" "$KEEP_LOGS"
	fi
fi

export DISPLAY="${DISPLAY:-:0}"

echo "mGBA   : $MGBA_BIN"
echo "ROM    : $ROM_PATH"
echo "Bridge : ${BRIDGE_EXE:-none} ($BRIDGE_STATUS)"
echo "Log    : ${PLAY_LOG_FILE:-disabled}"
echo "DISPLAY: $DISPLAY"

if [[ "$DRY_RUN" -eq 1 ]]; then
	printf 'Command:'
	if [[ -n "$BRIDGE_EXE" ]]; then
		printf ' POKE_XINPUT_BRIDGE=%q' "$BRIDGE_EXE"
	elif [[ -n "$BRIDGE_ARG" ]]; then
		printf ' POKE_XINPUT_BRIDGE=%q' "$BRIDGE_ARG"
	fi
	if [[ -n "$PLAY_LOG_FILE" ]]; then
		printf ' POKE_PLAY_LOG_PATH=%q' "$PLAY_LOG_FILE"
	fi
	printf ' %q %q' "$MGBA_BIN" "$ROM_PATH"
	if [[ "${#EXTRA_ARGS[@]}" -gt 0 ]]; then
		printf ' %q' "${EXTRA_ARGS[@]}"
	fi
	printf '\n'
	exit 0
fi

# Export bridge and play log variables for the child mgba-qt process.
if [[ -n "$BRIDGE_EXE" ]]; then
	export POKE_XINPUT_BRIDGE="$BRIDGE_EXE"
elif [[ -n "$BRIDGE_ARG" ]]; then
	export POKE_XINPUT_BRIDGE="$BRIDGE_ARG"
fi

if [[ -n "$PLAY_LOG_FILE" ]]; then
	export POKE_PLAY_LOG_PATH="$PLAY_LOG_FILE"
else
	unset POKE_PLAY_LOG_PATH
fi

if [[ "$BG_MODE" -eq 1 ]]; then
	nohup "$MGBA_BIN" "$ROM_PATH" "${EXTRA_ARGS[@]}" >/dev/null 2>&1 &
	echo "Started mgba-qt in background (PID $!)"
	exit 0
fi

# Replace shell with mgba-qt so SIGINT/SIGTERM propagates directly and exits the bridge cleanly.
exec "$MGBA_BIN" "$ROM_PATH" "${EXTRA_ARGS[@]}"
