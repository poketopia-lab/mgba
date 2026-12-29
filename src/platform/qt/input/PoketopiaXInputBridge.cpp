/* Copyright (c) 2026 Poketopia Lab
 *
 * Windows XInput -> WSL2 stdout pipe bridge reader for mgba-qt.
 */
#include "input/PoketopiaXInputBridge.h"

#include <mgba/internal/gba/input.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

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
constexpr uint16_t kXInputRightThumb    = 0x0080u;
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

/*
 * Return the canonical path of candidatePath when it points to an existing
 * executable regular file; otherwise return an empty QString.
 */
QString findExecutableCandidate(const QString& candidatePath) {
	if (candidatePath.isEmpty()) {
		return {};
	}
	QFileInfo fi(candidatePath);
	// Reject missing entries, directories, and non-executable files
	if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) {
		return {};
	}
	// Canonicalize symlinks/relative segments so QProcess starts a stable path
	QString canonical = fi.canonicalFilePath();
	return canonical.isEmpty() ? fi.absoluteFilePath() : canonical;
}

/*
 * Read the first non-empty trimmed line from a small git metadata file.
 * Returns an empty QString if the file cannot be opened or is empty.
 */
QString readFirstTrimmedLine(const QString& filePath) {
	QFile file(filePath);
	// Missing or unreadable metadata fails closed without falling back to external tools
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
		return {};
	}
	QTextStream in(&file);
	while (!in.atEnd()) {
		QString line = in.readLine().trimmed();
		if (!line.isEmpty()) {
			return line;
		}
	}
	return {};
}

/*
 * When startDir lies inside a linked `git worktree`, resolve the main
 * repository root via `.git` (`gitdir: ...`) and `<gitdir>/commondir`.
 *
 * Precondition: startDir is a directory path (usually mgba-qt's applicationDirPath).
 * Returns an empty QString if startDir is not inside a linked worktree or metadata
 * cannot be parsed safely.
 */
