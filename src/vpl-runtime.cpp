// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-runtime.hpp"

#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace qsv_ma {
namespace {

std::string WideToUtf8(const wchar_t *wide)
{
	if (!wide || !*wide)
		return {};
	int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
	if (len <= 1)
		return {};
	std::string out(static_cast<size_t>(len - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
	return out;
}

uint64_t LuidToU64(const LUID &luid) noexcept
{
	return (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) |
	       static_cast<uint64_t>(luid.LowPart);
}

uint64_t BytesToLuidU64(const mfxU8 bytes[8]) noexcept
{
	LUID luid{};
	static_assert(sizeof(LUID) == 8, "LUID must be 8 bytes");
	std::memcpy(&luid, bytes, 8);
	return LuidToU64(luid);
}

struct DxgiEntry {
	std::string name;
	uint16_t vendorId = 0;
	uint16_t deviceId = 0;
	uint32_t subSysId = 0;
	uint32_t revision = 0;
	uint64_t luid = 0;
	uint64_t dedicatedVideoMemory = 0;
};

std::unordered_map<uint64_t, DxgiEntry> EnumerateDxgiHardwareAdapters()
{
	std::unordered_map<uint64_t, DxgiEntry> map;
	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory)
		return map;

	for (UINT i = 0;; ++i) {
		ComPtr<IDXGIAdapter1> adapter;
		HRESULT hr = factory->EnumAdapters1(i, &adapter);
		if (hr == DXGI_ERROR_NOT_FOUND)
			break;
		if (FAILED(hr) || !adapter)
			continue;

		DXGI_ADAPTER_DESC1 desc{};
		if (FAILED(adapter->GetDesc1(&desc)))
			continue;
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			continue;

		uint64_t luid = LuidToU64(desc.AdapterLuid);
		if (luid == 0)
			continue;

		DxgiEntry entry{};
		entry.name = WideToUtf8(desc.Description);
		entry.vendorId = static_cast<uint16_t>(desc.VendorId);
		entry.deviceId = static_cast<uint16_t>(desc.DeviceId);
		entry.subSysId = desc.SubSysId;
		entry.revision = desc.Revision;
		entry.luid = luid;
		entry.dedicatedVideoMemory = static_cast<uint64_t>(desc.DedicatedVideoMemory);
		map.emplace(luid, std::move(entry));
	}
	return map;
}

bool IsValidPciBdf(uint32_t domain, uint32_t bus, uint32_t dev, uint32_t fn) noexcept
{
	return domain <= 0xFFFFu && bus <= 0xFFu && dev <= 0x1Fu && fn <= 0x07u;
}

std::string FormatDisplayLabel(const AdapterInfo &a)
{
	char bdfBuf[32]{};
	std::snprintf(bdfBuf, sizeof(bdfBuf), "%02x:%02x.%x", a.pciBus & 0xFFu,
		      a.pciDevice & 0x1Fu, a.pciFunction & 0x07u);
	std::string label = a.name.empty() ? "Intel GPU" : a.name;
	label += a.isDiscrete ? " (dGPU, PCI " : " (iGPU, PCI ";
	label += bdfBuf;
	label += ")";
	return label;
}

bool ParseHexField(const char *p, size_t len, uint32_t &out) noexcept
{
	uint32_t val = 0;
	for (size_t i = 0; i < len; ++i) {
		char c = p[i];
		uint32_t nibble = 0;
		if (c >= '0' && c <= '9')
			nibble = static_cast<uint32_t>(c - '0');
		else if (c >= 'a' && c <= 'f')
			nibble = static_cast<uint32_t>(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			nibble = static_cast<uint32_t>(c - 'A' + 10);
		else
			return false;
		val = (val << 4) | nibble;
	}
	out = val;
	return true;
}

// Returns true if candidate `a` should replace `current` for the same physical LUID
// without fabricating/OR-merging codec capabilities across distinct implementation indices.
bool IsBetterImplementationForLuid(const AdapterInfo &candidate,
				   const AdapterInfo &current) noexcept
{
	if (candidate.supportsHevc != current.supportsHevc)
		return candidate.supportsHevc;
	if (candidate.apiMajor != current.apiMajor)
		return candidate.apiMajor > current.apiMajor;
	return candidate.apiMinor > current.apiMinor;
}

struct ScopedImplDescRelease {
	mfxLoader loader = nullptr;
	void *ptr = nullptr;
	~ScopedImplDescRelease() noexcept
	{
		if (loader && ptr)
			MFXDispReleaseImplDescription(loader, ptr);
	}
};

} // namespace

std::string FormatPciBdf(uint32_t pciDomain, uint32_t pciBus, uint32_t pciDevice,
			 uint32_t pciFunction)
{
	char buf[32]{};
	std::snprintf(buf, sizeof(buf), "%04x:%02x:%02x.%x", pciDomain & 0xFFFFu,
		      pciBus & 0xFFu, pciDevice & 0x1Fu, pciFunction & 0x07u);
	return std::string(buf);
}

std::string FormatPersistentKey(uint16_t vendorId, uint16_t deviceId, uint32_t subSysId,
				uint32_t pciDomain, uint32_t pciBus, uint32_t pciDevice,
				uint32_t pciFunction)
{
	char buf[64]{};
	std::snprintf(buf, sizeof(buf), "pci:%04x:%04x:%08x@%04x:%02x:%02x.%x",
		      static_cast<unsigned>(vendorId), static_cast<unsigned>(deviceId),
		      static_cast<unsigned>(subSysId), pciDomain & 0xFFFFu, pciBus & 0xFFu,
		      pciDevice & 0x1Fu, pciFunction & 0x07u);
	return std::string(buf);
}

bool ParsePersistentKey(const std::string &key, ParsedAdapterKey &out)
{
	// Expected exact length 35: "pci:xxxx:xxxx:xxxxxxxx@xxxx:xx:xx.x"
	if (key.size() != 35)
		return false;
	if (key.compare(0, 4, "pci:") != 0 || key[8] != ':' || key[13] != ':' ||
	    key[22] != '@' || key[27] != ':' || key[30] != ':' || key[33] != '.') {
		return false;
	}

	uint32_t vendor = 0, device = 0, subsys = 0;
	uint32_t domain = 0, bus = 0, dev = 0, fn = 0;
	if (!ParseHexField(key.data() + 4, 4, vendor) ||
	    !ParseHexField(key.data() + 9, 4, device) ||
	    !ParseHexField(key.data() + 14, 8, subsys) ||
	    !ParseHexField(key.data() + 23, 4, domain) ||
	    !ParseHexField(key.data() + 28, 2, bus) ||
	    !ParseHexField(key.data() + 31, 2, dev) ||
	    !ParseHexField(key.data() + 34, 1, fn)) {
		return false;
	}

	if (vendor == 0 || device == 0 || !IsValidPciBdf(domain, bus, dev, fn))
		return false;

	out.vendorId = static_cast<uint16_t>(vendor);
	out.deviceId = static_cast<uint16_t>(device);
	out.subSysId = subsys;
	out.pciDomain = domain;
	out.pciBus = bus;
	out.pciDevice = dev;
	out.pciFunction = fn;
	return true;
}

const char *CodecKindName(CodecKind codec) noexcept
{
	switch (codec) {
	case CodecKind::HEVC:
		return "HEVC";
	case CodecKind::AVC:
		return "H.264";
	case CodecKind::AV1:
		return "AV1";
	}
	return "Unknown";
}

std::string SummarizeAdapters(const std::vector<AdapterInfo> &adapters)
{
	if (adapters.empty())
		return "(none)";
	std::ostringstream oss;
	for (size_t i = 0; i < adapters.size(); ++i) {
		if (i > 0)
			oss << "; ";
		const auto &a = adapters[i];
		oss << a.displayLabel << " [" << a.persistentKey << ", API " << a.apiMajor << "."
		    << a.apiMinor << ", HEVC=" << (a.supportsHevc ? "Y" : "N") << "]";
	}
	return oss.str();
}

AdapterResolveResult ResolveAdapter(const std::vector<AdapterInfo> &physicalAdapters,
				    const std::string &savedKey, CodecKind codec)
{
	AdapterResolveResult res{};
	ParsedAdapterKey parsed{};
	if (!ParsePersistentKey(savedKey, parsed)) {
		res.error = "Invalid saved Intel GPU identifier '" + savedKey +
			    "'. Available Intel GPUs: " + SummarizeAdapters(physicalAdapters);
		return res;
	}

	// Deduplicate input defensively by physical LUID (in case a caller passes raw entries).
	// Never OR-merge codec capabilities across distinct implIdx entries; keep the single best
	// implementation entry and its truthful codec capabilities.
	std::vector<AdapterInfo> dedup;
	dedup.reserve(physicalAdapters.size());
	for (const auto &a : physicalAdapters) {
		if (a.luid == 0)
			continue;
		auto it = std::find_if(dedup.begin(), dedup.end(),
				       [&](const AdapterInfo &x) { return x.luid == a.luid; });
		if (it == dedup.end()) {
			dedup.push_back(a);
		} else if (IsBetterImplementationForLuid(a, *it)) {
			*it = a;
		}
	}

	// Tier 1: Exact hardware identity + PCI BDF checked BEFORE codec filtering.
	for (const auto &a : dedup) {
		const bool exactId = (a.vendorId == parsed.vendorId) &&
				     (a.deviceId == parsed.deviceId) &&
				     (a.subSysId == parsed.subSysId) &&
				     (a.pciDomain == parsed.pciDomain) &&
				     (a.pciBus == parsed.pciBus) &&
				     (a.pciDevice == parsed.pciDevice) &&
				     (a.pciFunction == parsed.pciFunction);
		if (exactId) {
			if (!a.SupportsCodec(codec)) {
				res.ok = false;
				res.tier = ResolveTier::Failed;
				res.error = "Selected Intel GPU '" + a.displayLabel + "' (" +
					    savedKey + ") is present but does not support " +
					    CodecKindName(codec) + " hardware encoding.";
				return res;
			}
			res.ok = true;
			res.tier = ResolveTier::ExactMatch;
			res.selected = a;
			return res;
		}
	}

	// Tier 2: PCI topology shift re-match.
	// Count matching deduplicated physical LUIDs BEFORE codec filtering so multiple
	// physical cards of the same model are NEVER disambiguated silently by codec support.
	std::vector<const AdapterInfo *> modelMatches;
	for (const auto &a : dedup) {
		const bool modelMatch = (a.vendorId == parsed.vendorId) &&
					(a.deviceId == parsed.deviceId) &&
					(parsed.subSysId == 0 || a.subSysId == parsed.subSysId);
		if (modelMatch)
			modelMatches.push_back(&a);
	}

	if (modelMatches.size() == 1) {
		const AdapterInfo &candidate = *modelMatches[0];
		if (!candidate.SupportsCodec(codec)) {
			res.ok = false;
			res.tier = ResolveTier::Failed;
			res.error = "Saved Intel GPU model '" + candidate.displayLabel +
				    "' was found at new PCI address " +
				    FormatPciBdf(candidate.pciDomain, candidate.pciBus,
						 candidate.pciDevice, candidate.pciFunction) +
				    ", but it does not support " + CodecKindName(codec) +
				    " hardware encoding.";
			return res;
		}
		res.ok = true;
		res.tier = ResolveTier::PciShiftRematch;
		res.selected = candidate;
		res.warning = "Saved Intel GPU PCI address shifted from " +
			      FormatPciBdf(parsed.pciDomain, parsed.pciBus, parsed.pciDevice,
					   parsed.pciFunction) +
			      " to " +
			      FormatPciBdf(candidate.pciDomain, candidate.pciBus,
					   candidate.pciDevice, candidate.pciFunction) +
			      "; uniquely re-matched to '" + candidate.displayLabel + "' (" +
			      candidate.persistentKey + ").";
		return res;
	}

	// Tier 3: Ambiguous (>1 physical cards of same model) or unavailable (0 matches).
	res.ok = false;
	res.tier = ResolveTier::Failed;
	if (modelMatches.size() > 1) {
		res.error = "Saved Intel GPU '" + savedKey +
			    "' was not found at its previous PCI address, and " +
			    std::to_string(modelMatches.size()) +
			    " physical GPUs share the same hardware model; refusing to guess. "
			    "Please select the target GPU explicitly in encoder settings. Available: " +
			    SummarizeAdapters(dedup);
	} else {
		res.error = "Saved Intel GPU '" + savedKey +
			    "' is unavailable or disconnected; refusing to fall back to another GPU. "
			    "Available Intel GPUs: " +
			    SummarizeAdapters(dedup);
	}
	return res;
}

std::optional<AdapterInfo> SelectInitialDefaultAdapter(
	const std::vector<AdapterInfo> &physicalAdapters, CodecKind codec,
	std::optional<uint64_t> obsRenderLuid, std::string *reasonOut)
{
	std::vector<AdapterInfo> capable;
	for (const auto &a : physicalAdapters) {
		if (a.SupportsCodec(codec))
			capable.push_back(a);
	}
	if (capable.empty()) {
		if (reasonOut)
			*reasonOut = "No Intel GPU supports " + std::string(CodecKindName(codec));
		return std::nullopt;
	}

	if (obsRenderLuid.has_value() && *obsRenderLuid != 0) {
		// Prefer a non-render iGPU first, then any non-render Intel GPU.
		for (const auto &a : capable) {
			if (a.luid != *obsRenderLuid && !a.isDiscrete) {
				if (reasonOut) {
					*reasonOut = "Preselected non-OBS-render integrated Intel GPU '" +
						     a.displayLabel + "'";
				}
				return a;
			}
		}
		for (const auto &a : capable) {
			if (a.luid != *obsRenderLuid) {
				if (reasonOut) {
					*reasonOut = "Preselected non-OBS-render Intel GPU '" +
						     a.displayLabel + "'";
				}
				return a;
			}
		}
		if (reasonOut) {
			*reasonOut = "Only the OBS render Intel GPU supports " +
				     std::string(CodecKindName(codec)) + "; preselected '" +
				     capable[0].displayLabel + "'";
		}
		return capable[0];
	}

	// Deterministic fallback when OBS video is uninitialized or render LUID lookup fails.
	for (const auto &a : capable) {
		if (!a.isDiscrete) {
			if (reasonOut) {
				*reasonOut = "OBS render GPU LUID unavailable; deterministically "
					     "preselected integrated Intel GPU '" +
					     a.displayLabel + "'";
			}
			return a;
		}
	}
	if (reasonOut) {
		*reasonOut = "OBS render GPU LUID unavailable; deterministically preselected first "
			     "capable Intel GPU '" +
			     capable[0].displayLabel + "'";
	}
	return capable[0];
}

bool FindDxgiAdapterByLuid(uint64_t luid, ComPtr<IDXGIAdapter1> &outAdapter, std::string *errOut)
{
	outAdapter.Reset();
	if (luid == 0) {
		if (errOut)
			*errOut = "Target adapter LUID is zero";
		return false;
	}

	ComPtr<IDXGIFactory1> factory;
	HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
	if (FAILED(hr) || !factory) {
		if (errOut)
			*errOut = "CreateDXGIFactory1 failed";
		return false;
	}

	for (UINT i = 0;; ++i) {
		ComPtr<IDXGIAdapter1> adapter;
		hr = factory->EnumAdapters1(i, &adapter);
		if (hr == DXGI_ERROR_NOT_FOUND)
			break;
		if (FAILED(hr) || !adapter)
			continue;

		DXGI_ADAPTER_DESC1 desc{};
		if (FAILED(adapter->GetDesc1(&desc)))
			continue;
		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			continue;
		if (LuidToU64(desc.AdapterLuid) == luid) {
			outAdapter = std::move(adapter);
			return true;
		}
	}

	if (errOut)
		*errOut = "No non-software DXGI adapter matches target LUID";
	return false;
}

VplRuntime &VplRuntime::Instance()
{
	static VplRuntime instance;
	return instance;
}

VplRuntime::~VplRuntime()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	UnloadLocked();
}

bool VplRuntime::EnsureInitializedLocked(std::string *errOut)
{
	if (m_unloadRequested) {
		if (errOut)
			*errOut = "VplRuntime has already been shut down";
		return false;
	}
	if (m_initialized) {
		if (!m_loader && errOut)
			*errOut = m_initError;
		return m_loader != nullptr;
	}

	m_initialized = true;
	m_loader = MFXLoad();
	if (!m_loader) {
		m_initError = "MFXLoad() failed";
		if (errOut)
			*errOut = m_initError;
		return false;
	}

	// Configure fixed general filters ONCE and never mutate afterwards (VPL filters are cumulative).
	auto setFilterU32 = [&](const char *name, mfxU32 value) -> bool {
		mfxConfig cfg = MFXCreateConfig(m_loader);
		if (!cfg)
			return false;
		mfxVariant var{};
		var.Type = MFX_VARIANT_TYPE_U32;
		var.Data.U32 = value;
		return MFXSetConfigFilterProperty(cfg, reinterpret_cast<const mfxU8 *>(name),
						  var) == MFX_ERR_NONE;
	};

	if (!setFilterU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE) ||
	    !setFilterU32("mfxImplDescription.VendorID", 0x8086u) ||
	    !setFilterU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11)) {
		m_initError = "Failed to set fixed VPL loader filters";
		UnloadLocked();
		if (errOut)
			*errOut = m_initError;
		return false;
	}

	EnumerateLocked();
	return true;
}

