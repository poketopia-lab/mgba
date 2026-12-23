/* Copyright (c) 2026 Poketopia Lab
 *
 * Lightweight Windows XInput -> stdout binary pipe bridge for WSL2 mgba-poketopia.
 *
 * Supports Bluetooth XInput controllers (e.g. Xbox Wireless Controller / BIGBIG WON),
 * 2.4GHz XInput dongles, and USB wired XInput controllers without drivers, admin rights,
 * or firewall rules.
 *
 * Protocol: fixed 16-byte little-endian PoketopiaXInputPacket frames written to binary stdout
 * whenever gamepad state changes or every 250ms heartbeat. Exits cleanly as soon as stdin
 * reaches EOF or stdout pipe breaks so no zombie Windows processes remain.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PXI1_MAGIC 0x31495850u /* "PXI1" */

typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD dwUserIndex, XINPUT_STATE *pState);

#pragma pack(push, 1)
struct PoketopiaXInputPacket {
	uint32_t magic;
	uint8_t  slot;
	uint8_t  connected;
	uint16_t buttons;
	uint8_t  leftTrigger;
	uint8_t  rightTrigger;
	int16_t  thumbLX;
	int16_t  thumbLY;
	uint16_t reserved;
};
#pragma pack(pop)

static volatile LONG gQuit = 0;

static DWORD WINAPI StdinWatchThread(LPVOID unused) {
	(void) unused;
	HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
	if (hIn == INVALID_HANDLE_VALUE || hIn == NULL) {
		return 0;
	}
	char buf[64];
	DWORD nRead = 0;
	while (ReadFile(hIn, buf, sizeof(buf), &nRead, NULL) && nRead > 0) {
		/* Ignore any bytes sent by parent; EOF / broken pipe signals exit. */
	}
	InterlockedExchange(&gQuit, 1);
	return 0;
}

static PFN_XInputGetState LoadXInputGetState(void) {
	static const char *kDlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
	for (size_t i = 0; i < sizeof(kDlls) / sizeof(kDlls[0]); ++i) {
		HMODULE mod = LoadLibraryA(kDlls[i]);
		if (mod) {
			PFN_XInputGetState fn = (PFN_XInputGetState) (void *) GetProcAddress(mod, "XInputGetState");
			if (fn) {
				return fn;
			}
		}
	}
	return NULL;
}

static int WriteAllStdout(HANDLE hOut, const void *data, DWORD len) {
	const uint8_t *p = (const uint8_t *) data;
	DWORD total = 0;
	while (total < len) {
		DWORD written = 0;
		if (!WriteFile(hOut, p + total, len - total, &written, NULL) || written == 0) {
			return 0;
		}
		total += written;
	}
	return 1;
}

int main(int argc, char **argv) {
	int onceMode = (argc >= 2 && strcmp(argv[1], "--once") == 0);
	_setmode(_fileno(stdout), _O_BINARY);
	HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	if (hOut == INVALID_HANDLE_VALUE || hOut == NULL) {
		return 1;
	}

	PFN_XInputGetState pXInputGetState = LoadXInputGetState();
	if (!pXInputGetState) {
		return 2;
	}

	if (!onceMode) {
		HANDLE hThread = CreateThread(NULL, 0, StdinWatchThread, NULL, 0, NULL);
		if (hThread) {
			CloseHandle(hThread);
		}
	}

	struct PoketopiaXInputPacket prev;
	struct PoketopiaXInputPacket cur;
	memset(&prev, 0, sizeof(prev));
	int hasSent = 0;
	int activeSlot = -1;
	DWORD lastEmitTick = 0;
	DWORD lastScanTick = 0;

	while (InterlockedCompareExchange(&gQuit, 0, 0) == 0) {
		DWORD now = GetTickCount();
		memset(&cur, 0, sizeof(cur));
		cur.magic = PXI1_MAGIC;
		cur.slot = 0xFFu;
		cur.connected = 0;

		XINPUT_STATE st;
		if (activeSlot >= 0) {
			if (pXInputGetState((DWORD) activeSlot, &st) == ERROR_SUCCESS) {
				cur.slot = (uint8_t) activeSlot;
				cur.connected = 1;
				cur.buttons = st.Gamepad.wButtons;
				cur.leftTrigger = st.Gamepad.bLeftTrigger;
				cur.rightTrigger = st.Gamepad.bRightTrigger;
				cur.thumbLX = st.Gamepad.sThumbLX;
				cur.thumbLY = st.Gamepad.sThumbLY;
			} else {
				activeSlot = -1;
				lastScanTick = 0; /* Immediately allow rescan on next cycle */
			}
		}

		if (activeSlot < 0 && (!hasSent || (now - lastScanTick) >= 250u)) {
			lastScanTick = now;
			for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
				if (pXInputGetState(slot, &st) == ERROR_SUCCESS) {
					activeSlot = (int) slot;
					cur.slot = (uint8_t) slot;
					cur.connected = 1;
					cur.buttons = st.Gamepad.wButtons;
					cur.leftTrigger = st.Gamepad.bLeftTrigger;
					cur.rightTrigger = st.Gamepad.bRightTrigger;
					cur.thumbLX = st.Gamepad.sThumbLX;
					cur.thumbLY = st.Gamepad.sThumbLY;
					break;
				}
			}
		}

		if (!hasSent || memcmp(&cur, &prev, sizeof(cur)) != 0 || (now - lastEmitTick) >= 250u) {
			if (!WriteAllStdout(hOut, &cur, (DWORD) sizeof(cur))) {
				break;
			}
			prev = cur;
			hasSent = 1;
			lastEmitTick = now;
		}

		if (onceMode) {
			break;
		}

		Sleep(cur.connected ? 8u : 50u);
	}

	return 0;
}