QString resolveWorktreeMainRepoRoot(const QString& startDir) {
	if (startDir.isEmpty()) {
		return {};
	}
	QDir dir(startDir);
	// Stop immediately if startDir does not exist on disk
	if (!dir.exists()) {
		return {};
	}

	constexpr int kMaxAscendDepth = 8;
	for (int depth = 0; depth < kMaxAscendDepth; ++depth) {
		QFileInfo dotGit(dir.filePath(QStringLiteral(".git")));
		// A normal `.git` directory marks the repository boundary; do not walk past it
		if (dotGit.exists() && dotGit.isDir()) {
			return {};
		}
		if (dotGit.exists() && dotGit.isFile()) {
			// Linked worktrees store `gitdir: <path>` inside a regular `.git` file
			QString line = readFirstTrimmedLine(dotGit.filePath());
			const QString prefix = QStringLiteral("gitdir:");
			if (!line.startsWith(prefix, Qt::CaseInsensitive)) {
				return {};
			}
			QString gitDirRaw = line.mid(prefix.size()).trimmed();
			if (gitDirRaw.isEmpty()) {
				return {};
			}
			QString gitDirPath = QDir::isRelativePath(gitDirRaw)
				? QDir::cleanPath(dir.filePath(gitDirRaw))
				: QDir::cleanPath(gitDirRaw);

			// `commondir` points from `.git/worktrees/<name>` back to the shared `.git` directory
			QString commonRel = readFirstTrimmedLine(QDir(gitDirPath).filePath(QStringLiteral("commondir")));
			if (commonRel.isEmpty()) {
				return {};
			}
			QString commonGitDir = QDir::isRelativePath(commonRel)
				? QDir::cleanPath(QDir(gitDirPath).filePath(commonRel))
				: QDir::cleanPath(commonRel);

			QFileInfo commonInfo(commonGitDir);
			// Require a standard `.git` directory so bare repositories are not traversed upward
			if (!commonInfo.exists() || !commonInfo.isDir() || commonInfo.fileName() != QStringLiteral(".git")) {
				return {};
			}
			QDir mainRepoDir(commonInfo.canonicalFilePath());
			if (!mainRepoDir.cdUp()) {
				return {};
			}
			// Main repository root resolved from linked worktree metadata
			return mainRepoDir.absolutePath();
		}
		if (!dir.cdUp()) {
			break;
		}
	}
	return {};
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

QString PoketopiaXInputBridge::resolveBridgePathFor(
	const QString& appDir,
	const QString& envOverride,
	const QString& homeDir,
	bool wslInteropAvailable)
{
	QString val = envOverride.trimmed();
	// Explicit override wins over auto-discovery; invalid paths fail closed instead of falling back
	if (!val.isEmpty()) {
		if (val.compare(QStringLiteral("0"), Qt::CaseInsensitive) == 0 ||
		    val.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0) {
			return {};
		}
		if (QFileInfo::exists(val)) {
			return val;
		}
		return {};
	}

	// Auto-discovery only runs under WSL2 binfmt_misc interop
	if (!wslInteropAvailable) {
		return {};
	}

	// 1. Local build directory candidates next to the running mgba-qt binary
	if (!appDir.isEmpty()) {
		const QString localCandidates[] = {
			QDir(appDir).filePath(QStringLiteral("../poketopia_xinput_bridge.exe")),
			QDir(appDir).filePath(QStringLiteral("poketopia_xinput_bridge.exe")),
		};
		for (const QString& cand : localCandidates) {
			QString resolved = findExecutableCandidate(cand);
			if (!resolved.isEmpty()) {
				return resolved;
			}
		}

		// 2. Git linked-worktree fallback to the main repository's build output
		QString mainRepoRoot = resolveWorktreeMainRepoRoot(appDir);
		if (!mainRepoRoot.isEmpty()) {
			QString resolved = findExecutableCandidate(
				QDir(mainRepoRoot).filePath(QStringLiteral("build/poketopia_xinput_bridge.exe")));
			if (!resolved.isEmpty()) {
				return resolved;
			}
		}
	}

	// 3. User-local shared install for standalone builds or clones without a local helper build
	if (!homeDir.isEmpty()) {
		const QString userCandidates[] = {
			QDir(homeDir).filePath(QStringLiteral(".local/libexec/poketopia_xinput_bridge.exe")),
			QDir(homeDir).filePath(QStringLiteral(".local/bin/poketopia_xinput_bridge.exe")),
		};
		for (const QString& cand : userCandidates) {
			QString resolved = findExecutableCandidate(cand);
			if (!resolved.isEmpty()) {
				return resolved;
			}
		}
	}

	// No valid helper executable found in any search tier
	return {};
}

QString PoketopiaXInputBridge::resolveBridgePath() {
	QByteArray env = qgetenv("POKE_XINPUT_BRIDGE");
	QString envOverride = env.isEmpty() ? QString() : QString::fromUtf8(env);

#ifdef Q_OS_LINUX
	// WSL2 registers either WSLInterop or WSLInterop-late depending on systemd/binfmt order
	bool hasWslInterop =
		QFileInfo::exists(QStringLiteral("/proc/sys/fs/binfmt_misc/WSLInterop")) ||
		QFileInfo::exists(QStringLiteral("/proc/sys/fs/binfmt_misc/WSLInterop-late"));
	return resolveBridgePathFor(
		QCoreApplication::applicationDirPath(),
		envOverride,
		QDir::homePath(),
		hasWslInterop);
#else
	return resolveBridgePathFor(QString(), envOverride, QString(), false);
#endif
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
	// Map Xbox face buttons by Nintendo/GBA physical position (East=A, South=B)
	if (btns & kXInputB)             mask |= (1u << GBA_KEY_A);
	if (btns & kXInputA)             mask |= (1u << GBA_KEY_B);
	if (btns & kXInputBack)          mask |= (1u << GBA_KEY_SELECT);
	if (btns & kXInputStart)         mask |= (1u << GBA_KEY_START);
	if ((btns & kXInputDpadRight) || lx >= kStickThreshold)  mask |= (1u << GBA_KEY_RIGHT);
	if ((btns & kXInputDpadLeft)  || lx <= -kStickThreshold) mask |= (1u << GBA_KEY_LEFT);
	if ((btns & kXInputDpadUp)    || ly >= kStickThreshold)  mask |= (1u << GBA_KEY_UP);
	if ((btns & kXInputDpadDown)  || ly <= -kStickThreshold) mask |= (1u << GBA_KEY_DOWN);
	if (btns & kXInputRightShoulder) mask |= (1u << GBA_KEY_R);
	if (btns & kXInputLeftShoulder)  mask |= (1u << GBA_KEY_L);

	// Poketopia virtual extra buttons -> 0x04FFF808 bits 0..4 (North=X, West=Y)
	if (btns & kXInputY)             mask |= (1u << 16);
	if (btns & kXInputX)             mask |= (1u << 17);
	if (lt >= kTriggerThreshold)     mask |= (1u << 18);
	if (rt >= kTriggerThreshold)     mask |= (1u << 19);
	if (btns & kXInputLeftThumb)     mask |= (1u << 20);
	if (btns & kXInputRightThumb)    mask |= (1u << 21);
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
