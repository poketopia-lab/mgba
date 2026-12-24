/* Copyright (c) 2026 Poketopia Lab
 *
 * Windows XInput -> WSL2 stdout pipe bridge reader for mgba-qt.
 */
#include "input/PoketopiaXInputBridge.h"

#include <mgba/internal/gba/input.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <cstring>

using namespace QGBA;

namespace {

constexpr uint32_t kPxi1Magic = 0x31495850u; /* "PXI1" */
constexpr int kPacketBytes = 16;

constexpr uint16_t kXInputDpadUp        = 0x0001u;
constexpr uint16_t kXInputDpadDown      = 0x0002u;
constexpr uint16_t kXInputDpadLeft      = 0x0004u;
constexpr uint16_t kXInputDpadRight     = 0x0008u;
constexpr uint16_t kXInputStart         = 0x0010u;
constexpr uint16_t kXInputBack          = 0x0020u;
constexpr uint16_t kXInputLeftThumb     = 0x0040u;
constexpr uint16_t kXInputLeftShoulder  = 0x0100u;
constexpr uint16_t kXInputRightShoulder = 0x0200u;
constexpr uint16_t kXInputA             = 0x1000u;
constexpr uint16_t kXInputB             = 0x2000u;
constexpr uint16_t kXInputX             = 0x4000u;
constexpr uint16_t kXInputY             = 0x8000u;

constexpr int16_t kStickThreshold = 12000;
constexpr uint8_t kTriggerThreshold = 64u;

uint16_t readLE16(const uint8_t* p) {
	return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLE32(const uint8_t* p) {
	return static_cast<uint32_t>(p[0])
		| (static_cast<uint32_t>(p[1]) << 8)
		| (static_cast<uint32_t>(p[2]) << 16)
		| (static_cast<uint32_t>(p[3]) << 24);
}

}

PoketopiaXInputBridge::PoketopiaXInputBridge(QObject* parent)
	: QObject(parent)
{
	QString exePath = resolveBridgePath();
	if (exePath.isEmpty()) {
		return;
	}

	connect(&m_proc, &QProcess::readyReadStandardOutput, this, &PoketopiaXInputBridge::onReadyRead);
	connect(&m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &PoketopiaXInputBridge::onProcessEnded);
	connect(&m_proc, &QProcess::errorOccurred, this, &PoketopiaXInputBridge::onProcessEnded);

	m_proc.setProcessChannelMode(QProcess::SeparateChannels);
	m_proc.start(exePath, QStringList());
}

PoketopiaXInputBridge::~PoketopiaXInputBridge() {
	m_activeMask.store(0, std::memory_order_relaxed);
	m_connected.store(false, std::memory_order_relaxed);
	if (m_proc.state() != QProcess::NotRunning) {
		m_proc.closeWriteChannel();
		if (!m_proc.waitForFinished(300)) {
			m_proc.kill();
			m_proc.waitForFinished(200);
		}
	}
}

QString PoketopiaXInputBridge::resolveBridgePath() {
	QByteArray env = qgetenv("POKE_XINPUT_BRIDGE");
	if (!env.isEmpty()) {
		QString val = QString::fromUtf8(env).trimmed();
		if (val.compare(QStringLiteral("0"), Qt::CaseInsensitive) == 0 ||
		    val.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0) {
			return {};
		}
		if (QFileInfo::exists(val)) {
			return val;
		}
		return {};
	}

#ifdef Q_OS_LINUX
	if (!QFileInfo::exists(QStringLiteral("/proc/sys/fs/binfmt_misc/WSLInterop"))) {
		return {};
	}
	QString appDir = QCoreApplication::applicationDirPath();
	const QString candidates[] = {
		QDir(appDir).filePath(QStringLiteral("../poketopia_xinput_bridge.exe")),
		QDir(appDir).filePath(QStringLiteral("poketopia_xinput_bridge.exe")),
	};
	for (const QString& cand : candidates) {
		QFileInfo fi(cand);
		if (fi.exists() && fi.isExecutable()) {
			return fi.canonicalFilePath();
		}
	}
#endif
	return {};
}

uint32_t PoketopiaXInputBridge::decodePacket(const uint8_t pkt[16], bool* outConnected) {
	uint8_t connected = pkt[5];
	*outConnected = (connected != 0);
	if (!connected) {
		return 0u;
	}

	uint16_t btns = readLE16(pkt + 6);
	uint8_t lt = pkt[8];
	uint8_t rt = pkt[9];
	int16_t lx = static_cast<int16_t>(readLE16(pkt + 10));
	int16_t ly = static_cast<int16_t>(readLE16(pkt + 12));

	uint32_t mask = 0u;
	if (btns & kXInputA)             mask |= (1u << GBA_KEY_A);
	if (btns & kXInputB)             mask |= (1u << GBA_KEY_B);
	if (btns & kXInputBack)          mask |= (1u << GBA_KEY_SELECT);
	if (btns & kXInputStart)         mask |= (1u << GBA_KEY_START);
	if ((btns & kXInputDpadRight) || lx >= kStickThreshold)  mask |= (1u << GBA_KEY_RIGHT);
	if ((btns & kXInputDpadLeft)  || lx <= -kStickThreshold) mask |= (1u << GBA_KEY_LEFT);
	if ((btns & kXInputDpadUp)    || ly >= kStickThreshold)  mask |= (1u << GBA_KEY_UP);
	if ((btns & kXInputDpadDown)  || ly <= -kStickThreshold) mask |= (1u << GBA_KEY_DOWN);
	if (btns & kXInputRightShoulder) mask |= (1u << GBA_KEY_R);
	if (btns & kXInputLeftShoulder)  mask |= (1u << GBA_KEY_L);

	/* Poketopia virtual extra buttons -> 0x04FFF808 bits 0..4 */
	if (btns & kXInputX)             mask |= (1u << 16);
	if (btns & kXInputY)             mask |= (1u << 17);
	if (lt >= kTriggerThreshold)     mask |= (1u << 18);
	if (rt >= kTriggerThreshold)     mask |= (1u << 19);
	if (btns & kXInputLeftThumb)     mask |= (1u << 20);
	return mask;
}

void PoketopiaXInputBridge::onReadyRead() {
	m_rxBuf.append(m_proc.readAllStandardOutput());
	while (m_rxBuf.size() >= kPacketBytes) {
		const uint8_t* raw = reinterpret_cast<const uint8_t*>(m_rxBuf.constData());
		if (readLE32(raw) != kPxi1Magic) {
			/* Re-sync stream to next "PXI1" header if stray bytes appeared. */
			int nextIdx = m_rxBuf.indexOf("PXI1", 1);
			if (nextIdx < 0) {
				m_rxBuf.remove(0, m_rxBuf.size() - 3);
				break;
			}
			m_rxBuf.remove(0, nextIdx);
			continue;
		}
		bool conn = false;
		uint32_t mask = decodePacket(raw, &conn);
		m_connected.store(conn, std::memory_order_relaxed);
		m_activeMask.store(mask, std::memory_order_relaxed);
		m_rxBuf.remove(0, kPacketBytes);
	}
}

void PoketopiaXInputBridge::onProcessEnded() {
	m_connected.store(false, std::memory_order_relaxed);
	m_activeMask.store(0, std::memory_order_relaxed);
}