void VplRuntime::EnumerateLocked()
{
	m_adapters.clear();
	if (!m_loader)
		return;

	const auto dxgiMap = EnumerateDxgiHardwareAdapters();

	for (mfxU32 idx = 0;; ++idx) {
		mfxImplDescription *desc = nullptr;
		mfxStatus st = MFXEnumImplementations(m_loader, idx,
						      MFX_IMPLCAPS_IMPLDESCSTRUCTURE,
						      reinterpret_cast<mfxHDL *>(&desc));
		if (st == MFX_ERR_NOT_FOUND)
			break;
		if (st != MFX_ERR_NONE || !desc)
			continue;
		ScopedImplDescRelease descGuard{m_loader, desc};

		mfxExtendedDeviceId *extDevId = nullptr;
		mfxStatus extSt = MFXEnumImplementations(
			m_loader, idx, MFX_IMPLCAPS_DEVICE_ID_EXTENDED,
			reinterpret_cast<mfxHDL *>(&extDevId));
		ScopedImplDescRelease extGuard{m_loader, extDevId};

		// Require hardware Intel VPL 2.x (internal video memory API) + valid LUID + valid PCI BDF.
		if (extSt != MFX_ERR_NONE || !extDevId || desc->Impl != MFX_IMPL_TYPE_HARDWARE ||
		    desc->VendorID != 0x8086u || desc->ApiVersion.Major < 2 ||
		    extDevId->LUIDValid == 0 || extDevId->VendorID == 0 ||
		    extDevId->DeviceID == 0 ||
		    !IsValidPciBdf(extDevId->PCIDomain, extDevId->PCIBus, extDevId->PCIDevice,
				   extDevId->PCIFunction)) {
			continue;
		}

		const uint64_t luid = BytesToLuidU64(extDevId->DeviceLUID);
		auto dxgiIt = dxgiMap.find(luid);
		if (dxgiIt == dxgiMap.end()) {
			continue;
		}

		bool hasHevc = false;
		bool hasAvc = false;
		bool hasAv1 = false;
		for (mfxU32 c = 0; c < desc->Enc.NumCodecs; ++c) {
			const mfxU32 codecId = desc->Enc.Codecs[c].CodecID;
			if (codecId == MFX_CODEC_HEVC)
				hasHevc = true;
			else if (codecId == MFX_CODEC_AVC)
				hasAvc = true;
			else if (codecId == MFX_CODEC_AV1)
				hasAv1 = true;
		}

		const DxgiEntry &dx = dxgiIt->second;
		AdapterInfo info{};
		info.implIdx = idx;
		info.apiMajor = desc->ApiVersion.Major;
		info.apiMinor = desc->ApiVersion.Minor;
		info.isDiscrete = (desc->Dev.MediaAdapterType == MFX_MEDIA_DISCRETE);
		info.vendorId = static_cast<uint16_t>(extDevId->VendorID);
		info.deviceId = static_cast<uint16_t>(extDevId->DeviceID);
		info.subSysId = dx.subSysId;
		info.revision = dx.revision;
		info.pciDomain = extDevId->PCIDomain;
		info.pciBus = extDevId->PCIBus;
		info.pciDevice = extDevId->PCIDevice;
		info.pciFunction = extDevId->PCIFunction;
		info.luid = luid;
		info.dedicatedVideoMemory = dx.dedicatedVideoMemory;
		info.name = dx.name;
		info.persistentKey = FormatPersistentKey(info.vendorId, info.deviceId,
							 info.subSysId, info.pciDomain,
							 info.pciBus, info.pciDevice,
							 info.pciFunction);
		info.displayLabel = FormatDisplayLabel(info);
		info.supportsHevc = hasHevc;
		info.supportsAvc = hasAvc;
		info.supportsAv1 = hasAv1;

		// Deduplicate strictly by physical LUID without fabricating capabilities across implIdx.
		auto existing = std::find_if(m_adapters.begin(), m_adapters.end(),
					     [&](const AdapterInfo &a) { return a.luid == luid; });
		if (existing == m_adapters.end()) {
			m_adapters.push_back(std::move(info));
		} else if (IsBetterImplementationForLuid(info, *existing)) {
			*existing = std::move(info);
		}
	}

	// Deterministic order: sort by PCI Domain/Bus/Device/Function.
	std::sort(m_adapters.begin(), m_adapters.end(),
		  [](const AdapterInfo &a, const AdapterInfo &b) {
			  if (a.pciDomain != b.pciDomain)
				  return a.pciDomain < b.pciDomain;
			  if (a.pciBus != b.pciBus)
				  return a.pciBus < b.pciBus;
			  if (a.pciDevice != b.pciDevice)
				  return a.pciDevice < b.pciDevice;
			  return a.pciFunction < b.pciFunction;
		  });
}

