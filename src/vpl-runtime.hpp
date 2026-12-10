// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <dxgi.h>
#include <wrl/client.h>
#include <vpl/mfx.h>

namespace qsv_ma {

enum class CodecKind : uint32_t {
	HEVC = MFX_CODEC_HEVC,
	AVC = MFX_CODEC_AVC,
	AV1 = MFX_CODEC_AV1,
};

struct AdapterInfo {
	uint32_t implIdx = 0;
	uint16_t apiMajor = 0;
	uint16_t apiMinor = 0;
	bool isDiscrete = false;

	uint16_t vendorId = 0;
	uint16_t deviceId = 0;
	uint32_t subSysId = 0;
	uint32_t revision = 0;

	uint32_t pciDomain = 0;
	uint32_t pciBus = 0;
	uint32_t pciDevice = 0;
	uint32_t pciFunction = 0;

	uint64_t luid = 0;
	uint64_t dedicatedVideoMemory = 0;
	std::string name;
	std::string persistentKey;
	std::string displayLabel;

	bool supportsHevc = false;
	bool supportsAvc = false;
	bool supportsAv1 = false;

	bool SupportsCodec(CodecKind codec) const noexcept
	{
		switch (codec) {
		case CodecKind::HEVC:
			return supportsHevc;
		case CodecKind::AVC:
			return supportsAvc;
		case CodecKind::AV1:
			return supportsAv1;
		}
		return false;
	}
};

struct ParsedAdapterKey {
	uint16_t vendorId = 0;
	uint16_t deviceId = 0;
	uint32_t subSysId = 0;
	uint32_t pciDomain = 0;
	uint32_t pciBus = 0;
	uint32_t pciDevice = 0;
	uint32_t pciFunction = 0;
};

enum class ResolveTier {
	Failed,
	ExactMatch,
	PciShiftRematch,
};

struct AdapterResolveResult {
	bool ok = false;
	ResolveTier tier = ResolveTier::Failed;
	AdapterInfo selected{};
	std::string warning;
	std::string error;
};

std::string FormatPersistentKey(uint16_t vendorId, uint16_t deviceId, uint32_t subSysId,
				uint32_t pciDomain, uint32_t pciBus, uint32_t pciDevice,
				uint32_t pciFunction);

std::string FormatPciBdf(uint32_t pciDomain, uint32_t pciBus, uint32_t pciDevice,
			 uint32_t pciFunction);

bool ParsePersistentKey(const std::string &key, ParsedAdapterKey &out);

const char *CodecKindName(CodecKind codec) noexcept;

// Pure deterministic three-tier resolution (unit-testable without hardware):
// Tier 1 checks exact Vendor:Device:SubSys + PCI BDF BEFORE codec filtering.
// Tier 2 counts deduplicated physical LUIDs matching Vendor:Device[:SubSys] BEFORE codec filtering.
// Tier 3 fails explicitly on ambiguity (>1 physical model match), missing device, or unsupported codec.
AdapterResolveResult ResolveAdapter(const std::vector<AdapterInfo> &physicalAdapters,
				    const std::string &savedKey, CodecKind codec);

// Pure deterministic initial preselection when no user value is saved yet.
std::optional<AdapterInfo> SelectInitialDefaultAdapter(
	const std::vector<AdapterInfo> &physicalAdapters, CodecKind codec,
	std::optional<uint64_t> obsRenderLuid, std::string *reasonOut = nullptr);

// Formats a concise summary of discovered physical adapters for diagnostics.
std::string SummarizeAdapters(const std::vector<AdapterInfo> &adapters);

// Opens the DXGI hardware adapter matching the exact runtime LUID.
bool FindDxgiAdapterByLuid(uint64_t luid, Microsoft::WRL::ComPtr<IDXGIAdapter1> &outAdapter,
			   std::string *errOut = nullptr);

// Module-level singleton owning the single fixed-filter mfxLoader snapshot.
// Never mutates VPL config filters after initialization.
class VplRuntime {
public:
	static VplRuntime &Instance();

	// Initializes the module-level loader (idempotent) and returns the deduplicated physical Intel GPUs.
	std::vector<AdapterInfo> GetAdapters(std::string *errOut = nullptr);

	// Filters GetAdapters() to devices supporting `codec`.
	std::vector<AdapterInfo> GetAdaptersForCodec(CodecKind codec, std::string *errOut = nullptr);

	// Creates a new mfxSession bound to `implIdx` from the single module-level loader snapshot.
	// Synchronized by internal mutex; lock is released immediately after MFXCreateSession.
	bool CreateSession(uint32_t implIdx, mfxSession *outSession, std::string *errOut = nullptr);

	// Must be called when a session created via CreateSession() has been closed via MFXClose().
	void NotifySessionClosed() noexcept;

	// Called from obs_module_unload(). Unloads mfxLoader immediately if no sessions remain,
	// or defers MFXUnload until the last active session closes.
	void Shutdown() noexcept;

	// Diagnostics: current number of active sessions tracked by VplRuntime.
	int ActiveSessionCount() noexcept;

	VplRuntime(const VplRuntime &) = delete;
	VplRuntime &operator=(const VplRuntime &) = delete;

private:
	VplRuntime() = default;
	~VplRuntime();

	bool EnsureInitializedLocked(std::string *errOut);
	void EnumerateLocked();
	void UnloadLocked();

	std::mutex m_mutex;
	mfxLoader m_loader = nullptr;
	bool m_initialized = false;
	bool m_unloadRequested = false;
	int m_activeSessions = 0;
	std::vector<AdapterInfo> m_adapters;
	std::string m_initError;
};

} // namespace qsv_ma
