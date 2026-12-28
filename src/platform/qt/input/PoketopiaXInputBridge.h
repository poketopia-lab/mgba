/* Copyright (c) 2026 Poketopia Lab
 *
 * Non-blocking QProcess reader for the Windows XInput pipe bridge under WSL2.
 * Receives 16-byte PXI1 binary packets from poketopia_xinput_bridge.exe and
 * exposes a lock-free 32-bit key mask (GBA bits 0..9 + Poketopia virtual keys
 * bits 16..19 -> 0x04FFF808) for InputController::pollEvents().
 */
#pragma once

#include <QByteArray>
#include <QObject>
#include <QProcess>

#include <atomic>
#include <cstdint>

namespace QGBA {

class PoketopiaXInputBridge : public QObject {
Q_OBJECT

public:
	explicit PoketopiaXInputBridge(QObject* parent = nullptr);
	~PoketopiaXInputBridge() override;

	uint32_t activeKeys() const { return m_activeMask.load(std::memory_order_relaxed); }
	bool isConnected() const { return m_connected.load(std::memory_order_relaxed); }
	bool isRunning() const { return m_proc.state() == QProcess::Running; }

	/*
	 * Resolve poketopia_xinput_bridge.exe using explicit inputs (for unit tests
	 * and runtime path discovery).
	 *
	 * Search order:
	 *   1. envOverride ("POKE_XINPUT_BRIDGE"): "0"/"off" disables; any other
	 *      non-empty value is checked as an explicit path without fallback.
	 *   2. wslInteropAvailable guard: returns empty when false.
	 *   3. Local build paths: <appDir>/../poketopia_xinput_bridge.exe,
	 *      <appDir>/poketopia_xinput_bridge.exe.
	 *   4. Linked git worktree main repository: <mainRepo>/build/poketopia_xinput_bridge.exe.
	 *   5. User-local shared paths: <homeDir>/.local/libexec/ and <homeDir>/.local/bin/.
	 *
	 * Returns an empty QString if disabled or no executable candidate is found.
	 */
	static QString resolveBridgePathFor(
		const QString& appDir,
		const QString& envOverride,
		const QString& homeDir,
		bool wslInteropAvailable);

	/*
	 * Decode a 16-byte PXI1 packet into a 32-bit key mask (GBA bits 0..9 +
	 * Poketopia virtual keys bits 16..20).
	 *
	 * Face buttons follow Nintendo/GBA physical positions rather than Xbox labels:
	 *   East  (XInput B) -> GBA_KEY_A
	 *   South (XInput A) -> GBA_KEY_B
	 *   North (XInput Y) -> virtual X (bit 16)
	 *   West  (XInput X) -> virtual Y (bit 17)
	 *
	 * Precondition: pkt points to 16 valid bytes; outConnected is non-null.
	 * Returns 0 and sets *outConnected = false when the controller is disconnected.
	 */
	static uint32_t decodePacket(const uint8_t pkt[16], bool* outConnected);

private slots:
	void onReadyRead();
	void onProcessEnded();

private:
	static QString resolveBridgePath();

	QProcess m_proc;
	QByteArray m_rxBuf;
	std::atomic<uint32_t> m_activeMask{0};
	std::atomic<bool> m_connected{false};
};

}