std::vector<AdapterInfo> VplRuntime::GetAdapters(std::string *errOut)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!EnsureInitializedLocked(errOut))
		return {};
	return m_adapters;
}

std::vector<AdapterInfo> VplRuntime::GetAdaptersForCodec(CodecKind codec, std::string *errOut)
{
	const auto all = GetAdapters(errOut);
	std::vector<AdapterInfo> filtered;
	for (const auto &a : all) {
		if (a.SupportsCodec(codec))
			filtered.push_back(a);
	}
	return filtered;
}

bool VplRuntime::CreateSession(uint32_t implIdx, mfxSession *outSession, std::string *errOut)
{
	if (!outSession) {
		if (errOut)
			*errOut = "Null outSession pointer";
		return false;
	}
	*outSession = nullptr;

	std::lock_guard<std::mutex> lock(m_mutex);
	if (!EnsureInitializedLocked(errOut))
		return false;

	mfxStatus st = MFXCreateSession(m_loader, implIdx, outSession);
	if (st != MFX_ERR_NONE || !*outSession) {
		if (errOut) {
			*errOut = "MFXCreateSession(implIdx=" + std::to_string(implIdx) +
				  ") failed with mfxStatus=" + std::to_string(static_cast<int>(st));
		}
		*outSession = nullptr;
		return false;
	}

	++m_activeSessions;
	return true;
}

void VplRuntime::NotifySessionClosed() noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_activeSessions > 0)
			--m_activeSessions;
		if (m_unloadRequested && m_activeSessions == 0)
			UnloadLocked();
	} catch (...) {
	}
}

void VplRuntime::Shutdown() noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_mutex);
		m_unloadRequested = true;
		if (m_activeSessions == 0)
			UnloadLocked();
	} catch (...) {
	}
}

int VplRuntime::ActiveSessionCount() noexcept
{
	try {
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_activeSessions;
	} catch (...) {
		return -1;
	}
}

void VplRuntime::UnloadLocked()
{
	m_adapters.clear();
	if (m_loader) {
		MFXUnload(m_loader);
		m_loader = nullptr;
	}
	m_initialized = false;
}

// Returns true if candidate `a` should replace `current` for the same physical LUID
// without fabricating/OR-merging codec capabilities across distinct implementation indices.
bool IsBetterImplementationForLuid(const AdapterInfo &candidate,
				   const AdapterInfo &current) noexcept
{
	if (candidate.supportsHevc != current.supportsHevc)
		return candidate.supportsHevc;
	if (candidate.apiMajor != current.apiMajor)
		return candidate.apiMajor > current.apiMajor;
	return candidate.apiMinor > current.apiMinor;
}

struct ScopedImplDescRelease {
	mfxLoader loader = nullptr;
	void *ptr = nullptr;
	~ScopedImplDescRelease() noexcept
	{
		if (loader && ptr)
			MFXDispReleaseImplDescription(loader, ptr);
	}
};

} // namespace qsv_ma
