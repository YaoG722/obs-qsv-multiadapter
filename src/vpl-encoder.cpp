// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-encoder.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace qsv_ma {
namespace {

constexpr uint32_t Align16(uint32_t v) noexcept
{
	return (v + 15u) & ~15u;
}

uint64_t LuidToU64(const LUID &luid) noexcept
{
	return (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) |
	       static_cast<uint64_t>(luid.LowPart);
}

bool IsConfigClassFailure(mfxStatus st) noexcept
{
	return st == MFX_ERR_UNSUPPORTED || st == MFX_ERR_INVALID_VIDEO_PARAM ||
	       st == MFX_ERR_INCOMPATIBLE_VIDEO_PARAM || st == MFX_ERR_UNDEFINED_BEHAVIOR;
}

const char *LowPowerToString(uint16_t lp) noexcept
{
	switch (lp) {
	case MFX_CODINGOPTION_ON:
		return "ON (VDENC)";
	case MFX_CODINGOPTION_OFF:
		return "OFF (VME)";
	case MFX_CODINGOPTION_UNKNOWN:
		return "UNKNOWN (Driver Default)";
	default:
		return "OTHER";
	}
}

const char *RateControlToString(uint16_t rc) noexcept
{
	switch (rc) {
	case MFX_RATECONTROL_CBR:
		return "CBR";
	case MFX_RATECONTROL_VBR:
		return "VBR";
	case MFX_RATECONTROL_CQP:
		return "CQP";
	case MFX_RATECONTROL_ICQ:
		return "ICQ";
	default:
		return "OTHER";
	}
}

mfxU16 MapRateControl(RateControlMode rc) noexcept
{
	switch (rc) {
	case RateControlMode::CBR:
		return MFX_RATECONTROL_CBR;
	case RateControlMode::VBR:
		return MFX_RATECONTROL_VBR;
	case RateControlMode::CQP:
		return MFX_RATECONTROL_CQP;
	case RateControlMode::ICQ:
		return MFX_RATECONTROL_ICQ;
	}
	return MFX_RATECONTROL_CBR;
}

struct AnnexBNal {
	size_t startOffset = 0; // Start of 00 00 [00] 01
	size_t payloadOffset = 0;
	size_t endOffset = 0;
	uint8_t nalType = 0xFF;
};

bool FindStartCode(const uint8_t *data, size_t size, size_t from, size_t &scStart,
		   size_t &scPayload) noexcept
{
	if (!data || from + 3 > size)
		return false;
	for (size_t i = from; i + 3 <= size; ++i) {
		if (data[i] == 0x00 && data[i + 1] == 0x00) {
			if (data[i + 2] == 0x01) {
				scStart = i;
				scPayload = i + 3;
				return true;
			}
			if (i + 4 <= size && data[i + 2] == 0x00 && data[i + 3] == 0x01) {
				scStart = i;
				scPayload = i + 4;
				return true;
			}
		}
	}
	return false;
}

std::vector<AnnexBNal> ParseHevcAnnexBNals(const uint8_t *data, size_t size)
{
	std::vector<AnnexBNal> nals;
	size_t pos = 0;
	size_t scStart = 0, scPayload = 0;
	while (FindStartCode(data, size, pos, scStart, scPayload)) {
		if (!nals.empty())
			nals.back().endOffset = scStart;
		AnnexBNal nal{};
		nal.startOffset = scStart;
		nal.payloadOffset = scPayload;
		nal.endOffset = size;
		if (scPayload < size)
			nal.nalType = static_cast<uint8_t>((data[scPayload] >> 1) & 0x3Fu);
		nals.push_back(nal);
		pos = scPayload;
	}
	return nals;
}

// Different interface addresses can denote the same COM device. Only IUnknown
// has a canonical address. The common case needs no QueryInterface calls.
bool SameDevice(const ComPtr<ID3D11Device> &a, const ComPtr<ID3D11Device> &b) noexcept
{
	if (!a || !b)
		return false;
	if (a.Get() == b.Get())
		return true;
	ComPtr<IUnknown> first, second;
	return SUCCEEDED(a.As(&first)) && SUCCEEDED(b.As(&second)) && first.Get() == second.Get();
}

// Owns the caller's VPL reference through fill and submission. CopyRawFrame
// owns the shorter WRITE mapping; CopyStagedTexture owns the source mapping.
struct ScopedSurfaceGuard {
	mfxFrameSurface1 *surf = nullptr;
	std::function<void(LogLevel, const char *)> logFn;

	mfxStatus ReleaseNow() noexcept
	{
		if (!surf)
			return MFX_ERR_NONE;
		mfxFrameSurface1 *s = surf;
		surf = nullptr; // Clear before calling Release so destructor never double-releases.
		if (!s->FrameInterface || !s->FrameInterface->Release) {
			if (logFn)
				logFn(LogLevel::Error,
				      "Surface FrameInterface->Release is null; cannot release surface");
			return MFX_ERR_NULL_PTR;
		}
		const mfxStatus st = s->FrameInterface->Release(s);
		if (st != MFX_ERR_NONE && logFn) {
			char buf[128]{};
			std::snprintf(buf, sizeof(buf),
				      "FrameInterface->Release failed: %s (%d)",
				      MfxStatusToString(st), static_cast<int>(st));
			logFn(LogLevel::Error, buf);
		}
		return st;
	}

	~ScopedSurfaceGuard() noexcept
	{
		(void)ReleaseNow();
	}
};

} // namespace

VplOps VplOps::Default()
{
	VplOps ops{};
	ops.getSurface = [](mfxSession s, mfxFrameSurface1 **out) {
		return MFXMemory_GetSurfaceForEncode(s, out);
	};
	ops.encodeAsync = [](mfxSession s, mfxEncodeCtrl *ctrl, mfxFrameSurface1 *surf,
			     mfxBitstream *bs, mfxSyncPoint *sp) {
		return MFXVideoENCODE_EncodeFrameAsync(s, ctrl, surf, bs, sp);
	};
	ops.syncOp = [](mfxSession s, mfxSyncPoint sp, mfxU32 waitMs) {
		return MFXVideoCORE_SyncOperation(s, sp, waitMs);
	};
	ops.encodeClose = [](mfxSession s) { return MFXVideoENCODE_Close(s); };
	ops.sessionClose = [](mfxSession s) { return MFXClose(s); };
	ops.sleepMs = [](uint32_t ms) { Sleep(ms); };
	return ops;
}

void CopyNv12WithAlignedEdgePadding(const RawNv12Frame &frame, uint8_t *dstY, uint8_t *dstUV,
				    uint32_t dstPitch, uint32_t cropW, uint32_t cropH,
				    uint32_t alignedW, uint32_t alignedH) noexcept
{
	if (!dstY || !dstUV || !frame.yPlane || !frame.uvPlane || cropW < 2 || cropH < 2)
		return;

	const uint32_t padW = std::min<uint32_t>(std::max<uint32_t>(cropW, alignedW), dstPitch);
	const uint32_t padH = std::max<uint32_t>(cropH, alignedH);

	// Y plane: copy active crop rows, pad right edge if alignedW > cropW, then bottom rows.
	for (uint32_t row = 0; row < cropH; ++row) {
		uint8_t *dstRow = dstY + static_cast<size_t>(row) * dstPitch;
		std::memcpy(dstRow, frame.yPlane + static_cast<size_t>(row) * frame.yLinesize,
			    cropW);
		if (padW > cropW) {
			std::memset(dstRow + cropW, dstRow[cropW - 1], padW - cropW);
		}
	}
	if (padH > cropH) {
		const uint8_t *lastYRow = dstY + static_cast<size_t>(cropH - 1) * dstPitch;
		for (uint32_t row = cropH; row < padH; ++row) {
			std::memcpy(dstY + static_cast<size_t>(row) * dstPitch, lastYRow, padW);
		}
	}

	// UV plane (interleaved 2-byte pairs): copy active rows, replicate last UV pair on right, then bottom rows.
	const uint32_t uvCropH = cropH / 2u;
	const uint32_t uvPadH = padH / 2u;
	for (uint32_t row = 0; row < uvCropH; ++row) {
		uint8_t *dstRow = dstUV + static_cast<size_t>(row) * dstPitch;
		std::memcpy(dstRow, frame.uvPlane + static_cast<size_t>(row) * frame.uvLinesize,
			    cropW);
		if (padW > cropW) {
			const uint8_t uVal = dstRow[cropW - 2];
			const uint8_t vVal = dstRow[cropW - 1];
			for (uint32_t x = cropW; x + 1 < padW; x += 2) {
				dstRow[x] = uVal;
				dstRow[x + 1] = vVal;
			}
		}
	}
	if (uvPadH > uvCropH) {
		const uint8_t *lastUvRow = dstUV + static_cast<size_t>(uvCropH - 1) * dstPitch;
		for (uint32_t row = uvCropH; row < uvPadH; ++row) {
			std::memcpy(dstUV + static_cast<size_t>(row) * dstPitch, lastUvRow, padW);
		}
	}
}

bool ValidateNv12Dimensions(uint32_t width, uint32_t height, std::string *errOut)
{
	if (width < 16u || height < 16u) {
		if (errOut) {
			*errOut = "NV12 video dimensions must be at least 16x16 (got " +
				  std::to_string(width) + "x" + std::to_string(height) + ")";
		}
		return false;
	}
	if ((width & 1u) != 0 || (height & 1u) != 0) {
		if (errOut) {
			*errOut = "NV12 video dimensions must be even (got " +
				  std::to_string(width) + "x" + std::to_string(height) + ")";
		}
		return false;
	}
	if (width > 65520u || height > 65520u || Align16(width) > 65535u ||
	    Align16(height) > 65535u) {
		if (errOut) {
			*errOut = "NV12 aligned video dimensions overflow mfxU16 limit (got " +
				  std::to_string(width) + "x" + std::to_string(height) + ")";
		}
		return false;
	}
	return true;
}

const char *MfxStatusToString(mfxStatus st) noexcept
{
	switch (st) {
	case MFX_ERR_NONE:
		return "MFX_ERR_NONE";
	case MFX_ERR_UNKNOWN:
		return "MFX_ERR_UNKNOWN";
	case MFX_ERR_NULL_PTR:
		return "MFX_ERR_NULL_PTR";
	case MFX_ERR_UNSUPPORTED:
		return "MFX_ERR_UNSUPPORTED";
	case MFX_ERR_MEMORY_ALLOC:
		return "MFX_ERR_MEMORY_ALLOC";
	case MFX_ERR_NOT_ENOUGH_BUFFER:
		return "MFX_ERR_NOT_ENOUGH_BUFFER";
	case MFX_ERR_INVALID_HANDLE:
		return "MFX_ERR_INVALID_HANDLE";
	case MFX_ERR_LOCK_MEMORY:
		return "MFX_ERR_LOCK_MEMORY";
	case MFX_ERR_NOT_INITIALIZED:
		return "MFX_ERR_NOT_INITIALIZED";
	case MFX_ERR_NOT_FOUND:
		return "MFX_ERR_NOT_FOUND";
	case MFX_ERR_MORE_DATA:
		return "MFX_ERR_MORE_DATA";
	case MFX_ERR_MORE_SURFACE:
		return "MFX_ERR_MORE_SURFACE";
	case MFX_ERR_ABORTED:
		return "MFX_ERR_ABORTED";
	case MFX_ERR_DEVICE_LOST:
		return "MFX_ERR_DEVICE_LOST";
	case MFX_ERR_INCOMPATIBLE_VIDEO_PARAM:
		return "MFX_ERR_INCOMPATIBLE_VIDEO_PARAM";
	case MFX_ERR_INVALID_VIDEO_PARAM:
		return "MFX_ERR_INVALID_VIDEO_PARAM";
	case MFX_ERR_UNDEFINED_BEHAVIOR:
		return "MFX_ERR_UNDEFINED_BEHAVIOR";
	case MFX_ERR_DEVICE_FAILED:
		return "MFX_ERR_DEVICE_FAILED";
	case MFX_ERR_MORE_BITSTREAM:
		return "MFX_ERR_MORE_BITSTREAM";
	case MFX_ERR_GPU_HANG:
		return "MFX_ERR_GPU_HANG";
	case MFX_ERR_REALLOC_SURFACE:
		return "MFX_ERR_REALLOC_SURFACE";
	case MFX_ERR_RESOURCE_MAPPED:
		return "MFX_ERR_RESOURCE_MAPPED";
	case MFX_ERR_NOT_IMPLEMENTED:
		return "MFX_ERR_NOT_IMPLEMENTED";
	case MFX_WRN_IN_EXECUTION:
		return "MFX_WRN_IN_EXECUTION";
	case MFX_WRN_DEVICE_BUSY:
		return "MFX_WRN_DEVICE_BUSY";
	case MFX_WRN_VIDEO_PARAM_CHANGED:
		return "MFX_WRN_VIDEO_PARAM_CHANGED";
	case MFX_WRN_PARTIAL_ACCELERATION:
		return "MFX_WRN_PARTIAL_ACCELERATION";
	case MFX_WRN_INCOMPATIBLE_VIDEO_PARAM:
		return "MFX_WRN_INCOMPATIBLE_VIDEO_PARAM";
	case MFX_WRN_VALUE_NOT_CHANGED:
		return "MFX_WRN_VALUE_NOT_CHANGED";
	case MFX_WRN_OUT_OF_RANGE:
		return "MFX_WRN_OUT_OF_RANGE";
	case MFX_WRN_ALLOC_TIMEOUT_EXPIRED:
		return "MFX_WRN_ALLOC_TIMEOUT_EXPIRED";
	default:
		return "MFX_STATUS_OTHER";
	}
}

mfxU64 TsObsToMfx(int64_t obsTs, uint32_t fpsNum) noexcept
{
	if (fpsNum == 0 || obsTs <= 0)
		return 0;
	return static_cast<mfxU64>((obsTs * 90000LL) / static_cast<int64_t>(fpsNum));
}

int64_t TsMfxToObs(int64_t mfxTs, uint32_t fpsNum, uint32_t fpsDen) noexcept
{
	if (fpsNum == 0 || fpsDen == 0)
		return 0;
	const int64_t div = 90000LL * static_cast<int64_t>(fpsDen);
	const int64_t num = static_cast<int64_t>(fpsNum);
	const int64_t den = static_cast<int64_t>(fpsDen);
	if (mfxTs < 0)
		return ((mfxTs * num - div / 2) / div) * den;
	return ((mfxTs * num + div / 2) / div) * den;
}

size_t ComputeInitialBitstreamSize(uint32_t width, uint32_t height, uint16_t bufferSizeInKB,
				   uint16_t brcParamMultiplier) noexcept
{
	const size_t alignedW = Align16(width);
	const size_t alignedH = Align16(height);
	const size_t nv12Bytes = alignedW * alignedH * 3ULL / 2ULL;
	const size_t mult = std::max<size_t>(1ULL, static_cast<size_t>(brcParamMultiplier));
	const size_t vplBytes = static_cast<size_t>(bufferSizeInKB) * 1000ULL * mult;
	const size_t floorBytes = 256ULL * 1024ULL;
	size_t desired = std::max<size_t>({nv12Bytes, vplBytes, floorBytes});
	if (desired > kMaxBitstreamBufferBytes)
		desired = kMaxBitstreamBufferBytes;
	return desired;
}

std::optional<size_t> ComputeNextBitstreamSize(size_t currentSize, size_t maxBytes) noexcept
{
	const size_t effectiveMax =
		std::min<size_t>(maxBytes, static_cast<size_t>(std::numeric_limits<mfxU32>::max()));
	if (currentSize == 0)
		return std::min<size_t>(1024ULL * 1024ULL, effectiveMax);
	if (currentSize >= effectiveMax)
		return std::nullopt;
	if (currentSize > effectiveMax / 2ULL)
		return effectiveMax;
	return currentSize * 2ULL;
}

void SplitHevcParameterSets(const uint8_t *data, size_t size, std::vector<uint8_t> &vps,
			    std::vector<uint8_t> &sps, std::vector<uint8_t> &pps)
{
	const auto nals = ParseHevcAnnexBNals(data, size);
	for (const auto &nal : nals) {
		if (nal.endOffset <= nal.startOffset)
			continue;
		if (nal.nalType == 32 && vps.empty()) {
			vps.assign(data + nal.startOffset, data + nal.endOffset);
		} else if (nal.nalType == 33 && sps.empty()) {
			sps.assign(data + nal.startOffset, data + nal.endOffset);
		} else if (nal.nalType == 34 && pps.empty()) {
			pps.assign(data + nal.startOffset, data + nal.endOffset);
		}
	}
}

bool EnsureHevcIdrParameterSets(const uint8_t *packetData, size_t packetSize,
				const std::vector<uint8_t> &cachedVps,
				const std::vector<uint8_t> &cachedSps,
				const std::vector<uint8_t> &cachedPps,
				std::vector<uint8_t> &outPacket)
{
	if (!packetData || packetSize == 0)
		return false;

	const auto nals = ParseHevcAnnexBNals(packetData, packetSize);
	if (nals.empty())
		return false;

	const AnnexBNal *existingVps = nullptr;
	const AnnexBNal *existingSps = nullptr;
	const AnnexBNal *existingPps = nullptr;
	for (const auto &nal : nals) {
		if (nal.nalType == 32 && !existingVps)
			existingVps = &nal;
		else if (nal.nalType == 33 && !existingSps)
			existingSps = &nal;
		else if (nal.nalType == 34 && !existingPps)
			existingPps = &nal;
	}

	const bool needVps = (!existingVps && !cachedVps.empty());
	const bool needSps = (!existingSps && !cachedSps.empty());
	const bool needPps = (!existingPps && !cachedPps.empty());
	if (!needVps && !needSps && !needPps)
		return false;

	outPacket.clear();
	outPacket.reserve(packetSize + cachedVps.size() + cachedSps.size() + cachedPps.size());

	size_t idx = 0;
	if (nals[0].nalType == 35) {
		outPacket.insert(outPacket.end(), packetData + nals[0].startOffset,
				 packetData + nals[0].endOffset);
		idx = 1;
	}

	auto emitOrInject = [&](const AnnexBNal *existing, const std::vector<uint8_t> &cached) {
		if (existing) {
			outPacket.insert(outPacket.end(), packetData + existing->startOffset,
					 packetData + existing->endOffset);
		} else if (!cached.empty()) {
			outPacket.insert(outPacket.end(), cached.begin(), cached.end());
		}
	};

	emitOrInject(existingVps, cachedVps);
	emitOrInject(existingSps, cachedSps);
	emitOrInject(existingPps, cachedPps);

	for (; idx < nals.size(); ++idx) {
		const auto &nal = nals[idx];
		if (&nal == existingVps || &nal == existingSps || &nal == existingPps)
			continue;
		outPacket.insert(outPacket.end(), packetData + nal.startOffset,
				 packetData + nal.endOffset);
	}
	return true;
}

VplEncoder::VplEncoder(LogCallback logger)
	: m_logger(std::move(logger)), m_ops(VplOps::Default())
{
}

VplEncoder::~VplEncoder() noexcept
{
	Close();
}

void VplEncoder::Log(LogLevel level, const std::string &msg) const noexcept
{
	if (!m_logger)
		return;
	try {
		m_logger(level, msg);
	} catch (...) {
	}
}

void VplEncoder::LogNoThrow(LogLevel level, const char *msg) const noexcept
{
	if (!m_logger || !msg)
		return;
	try {
		m_logger(level, std::string(msg));
	} catch (...) {
	}
}

void VplEncoder::SetFatal(const std::string &reason, std::string *errOut) noexcept
{
	m_fatalError = true;
	try {
		m_lastError = reason;
		if (errOut)
			*errOut = reason;
	} catch (...) {
	}
	Log(LogLevel::Error, reason);
}

void VplEncoder::SetFatalNoAlloc(const char *reason, std::string *errOut) noexcept
{
	m_fatalError = true;
	try {
		if (reason) {
			m_lastError.assign(reason);
			if (errOut)
				errOut->assign(reason);
		}
	} catch (...) {
	}
	LogNoThrow(LogLevel::Error, reason);
}

void VplEncoder::MarkFatalFromCallback(const char *reason) noexcept
{
	SetFatalNoAlloc(reason ? reason : "Exception in OBS encode callback", nullptr);
}

void VplEncoder::SimulateFatalStateForTest(const std::string &reason)
{
	m_fatalError = true;
	m_lastError = reason;
}

bool VplEncoder::CreateAndVerifyD3D11(const AdapterInfo &adapter, std::string *errOut)
{
	ComPtr<IDXGIAdapter1> dxgiAdapter;
	if (!FindDxgiAdapterByLuid(adapter.luid, dxgiAdapter, errOut))
		return false;

	const D3D_FEATURE_LEVEL featureLevels[] = {
		D3D_FEATURE_LEVEL_11_1,
		D3D_FEATURE_LEVEL_11_0,
	};
	D3D_FEATURE_LEVEL actualFl = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
				       D3D11_CREATE_DEVICE_VIDEO_SUPPORT, featureLevels,
				       static_cast<UINT>(std::size(featureLevels)),
				       D3D11_SDK_VERSION, &m_d3dDevice, &actualFl, &m_d3dContext);
	if (FAILED(hr) || !m_d3dDevice || !m_d3dContext) {
		std::ostringstream oss;
		oss << "D3D11CreateDevice failed for '" << adapter.displayLabel << "' (hr=0x"
		    << std::hex << static_cast<unsigned long>(hr) << ")";
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	ComPtr<IDXGIDevice> dxgiDev;
	ComPtr<IDXGIAdapter> boundAdapter;
	DXGI_ADAPTER_DESC boundDesc{};
	if (FAILED(m_d3dDevice.As(&dxgiDev)) || !dxgiDev ||
	    FAILED(dxgiDev->GetAdapter(&boundAdapter)) || !boundAdapter ||
	    FAILED(boundAdapter->GetDesc(&boundDesc))) {
		if (errOut)
			*errOut = "Failed to back-query D3D11 device adapter LUID";
		return false;
	}
	const uint64_t actualLuid = LuidToU64(boundDesc.AdapterLuid);
	if (actualLuid != adapter.luid) {
		std::ostringstream oss;
		oss << "D3D11 device LUID mismatch: expected 0x" << std::hex << adapter.luid
		    << ", got 0x" << actualLuid;
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	ComPtr<ID3D10Multithread> mt;
	if (FAILED(m_d3dContext.As(&mt)) || !mt) {
		if (errOut)
			*errOut = "Failed to query ID3D10Multithread on D3D11 device context";
		return false;
	}
	mt->SetMultithreadProtected(TRUE);
	return true;
}

bool VplEncoder::CreateAndVerifySession(const AdapterInfo &adapter, std::string *errOut)
{
	if (!VplRuntime::Instance().CreateSession(adapter.implIdx, &m_session, errOut))
		return false;
	m_sessionFromRuntime = true;

	mfxStatus st = MFXVideoCORE_SetHandle(m_session, MFX_HANDLE_D3D11_DEVICE, m_d3dDevice.Get());
	if (st != MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoCORE_SetHandle(D3D11_DEVICE) failed: " +
				  std::string(MfxStatusToString(st)) + " (" +
				  std::to_string(static_cast<int>(st)) + ")";
		}
		return false;
	}

	mfxVersion ver{};
	st = MFXQueryVersion(m_session, &ver);
	if (st != MFX_ERR_NONE || ver.Major < 2) {
		if (errOut) {
			*errOut = "MFXQueryVersion failed or API < 2.0 (status=" +
				  std::string(MfxStatusToString(st)) + ", ver=" +
				  std::to_string(ver.Major) + "." + std::to_string(ver.Minor) + ")";
		}
		return false;
	}

	mfxPlatform platform{};
	st = MFXVideoCORE_QueryPlatform(m_session, &platform);
	if (st != MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoCORE_QueryPlatform failed: " +
				  std::string(MfxStatusToString(st));
		}
		return false;
	}

	if (platform.DeviceId != 0 && platform.DeviceId != adapter.deviceId) {
		std::ostringstream oss;
		oss << "VPL session platform DeviceId mismatch: expected 0x" << std::hex
		    << adapter.deviceId << ", session reported 0x" << platform.DeviceId;
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	m_negotiated.apiMajor = ver.Major;
	m_negotiated.apiMinor = ver.Minor;
#pragma warning(push)
#pragma warning(disable : 4996)
	m_negotiated.platformCodeName = platform.CodeName;
#pragma warning(pop)
	m_negotiated.platformDeviceId = platform.DeviceId;

	std::ostringstream oss;
	oss << "Bound VPL session to '" << adapter.displayLabel << "' [" << adapter.persistentKey
	    << "], implIdx=" << adapter.implIdx << ", API=" << ver.Major << "." << ver.Minor
	    << ", platformCodeName=" << m_negotiated.platformCodeName << ", platformDeviceId=0x"
	    << std::hex << platform.DeviceId << ", D3D11 LUID=0x" << adapter.luid;
	Log(LogLevel::Info, oss.str());
	return true;
}

bool VplEncoder::NegotiateAndInitEncoder(const EncoderConfig &config, std::string *errOut)
{
	if (!ValidateNv12Dimensions(config.width, config.height, errOut))
		return false;
	if (config.fpsNum == 0 || config.fpsDen == 0) {
		if (errOut)
			*errOut = "Invalid video frame rate (fpsNum/fpsDen must be non-zero)";
		return false;
	}

	auto inRange = [&](const char *name, int64_t value, int64_t low, int64_t high) {
		if (value >= low && value <= high)
			return true;
		if (errOut)
			*errOut = std::string(name) + " must be in [" + std::to_string(low) + ", " +
				  std::to_string(high) + "], got " + std::to_string(value);
		return false;
	};
	const bool bitrateMode = config.rateControl == RateControlMode::CBR ||
				 config.rateControl == RateControlMode::VBR;
	if ((bitrateMode && !inRange("bitrate", config.targetBitrateKbps, 50, 200000)) ||
	    (config.rateControl == RateControlMode::VBR && !inRange("max_bitrate", config.maxBitrateKbps, 50, 200000)) ||
	    (config.rateControl == RateControlMode::CQP && !inRange("cqp", config.cqp, 1, 51)) ||
	    (config.rateControl == RateControlMode::ICQ && !inRange("icq_quality", config.icqQuality, 1, 51)) ||
	    !inRange("keyint_sec", config.keyintSec, 0, 20) || !inRange("bframes", config.bframes, 0, 3))
		return false;

	const mfxU16 reqRateControl = MapRateControl(config.rateControl);
	const mfxU16 reqLowPower = [&]() -> mfxU16 {
		switch (config.lowPower) {
		case LowPowerMode::Auto:
		case LowPowerMode::On:
			return MFX_CODINGOPTION_ON;
		case LowPowerMode::Off:
			return MFX_CODINGOPTION_OFF;
		}
		return MFX_CODINGOPTION_ON;
	}();

	mfxU16 reqAsyncDepth = 4;
	mfxU16 reqLaDepth = 0;
	if (config.latency == LatencyMode::UltraLow) {
		reqAsyncDepth = 1;
		reqLaDepth = 0;
	} else if (config.latency == LatencyMode::Low) {
		reqAsyncDepth = 4;
		if (reqRateControl == MFX_RATECONTROL_CBR || reqRateControl == MFX_RATECONTROL_VBR)
			reqLaDepth = 30;
	} else {
		reqAsyncDepth = 4;
		if (reqRateControl == MFX_RATECONTROL_CBR || reqRateControl == MFX_RATECONTROL_VBR)
			reqLaDepth = 60;
	}

	const mfxU16 gopPicSize = [&]() -> mfxU16 {
		if (config.keyintSec == 0)
			return 240;
		const double frames = std::round(
			static_cast<double>(config.keyintSec) *
			static_cast<double>(config.fpsNum) / static_cast<double>(config.fpsDen));
		const double clamped = std::clamp(frames, 1.0, 65535.0);
		return static_cast<mfxU16>(clamped);
	}();

	std::ostringstream request;
	request << "HEVC request: " << config.width << "x" << config.height
		<< " @" << config.fpsNum << "/" << config.fpsDen
		<< ", profile=" << config.profile << ", TU=" << config.targetUsage
		<< ", GOP=" << gopPicSize << ", B=" << config.bframes
		<< ", AsyncDepth=" << reqAsyncDepth << ", LookAheadDepth=" << reqLaDepth
		<< ", LowPower=" << LowPowerToString(reqLowPower)
		<< (config.lowPower == LowPowerMode::Auto ? " (auto)" : "")
		<< ", RC=" << RateControlToString(reqRateControl);
	if (bitrateMode) {
		request << ", targetKbps=" << config.targetBitrateKbps;
		if (reqRateControl == MFX_RATECONTROL_VBR)
			request << ", maxKbps=" << config.maxBitrateKbps;
	} else if (reqRateControl == MFX_RATECONTROL_ICQ)
		request << ", ICQ=" << config.icqQuality;
	else
		request << ", QP=" << config.cqp;
	Log(LogLevel::Info, request.str());
	if (config.rateControl == RateControlMode::VBR && config.maxBitrateKbps < config.targetBitrateKbps)
		Log(LogLevel::Warning, "VBR maximum below target, requesting target as maximum");

	struct AttemptSpec {
		mfxU16 lowPower;
		mfxU16 lookAheadDepth;
		const char *label;
	};

	std::vector<AttemptSpec> attempts;
	attempts.push_back({reqLowPower, reqLaDepth, "requested"});
	if (reqLaDepth > 0) {
		attempts.push_back({reqLowPower, 0, "lookahead=0(driver-default)"});
	}
	if (config.lowPower == LowPowerMode::Auto) {
		if (reqLaDepth > 0)
			attempts.push_back({MFX_CODINGOPTION_UNKNOWN, reqLaDepth, "low_power=unknown"});
		attempts.push_back(
			{MFX_CODINGOPTION_UNKNOWN, 0, "low_power=unknown+lookahead=0(driver-default)"});
	}

	auto buildParams = [&](const AttemptSpec &spec, mfxVideoParam &params,
			       mfxExtCodingOption2 &co2, mfxExtVideoSignalInfo &vsi,
			       mfxExtChromaLocInfo &chromaLoc, mfxExtHEVCParam &hevcParam,
			       std::vector<mfxExtBuffer *> &extBufs) {
		params = {};
		co2 = {};
		vsi = {};
		chromaLoc = {};
		hevcParam = {};
		extBufs.clear();

		params.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
		params.AsyncDepth = reqAsyncDepth;

		params.mfx.CodecId = MFX_CODEC_HEVC;
		params.mfx.CodecProfile = config.profile;
		params.mfx.TargetUsage = std::clamp<mfxU16>(config.targetUsage, MFX_TARGETUSAGE_1,
							    MFX_TARGETUSAGE_7);
		params.mfx.NumSlice = 0;
		params.mfx.IdrInterval = 1;
		params.mfx.GopPicSize = gopPicSize;
		params.mfx.GopRefDist = static_cast<mfxU16>(config.bframes + 1);
		params.mfx.LowPower = spec.lowPower;
		params.mfx.RateControlMethod = reqRateControl;

		params.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12;
		params.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
		params.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
		params.mfx.FrameInfo.FrameRateExtN = config.fpsNum;
		params.mfx.FrameInfo.FrameRateExtD = config.fpsDen;
		params.mfx.FrameInfo.CropX = 0;
		params.mfx.FrameInfo.CropY = 0;
		params.mfx.FrameInfo.CropW = static_cast<mfxU16>(config.width);
		params.mfx.FrameInfo.CropH = static_cast<mfxU16>(config.height);
		params.mfx.FrameInfo.Width = static_cast<mfxU16>(Align16(config.width));
		params.mfx.FrameInfo.Height = static_cast<mfxU16>(Align16(config.height));

		switch (reqRateControl) {
		case MFX_RATECONTROL_CBR:
		case MFX_RATECONTROL_VBR: {
			const auto target = static_cast<uint64_t>(config.targetBitrateKbps);
			const auto peak = reqRateControl == MFX_RATECONTROL_VBR
						  ? std::max(target, static_cast<uint64_t>(config.maxBitrateKbps))
						  : target;
			const auto mult = 1 + (peak - 1) / UINT16_MAX;
			const auto delay = target / 8;
			params.mfx.BRCParamMultiplier = static_cast<mfxU16>(mult);
			params.mfx.TargetKbps = static_cast<mfxU16>(target / mult);
			if (reqRateControl == MFX_RATECONTROL_VBR)
				params.mfx.MaxKbps = static_cast<mfxU16>(peak / mult);
			params.mfx.BufferSizeInKB = static_cast<mfxU16>(delay * 2 / mult);
			params.mfx.InitialDelayInKB = static_cast<mfxU16>(delay / mult);
			break;
		}
		case MFX_RATECONTROL_CQP: {
			const mfxU16 qp = static_cast<mfxU16>(config.cqp);
			params.mfx.QPI = qp;
			params.mfx.QPP = qp;
			params.mfx.QPB = qp;
			break;
		}
		case MFX_RATECONTROL_ICQ: {
			params.mfx.ICQQuality = static_cast<mfxU16>(config.icqQuality);
			break;
		}
		default:
			break;
		}

		co2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
		co2.Header.BufferSz = sizeof(co2);
		co2.RepeatPPS = static_cast<mfxU16>(
			config.repeatHeaders ? MFX_CODINGOPTION_ON : MFX_CODINGOPTION_OFF);
		if (config.bframes > 1)
			co2.BRefType = MFX_B_REF_PYRAMID;
		co2.LookAheadDepth = spec.lookAheadDepth;
		extBufs.push_back(&co2.Header);

		if ((config.width & 15u) != 0 || (config.height & 15u) != 0) {
			hevcParam.Header.BufferId = MFX_EXTBUFF_HEVC_PARAM;
			hevcParam.Header.BufferSz = sizeof(hevcParam);
			hevcParam.PicWidthInLumaSamples = static_cast<mfxU16>(config.width);
			hevcParam.PicHeightInLumaSamples = static_cast<mfxU16>(config.height);
			extBufs.push_back(&hevcParam.Header);
		}

		vsi.Header.BufferId = MFX_EXTBUFF_VIDEO_SIGNAL_INFO;
		vsi.Header.BufferSz = sizeof(vsi);
		vsi.VideoFormat = config.color.videoFormat;
		vsi.VideoFullRange = config.color.videoFullRange;
		vsi.ColourDescriptionPresent = 1;
		vsi.ColourPrimaries = config.color.colourPrimaries;
		vsi.TransferCharacteristics = config.color.transferCharacteristics;
		vsi.MatrixCoefficients = config.color.matrixCoefficients;
		extBufs.push_back(&vsi.Header);

		chromaLoc.Header.BufferId = MFX_EXTBUFF_CHROMA_LOC_INFO;
		chromaLoc.Header.BufferSz = sizeof(chromaLoc);
		chromaLoc.ChromaLocInfoPresentFlag = 1;
		chromaLoc.ChromaSampleLocTypeTopField = config.color.chromaSampleLocTop;
		chromaLoc.ChromaSampleLocTypeBottomField = config.color.chromaSampleLocBottom;
		extBufs.push_back(&chromaLoc.Header);

		params.ExtParam = extBufs.data();
		params.NumExtParam = static_cast<mfxU16>(extBufs.size());
	};

	std::string lastFailure;
	bool initialized = false;
	AttemptSpec usedAttempt = attempts[0];

	for (size_t i = 0; i < attempts.size(); ++i) {
		const auto &attempt = attempts[i];
		if (m_encodeInitialized) {
			const mfxStatus cSt = m_ops.encodeClose(m_session);
			if (cSt != MFX_ERR_NONE) {
				Log(LogLevel::Warning,
				    "MFXVideoENCODE_Close before retry returned " +
					    std::string(MfxStatusToString(cSt)));
			}
			m_encodeInitialized = false;
		}

		mfxVideoParam inParams{};
		mfxExtCodingOption2 inCo2{};
		mfxExtVideoSignalInfo inVsi{};
		mfxExtChromaLocInfo inChroma{};
		mfxExtHEVCParam inHevc{};
		std::vector<mfxExtBuffer *> inExt;
		buildParams(attempt, inParams, inCo2, inVsi, inChroma, inHevc, inExt);

		mfxVideoParam outParams{};
		mfxExtCodingOption2 outCo2{};
		mfxExtVideoSignalInfo outVsi{};
		mfxExtChromaLocInfo outChroma{};
		mfxExtHEVCParam outHevc{};
		std::vector<mfxExtBuffer *> outExt;
		buildParams(attempt, outParams, outCo2, outVsi, outChroma, outHevc, outExt);

		mfxStatus qSt = MFXVideoENCODE_Query(m_session, &inParams, &outParams);
		if (qSt == MFX_WRN_PARTIAL_ACCELERATION) {
			lastFailure = "MFXVideoENCODE_Query returned MFX_WRN_PARTIAL_ACCELERATION "
				      "(refusing partial/software acceleration fallback)";
			break;
		}
		if (qSt < MFX_ERR_NONE) {
			lastFailure = "MFXVideoENCODE_Query [" + std::string(attempt.label) +
				      "] failed: " + MfxStatusToString(qSt) + " (" +
				      std::to_string(static_cast<int>(qSt)) + ")";
			if (IsConfigClassFailure(qSt) && (i + 1 < attempts.size())) {
				Log(LogLevel::Warning,
				    lastFailure + "; retrying next bounded configuration");
				continue;
			}
			break;
		}

		if (outParams.mfx.CodecId != MFX_CODEC_HEVC ||
		    outParams.mfx.RateControlMethod != reqRateControl ||
		    outParams.mfx.FrameInfo.FourCC != MFX_FOURCC_NV12 ||
		    outParams.mfx.FrameInfo.CropW != static_cast<mfxU16>(config.width) ||
		    outParams.mfx.FrameInfo.CropH != static_cast<mfxU16>(config.height)) {
			std::ostringstream oss;
			oss << "MFXVideoENCODE_Query unexpectedly mutated core contract: codec="
			    << outParams.mfx.CodecId << " rc=" << outParams.mfx.RateControlMethod
			    << " fourcc=" << outParams.mfx.FrameInfo.FourCC
			    << " crop=" << outParams.mfx.FrameInfo.CropW << "x"
			    << outParams.mfx.FrameInfo.CropH;
			lastFailure = oss.str();
			break;
		}

		mfxStatus iSt = MFXVideoENCODE_Init(m_session, &outParams);
		if (iSt == MFX_WRN_PARTIAL_ACCELERATION) {
			(void)m_ops.encodeClose(m_session);
			lastFailure = "MFXVideoENCODE_Init returned MFX_WRN_PARTIAL_ACCELERATION "
				      "(refusing partial/software acceleration fallback)";
			break;
		}
		if (iSt < MFX_ERR_NONE) {
			const mfxStatus cSt = m_ops.encodeClose(m_session);
			lastFailure = "MFXVideoENCODE_Init [" + std::string(attempt.label) +
				      "] failed: " + MfxStatusToString(iSt) + " (" +
				      std::to_string(static_cast<int>(iSt)) +
				      "), cleanupClose=" + MfxStatusToString(cSt);
			// Strictly scoped driver quirk (S2): Intel Arc drivers (e.g., B580 32.0.101.9175)
			// return MFX_ERR_NULL_PTR (-2) from Init ONLY when LookAheadDepth > 0 is requested
			// under CBR/VBR + LowPower=ON even though all parameter pointers are verified non-null.
			const bool retryableLaInitQuirk =
				(iSt == MFX_ERR_NULL_PTR &&
				 (reqRateControl == MFX_RATECONTROL_CBR ||
				  reqRateControl == MFX_RATECONTROL_VBR) &&
				 attempt.lowPower == MFX_CODINGOPTION_ON &&
				 attempt.lookAheadDepth > 0);
			if ((IsConfigClassFailure(iSt) || retryableLaInitQuirk) &&
			    (i + 1 < attempts.size())) {
				Log(LogLevel::Warning,
				    lastFailure + " [RC=" + RateControlToString(reqRateControl) +
					    ", LowPower=" + LowPowerToString(attempt.lowPower) +
					    ", LookAheadDepth=" +
					    std::to_string(attempt.lookAheadDepth) +
					    "]; retrying next bounded configuration");
				continue;
			}
			break;
		}

		if (qSt > 0 || iSt > 0)
			Log(LogLevel::Warning, "HEVC status (" + std::string(attempt.label) +
						       "): Query=" + std::to_string(qSt) +
						       ", Init=" + std::to_string(iSt));
		m_encodeInitialized = true;
		usedAttempt = attempt;
		initialized = true;
		if (i > 0) {
			Log(LogLevel::Warning, "Encoder initialized with bounded fallback '" +
						       std::string(attempt.label) +
						       "' after previous attempt failed: " +
						       lastFailure);
		}
		break;
	}

	if (!initialized) {
		if (errOut)
			*errOut = lastFailure.empty() ? "MFXVideoENCODE_Init failed" : lastFailure;
		return false;
	}

	// Read back actual negotiated parameters + VUI via GetVideoParam.
	mfxVideoParam actual{};
	mfxExtCodingOption2 actualCo2{};
	actualCo2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
	actualCo2.Header.BufferSz = sizeof(actualCo2);
	mfxExtVideoSignalInfo actualVsi{};
	actualVsi.Header.BufferId = MFX_EXTBUFF_VIDEO_SIGNAL_INFO;
	actualVsi.Header.BufferSz = sizeof(actualVsi);
	mfxExtBuffer *actualExt[] = {&actualCo2.Header, &actualVsi.Header};
	actual.ExtParam = actualExt;
	actual.NumExtParam = 2;

	mfxStatus gSt = MFXVideoENCODE_GetVideoParam(m_session, &actual);
	if (gSt < MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoENCODE_GetVideoParam failed: " +
				  std::string(MfxStatusToString(gSt));
		}
		return false;
	}

	if (actual.mfx.CodecId != MFX_CODEC_HEVC ||
	    actual.mfx.RateControlMethod != reqRateControl ||
	    actual.mfx.FrameInfo.FourCC != MFX_FOURCC_NV12 ||
	    (actual.mfx.FrameInfo.CropW != 0 &&
	     actual.mfx.FrameInfo.CropW != static_cast<mfxU16>(config.width)) ||
	    (actual.mfx.FrameInfo.CropH != 0 &&
	     actual.mfx.FrameInfo.CropH != static_cast<mfxU16>(config.height))) {
		std::ostringstream oss;
		oss << "MFXVideoENCODE_GetVideoParam detected unintended contract mutation: "
		    << "codec=" << actual.mfx.CodecId
		    << " rc=" << RateControlToString(actual.mfx.RateControlMethod)
		    << " fourcc=" << actual.mfx.FrameInfo.FourCC
		    << " crop=" << actual.mfx.FrameInfo.CropW << "x"
		    << actual.mfx.FrameInfo.CropH;
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	if (config.lowPower != LowPowerMode::Auto && actual.mfx.LowPower != reqLowPower) {
		Log(LogLevel::Warning,
		    "Driver overrode explicit LowPower request: requested=" +
			    std::string(LowPowerToString(reqLowPower)) +
			    ", effective=" + LowPowerToString(actual.mfx.LowPower));
	}
	if (reqLaDepth > 0 && actualCo2.LookAheadDepth != reqLaDepth) {
		Log(LogLevel::Warning,
		    "LookAheadDepth adjusted during negotiation: requested=" +
			    std::to_string(reqLaDepth) +
			    ", effective=" + std::to_string(actualCo2.LookAheadDepth) +
			    " (attempt=" + usedAttempt.label + ")");
	}

	const mfxU16 mult = std::max<mfxU16>(1, actual.mfx.BRCParamMultiplier);
	const size_t initialSlotBytes = ComputeInitialBitstreamSize(
		config.width, config.height, actual.mfx.BufferSizeInKB, mult);

	m_negotiated.lowPower = actual.mfx.LowPower;
	m_negotiated.targetUsage = actual.mfx.TargetUsage;
	m_negotiated.rateControl = actual.mfx.RateControlMethod;
	m_negotiated.asyncDepth = std::max<mfxU16>(1, actual.AsyncDepth);
	m_negotiated.lookAheadDepth = actualCo2.LookAheadDepth;
	m_negotiated.gopPicSize = actual.mfx.GopPicSize;
	m_negotiated.gopRefDist = actual.mfx.GopRefDist;
	m_negotiated.idrInterval = actual.mfx.IdrInterval;
	m_negotiated.repeatPps = actualCo2.RepeatPPS;
	m_negotiated.bufferSizeInKB = actual.mfx.BufferSizeInKB;
	m_negotiated.brcParamMultiplier = mult;
	m_negotiated.initialSlotBytes = initialSlotBytes;

	std::ostringstream logOss;
	const auto &info = actual.mfx.FrameInfo;
	logOss << "Negotiated HEVC params: crop=" << info.CropW << "x" << info.CropH << " @"
	       << info.FrameRateExtN << "/" << info.FrameRateExtD
	       << ", profile=" << actual.mfx.CodecProfile
	       << ", RC=" << RateControlToString(actual.mfx.RateControlMethod)
	       << ", TU=" << actual.mfx.TargetUsage
	       << ", LowPower=" << LowPowerToString(actual.mfx.LowPower)
	       << ", AsyncDepth=" << actual.AsyncDepth
	       << ", LookAheadDepth=" << actualCo2.LookAheadDepth
	       << ", GopPicSize=" << actual.mfx.GopPicSize
	       << ", GopRefDist=" << actual.mfx.GopRefDist
	       << ", IdrInterval=" << actual.mfx.IdrInterval
	       << ", RepeatPPS=" << actualCo2.RepeatPPS
	       << ", VUI(full=" << actualVsi.VideoFullRange
	       << ",cp=" << actualVsi.ColourPrimaries
	       << ",tc=" << actualVsi.TransferCharacteristics
	       << ",mc=" << actualVsi.MatrixCoefficients << ")"
	       << ", BRefType=" << actualCo2.BRefType;
	// Rate-control fields share storage. Only interpret the active union members.
	const uint32_t scale = mult;
	if (bitrateMode) {
		logOss << ", targetKbps=" << actual.mfx.TargetKbps * scale;
		if (reqRateControl == MFX_RATECONTROL_VBR)
			logOss << ", maxKbps=" << actual.mfx.MaxKbps * scale;
		logOss << ", initialDelayKB=" << actual.mfx.InitialDelayInKB * scale;
	} else if (reqRateControl == MFX_RATECONTROL_ICQ)
		logOss << ", ICQ=" << actual.mfx.ICQQuality;
	else
		logOss << ", QP(I/P/B)=" << actual.mfx.QPI << "/" << actual.mfx.QPP << "/" << actual.mfx.QPB;
	logOss << ", bufferKB=" << actual.mfx.BufferSizeInKB * scale
	       << ", BRCParamMultiplier=" << mult << ", initialSlotBytes=" << initialSlotBytes;
	Log(LogLevel::Info, logOss.str());

	const uint32_t poolSize = std::max<uint32_t>(4u, static_cast<uint32_t>(m_negotiated.asyncDepth));
	return AllocateTaskPool(initialSlotBytes, poolSize, errOut);
}

bool VplEncoder::ExtractHeaders(std::string *errOut)
{
	m_vps.clear();
	m_sps.clear();
	m_pps.clear();
	m_extraData.clear();

	std::vector<mfxU8> vpsBuf(1024, 0);
	std::vector<mfxU8> spsBuf(1024, 0);
	std::vector<mfxU8> ppsBuf(1024, 0);

	mfxExtCodingOptionVPS extVps{};
	extVps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_VPS;
	extVps.Header.BufferSz = sizeof(extVps);
	extVps.VPSBuffer = vpsBuf.data();
	extVps.VPSBufSize = static_cast<mfxU16>(vpsBuf.size());

	mfxExtCodingOptionSPSPPS extSpsPps{};
	extSpsPps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_SPSPPS;
	extSpsPps.Header.BufferSz = sizeof(extSpsPps);
	extSpsPps.SPSBuffer = spsBuf.data();
	extSpsPps.SPSBufSize = static_cast<mfxU16>(spsBuf.size());
	extSpsPps.PPSBuffer = ppsBuf.data();
	extSpsPps.PPSBufSize = static_cast<mfxU16>(ppsBuf.size());

	mfxExtBuffer *extBufs[] = {&extVps.Header, &extSpsPps.Header};
	mfxVideoParam headerParams{};
	headerParams.ExtParam = extBufs;
	headerParams.NumExtParam = 2;

	mfxStatus st = MFXVideoENCODE_GetVideoParam(m_session, &headerParams);
	if (st < MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoENCODE_GetVideoParam(VPS/SPS/PPS) failed: " +
				  std::string(MfxStatusToString(st));
		}
		return false;
	}

	if (extVps.VPSBufSize > vpsBuf.size() || extSpsPps.SPSBufSize > spsBuf.size() ||
	    extSpsPps.PPSBufSize > ppsBuf.size()) {
		if (errOut)
			*errOut = "VPL reported header buffer size larger than allocated capacity";
		return false;
	}

	SplitHevcParameterSets(vpsBuf.data(), extVps.VPSBufSize, m_vps, m_sps, m_pps);
	SplitHevcParameterSets(spsBuf.data(), extSpsPps.SPSBufSize, m_vps, m_sps, m_pps);
	SplitHevcParameterSets(ppsBuf.data(), extSpsPps.PPSBufSize, m_vps, m_sps, m_pps);

	if (m_vps.empty() && extVps.VPSBufSize > 0)
		m_vps.assign(vpsBuf.begin(), vpsBuf.begin() + extVps.VPSBufSize);
	if (m_sps.empty() && extSpsPps.SPSBufSize > 0)
		m_sps.assign(spsBuf.begin(), spsBuf.begin() + extSpsPps.SPSBufSize);
	if (m_pps.empty() && extSpsPps.PPSBufSize > 0)
		m_pps.assign(ppsBuf.begin(), ppsBuf.begin() + extSpsPps.PPSBufSize);

	if (m_vps.empty() || m_sps.empty() || m_pps.empty()) {
		std::ostringstream oss;
		oss << "Incomplete HEVC headers from GetVideoParam: VPS=" << m_vps.size()
		    << " SPS=" << m_sps.size() << " PPS=" << m_pps.size();
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	m_extraData.reserve(m_vps.size() + m_sps.size() + m_pps.size());
	m_extraData.insert(m_extraData.end(), m_vps.begin(), m_vps.end());
	m_extraData.insert(m_extraData.end(), m_sps.begin(), m_sps.end());
	m_extraData.insert(m_extraData.end(), m_pps.begin(), m_pps.end());

	Log(LogLevel::Info, "Extracted HEVC headers: VPS=" + std::to_string(m_vps.size()) +
				    "B, SPS=" + std::to_string(m_sps.size()) +
				    "B, PPS=" + std::to_string(m_pps.size()) +
				    "B, total extra_data=" + std::to_string(m_extraData.size()) +
				    "B");
	return true;
}

bool VplEncoder::AllocateTaskPool(size_t initialSlotBytes, uint32_t poolSize, std::string *errOut)
{
	m_slots.clear();
	m_inFlightOrder.clear();
	m_pendingPackets.clear();
	m_acceptedFrames = 0;
	m_pendingBytes = 0;
	// Explicit pipeline-derived pending packet FIFO bound (B3).
	m_maxPendingPackets = static_cast<size_t>(poolSize) * 2u + 4u;

	try {
		m_slots.resize(poolSize);
		for (auto &slot : m_slots) {
			slot.buffer.resize(initialSlotBytes);
			slot.BindBitstream();
			slot.syncp = nullptr;
		}
	} catch (const std::bad_alloc &) {
		m_slots.clear();
		if (errOut)
			*errOut = "Out of memory allocating encoder bitstream task pool";
		return false;
	}
	return true;
}

bool VplEncoder::Init(const AdapterInfo &adapter, const EncoderConfig &config, std::string *errOut)
{
	Close();
	m_ops = VplOps::Default();
	m_adapter = adapter;
	m_config = config;
	m_negotiated = {};
	m_fatalError = false;
	m_lastError.clear();

	if (!CreateAndVerifyD3D11(adapter, errOut) ||
	    !CreateAndVerifySession(adapter, errOut) ||
	    !NegotiateAndInitEncoder(config, errOut) ||
	    !ExtractHeaders(errOut)) {
		Close();
		return false;
	}
	return true;
}

bool VplEncoder::InitForUnitTest(const EncoderConfig &config, uint32_t asyncDepth,
				 size_t initialSlotBytes, VplOps ops, std::string *errOut)
{
	Close();
	if (!ValidateNv12Dimensions(config.width, config.height, errOut))
		return false;

	m_ops = std::move(ops);
	if (!m_ops.sleepMs)
		m_ops.sleepMs = [](uint32_t) {};
	m_adapter = {};
	m_adapter.displayLabel = "UnitTestAdapter";
	m_config = config;
	m_negotiated = {};
	m_negotiated.asyncDepth = static_cast<uint16_t>(std::max<uint32_t>(1u, asyncDepth));
	m_negotiated.initialSlotBytes = initialSlotBytes;
	m_fatalError = false;
	m_lastError.clear();
	m_session = reinterpret_cast<mfxSession>(static_cast<uintptr_t>(0x1));
	m_sessionFromRuntime = false;
	m_encodeInitialized = true;

	const uint32_t poolSize = std::max<uint32_t>(4u, m_negotiated.asyncDepth);
	return AllocateTaskPool(initialSlotBytes, poolSize, errOut);
}

bool VplEncoder::GrowIdleSlotBuffer(TaskSlot &slot, std::string *errOut)
{
	if (slot.syncp != nullptr) {
		SetFatal("Refusing to grow bitstream buffer of an in-flight task slot", errOut);
		return false;
	}
	const auto nextSize = ComputeNextBitstreamSize(slot.buffer.size(), kMaxBitstreamBufferBytes);
	if (!nextSize.has_value()) {
		SetFatal("Bitstream buffer reached maximum safe capacity (" +
				 std::to_string(kMaxBitstreamBufferBytes) + " bytes)",
			 errOut);
		return false;
	}
	try {
		slot.buffer.resize(*nextSize);
		slot.BindBitstream();
		Log(LogLevel::Warning,
		    "Grew idle bitstream slot buffer to " + std::to_string(*nextSize) + " bytes");
		return true;
	} catch (const std::bad_alloc &) {
		SetFatalNoAlloc("Out of memory growing bitstream slot buffer", errOut);
		return false;
	}
}

bool VplEncoder::SyncOldestAndEnqueuePacket(NoProgressBudget &budget,
					  std::string *errOut)
{
	TaskSlot &slot = m_slots[m_inFlightOrder.front()];
	if (!slot.syncp) {
		SetFatal("Internal state error: attempted to sync an idle slot", errOut);
		return false;
	}

	while (true) {
		const uint32_t rem = budget.RemainingMs();
		if (rem == 0) {
			SetFatal("MFXVideoCORE_SyncOperation timed out after " +
					 std::to_string(m_config.noProgressTimeoutMs) +
					 " ms with no forward progress on '" +
					 m_adapter.displayLabel + "'",
				 errOut);
			return false;
		}
		const mfxU32 waitSlice = std::min<mfxU32>(rem, 1000u);
		mfxStatus st = m_ops.syncOp(m_session, slot.syncp, waitSlice);
		if (st == MFX_WRN_IN_EXECUTION) {
			// Still executing: NOT forward progress, and MUST NOT touch/resize slot.buffer!
			continue;
		}
		if (st != MFX_ERR_NONE) {
			// Keep the sync point intact on error so Close() accurately sees unfinished state
			// and terminates the session safely via MFXVideoENCODE_Close / MFXClose.
			SetFatal("MFXVideoCORE_SyncOperation failed on '" + m_adapter.displayLabel +
					 "': " + MfxStatusToString(st) + " (" +
					 std::to_string(static_cast<int>(st)) + ")",
				 errOut);
			return false;
		}

		// Sync completed cleanly: release slot ownership from in-flight ring.
		slot.syncp = nullptr;
		m_inFlightOrder.pop_front();

		const size_t offset = static_cast<size_t>(slot.bs.DataOffset);
		const size_t length = static_cast<size_t>(slot.bs.DataLength);
		if (offset > slot.buffer.size() || length > slot.buffer.size() - offset) {
			SetFatal("Invalid VPL bitstream bounds: DataOffset=" +
					 std::to_string(offset) +
					 " DataLength=" + std::to_string(length) +
					 " bufferSize=" + std::to_string(slot.buffer.size()),
				 errOut);
			return false;
		}
		if (length == 0) {
			// B3: Do not silently swallow a zero-length synced encode output.
			SetFatal("MFXVideoCORE_SyncOperation succeeded with zero DataLength on '" +
					 m_adapter.displayLabel + "'",
				 errOut);
			return false;
		}

		if (slot.bs.TimeStamp == static_cast<mfxU64>(MFX_TIMESTAMP_UNKNOWN) ||
		    slot.bs.DecodeTimeStamp == MFX_TIMESTAMP_UNKNOWN) {
			SetFatal("Synchronized bitstream has unknown PTS or DTS", errOut);
			return false;
		}

		// Enforce explicit pipeline-derived pending queue bounds (B3).
		if (m_pendingPackets.size() >= m_maxPendingPackets ||
		    m_pendingBytes > kMaxPendingPacketBytes ||
		    length > kMaxPendingPacketBytes - m_pendingBytes) {
			SetFatal("Pending packet FIFO exceeded bounded limit (count=" +
					 std::to_string(m_pendingPackets.size()) + "/" +
					 std::to_string(m_maxPendingPackets) + ", bytes=" +
					 std::to_string(m_pendingBytes + length) + "/" +
					 std::to_string(kMaxPendingPacketBytes) + ")",
				 errOut);
			return false;
		}

		// B4: Catch std::bad_alloc during packet copy/enqueue so exceptions never escape into C.
		try {
			EncodedPacket pkt{};
			pkt.frameType = slot.bs.FrameType;
			pkt.keyframe = (slot.bs.FrameType & MFX_FRAMETYPE_IDR) != 0;
			pkt.pts = TsMfxToObs(static_cast<int64_t>(slot.bs.TimeStamp),
					     m_config.fpsNum, m_config.fpsDen);
			pkt.dts = TsMfxToObs(static_cast<int64_t>(slot.bs.DecodeTimeStamp),
					     m_config.fpsNum, m_config.fpsDen);

			const uint8_t *rawPtr = slot.buffer.data() + offset;
			if (m_config.repeatHeaders && pkt.keyframe) {
				std::vector<uint8_t> rewritten;
				if (EnsureHevcIdrParameterSets(rawPtr, length, m_vps, m_sps, m_pps,
							       rewritten)) {
					pkt.data = std::move(rewritten);
				} else {
					pkt.data.assign(rawPtr, rawPtr + length);
				}
			} else {
				pkt.data.assign(rawPtr, rawPtr + length);
			}
			const size_t pktBytes = pkt.data.size();
			// Injected VPS/SPS/PPS also count against the pending FIFO.
			if (pktBytes > kMaxPendingPacketBytes - m_pendingBytes) {
				SetFatal("Encoded packet with parameter sets exceeds pending byte limit", errOut);
				return false;
			}
			m_pendingPackets.push_back(std::move(pkt));
			m_pendingBytes += pktBytes;
		} catch (const std::bad_alloc &) {
			SetFatalNoAlloc("Out of memory copying encoded packet into pending FIFO",
					errOut);
			return false;
		}

		slot.bs.DataOffset = 0;
		slot.bs.DataLength = 0;
		// Real packet produced: record forward progress.
		budget.RecordProgress();
		return true;
	}
}

bool VplEncoder::HandleBusySyncPoint(mfxSyncPoint syncp, NoProgressBudget &budget,
				     std::string *errOut)
{
	// B3: Separate BUSY wait from newly submitted output tasks.
	// 1. If `syncp` belongs to a known in-flight slot, drain in strict FIFO decode order up through
	//    that slot so output ordering and slot ownership are never violated.
	for (size_t pos = 0; pos < m_inFlightOrder.size(); ++pos) {
		const size_t slotIdx = m_inFlightOrder[pos];
		if (m_slots[slotIdx].syncp == syncp) {
			const size_t toSync = pos + 1;
			for (size_t k = 0; k < toSync; ++k) {
				if (!SyncOldestAndEnqueuePacket(budget, errOut)) {
					return false;
				}
			}
			return true;
		}
	}

	// 2. Otherwise `syncp` is an unknown/external BUSY barrier point: synchronize it ONLY as a wait
	//    barrier within the remaining budget. NEVER bind it to an idle slot, NEVER fabricate packet
	//    bytes from the idle slot, and NEVER reset the no-progress budget (no frame accepted/emitted).
	while (true) {
		const uint32_t rem = budget.RemainingMs();
		if (rem == 0) {
			SetFatal("MFX_WRN_DEVICE_BUSY external sync point timed out after " +
					 std::to_string(m_config.noProgressTimeoutMs) +
					 " ms with no forward progress",
				 errOut);
			return false;
		}
		const mfxU32 waitSlice = std::min<mfxU32>(rem, 1000u);
		mfxStatus st = m_ops.syncOp(m_session, syncp, waitSlice);
		if (st == MFX_WRN_IN_EXECUTION)
			continue;
		if (st == MFX_ERR_NONE)
			return true;
		SetFatal("MFX_WRN_DEVICE_BUSY external SyncOperation failed: " +
				 std::string(MfxStatusToString(st)) + " (" +
				 std::to_string(static_cast<int>(st)) + ")",
			 errOut);
		return false;
	}
}

bool VplEncoder::PopPendingToOutput(EncodedPacket **outPacket, bool *receivedPacket) noexcept
{
	if (m_pendingPackets.empty()) {
		if (outPacket)
			*outPacket = nullptr;
		if (receivedPacket)
			*receivedPacket = false;
		return false;
	}
	const size_t frontBytes = m_pendingPackets.front().data.size();
	m_outputPacket = std::move(m_pendingPackets.front());
	m_pendingPackets.pop_front();
	m_pendingBytes = (m_pendingBytes >= frontBytes) ? (m_pendingBytes - frontBytes) : 0;
	if (outPacket)
		*outPacket = &m_outputPacket;
	if (receivedPacket)
		*receivedPacket = true;
	return true;
}

bool VplEncoder::EncodeFrame(const RawNv12Frame &frame, EncodedPacket **outPacket,
			     bool *receivedPacket, std::string *errOut)
{
	return EncodeFrameInternal(frame.obsPts, &frame, nullptr, nullptr, outPacket, receivedPacket,
			   errOut);
}

bool VplEncoder::PrepareStagedUpload(std::string *errOut)
{
	if (!IsReady()) {
		SetFatal("Cannot prepare staged upload before encoder initialization", errOut);
		return false;
	}
	// First touch an ordinary temporary resource before OBS starts consuming frames.
	// No VPL surface, synthetic encoder submission or persistent resource is involved.
	const ULONGLONG started = GetTickCount64();
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = m_config.width;
	desc.Height = m_config.height;
	desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
	desc.Format = DXGI_FORMAT_NV12;
	desc.Usage = D3D11_USAGE_DEFAULT;
	ComPtr<ID3D11Texture2D> texture;
	HRESULT result = m_d3dDevice->CreateTexture2D(&desc, nullptr, &texture);
	if (FAILED(result)) {
		SetFatal("Cannot create staged-upload preparation texture (HRESULT=" +
			std::to_string(static_cast<uint32_t>(result)) + ")", errOut);
		return false;
	}
	ComPtr<ID3D11Query> event;
	D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
	result = m_d3dDevice->CreateQuery(&query, &event);
	if (FAILED(result)) {
		SetFatal("Cannot create staged-upload preparation event (HRESULT=" +
			std::to_string(static_cast<uint32_t>(result)) + ")", errOut);
		return false;
	}
	std::vector<uint8_t> gray(size_t(desc.Width) * desc.Height * 3 / 2, 128);
	m_d3dContext->UpdateSubresource(texture.Get(), 0, nullptr, gray.data(), desc.Width, 0);
	m_d3dContext->End(event.Get());
	m_d3dContext->Flush();
	const ULONGLONG waitStarted = GetTickCount64();
	while ((result = m_d3dContext->GetData(event.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) {
		if (GetTickCount64() - waitStarted >= 2000) {
			SetFatal("Staged-upload preparation event timed out", errOut);
			return false;
		}
		Sleep(1);
	}
	if (result != S_OK) {
		SetFatal("Staged-upload preparation event failed (HRESULT=" +
			std::to_string(static_cast<uint32_t>(result)) + ")", errOut);
		return false;
	}
	Log(LogLevel::Info, "Staged upload prepared (ms=" + std::to_string(GetTickCount64() - started) + ")");
	return true;
}

bool VplEncoder::EncodeStagedFrame(const StagedNv12Texture &frame, EncodedPacket **outPacket,
				   bool *receivedPacket, std::string *errOut)
{
	return EncodeFrameInternal(frame.obsPts, nullptr, nullptr, &frame, outPacket, receivedPacket,
			   errOut);
}

bool VplEncoder::EncodeTexture(const SharedNv12Texture &texture, EncodedPacket **outPacket,
			       bool *receivedPacket, std::string *errOut)
{
	return EncodeFrameInternal(texture.obsPts, nullptr, &texture, nullptr, outPacket, receivedPacket,
			   errOut);
}

bool VplEncoder::CopySharedTexture(const SharedNv12Texture &texture, mfxFrameSurface1 *surf,
				   NoProgressBudget &budget, std::string *errOut)
{
	ComPtr<ID3D11Texture2D> inputTexture;
	HRESULT hr = m_d3dDevice->OpenSharedResource(texture.sharedHandle,
						    IID_PPV_ARGS(&inputTexture));
	if (FAILED(hr)) {
		SetFatal("ID3D11Device::OpenSharedResource failed (HRESULT=" +
			 std::to_string(static_cast<uint32_t>(hr)) + ")", errOut);
		return false;
	}

	D3D11_TEXTURE2D_DESC inputDesc{};
	inputTexture->GetDesc(&inputDesc);
	if (inputDesc.Format != DXGI_FORMAT_NV12 || inputDesc.Width != m_config.width ||
	    inputDesc.Height != m_config.height || inputDesc.ArraySize != 1 ||
	    inputDesc.MipLevels != 1 || inputDesc.SampleDesc.Count != 1) {
		SetFatal("OBS shared texture does not satisfy the NV12 dimensions/sample contract",
			 errOut);
		return false;
	}

	ComPtr<IDXGIKeyedMutex> keyedMutex;
	hr = inputTexture.As(&keyedMutex);
	if (FAILED(hr) || !keyedMutex) {
		SetFatal("OBS shared texture does not expose IDXGIKeyedMutex", errOut);
		return false;
	}
	mfxHDL nativeHandle = nullptr;
	mfxResourceType resourceType{};
	mfxStatus nativeStatus = surf->FrameInterface->GetNativeHandle
				 ? surf->FrameInterface->GetNativeHandle(surf, &nativeHandle,
								 &resourceType)
				 : MFX_ERR_UNSUPPORTED;
	auto *destination = (nativeStatus == MFX_ERR_NONE &&
			     resourceType == MFX_RESOURCE_DX11_TEXTURE)
				    ? static_cast<ID3D11Texture2D *>(nativeHandle)
				    : nullptr;
	if (!destination) {
		SetFatal("VPL surface has no native D3D11 texture handle", errOut);
		return false;
	}

	ComPtr<ID3D11Device> owner;
	destination->GetDevice(&owner);
	if (!SameDevice(owner, m_d3dDevice)) {
		SetFatal("VPL native texture belongs to a different D3D11 device", errOut);
		return false;
	}

	const UINT width = inputDesc.Width;
	const UINT height = inputDesc.Height;
	const UINT frameWidth = surf->Info.Width;
	const UINT frameHeight = surf->Info.Height;
	D3D11_TEXTURE2D_DESC desc{};
	destination->GetDesc(&desc);
	if (surf->Data.Locked || surf->Info.FourCC != MFX_FOURCC_NV12 || surf->Info.CropX || surf->Info.CropY ||
	    desc.ArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
	    desc.Format != DXGI_FORMAT_NV12 || frameWidth < width || frameHeight < height ||
	    frameWidth > desc.Width || frameHeight > desc.Height ||
	    frameWidth > Align16(width) || frameHeight > Align16(height) ||
	    (frameWidth | frameHeight) & 1u) {
		SetFatal("VPL native texture has incompatible NV12 layout, crop or lock state", errOut);
		return false;
	}

	// OBS can block its render thread waiting for this same resource. Allow a
	// transient scheduling stall, but do not spend the VPL 60 s budget here.
	constexpr DWORD maxMutexWaitMs = 1000;
	hr = keyedMutex->AcquireSync(texture.lockKey, std::min<uint32_t>(maxMutexWaitMs, budget.RemainingMs()));
	if (hr != S_OK) {
		if (hr == WAIT_TIMEOUT)
			SetFatal("OBS texture keyed mutex timed out", errOut);
		else if (hr == WAIT_ABANDONED)
			SetFatal("OBS texture keyed mutex abandoned; shared resource must be recreated", errOut);
		else
			SetFatal("IDXGIKeyedMutex::AcquireSync failed (HRESULT=" +
					 std::to_string(static_cast<uint32_t>(hr)) + ")", errOut);
		return false;
	}

	// Only non-throwing D3D calls between acquisition and release. Initialize
	// coded-frame padding with adjacent NV12 strips, keeping boxes chroma-aligned.
	auto copy = [&](UINT x, UINT y, UINT left, UINT top, UINT right, UINT bottom) noexcept {
		D3D11_BOX box{left, top, 0, right, bottom, 1};
		m_d3dContext->CopySubresourceRegion(destination, 0, x, y, 0, inputTexture.Get(), 0, &box);
	};
	copy(0, 0, 0, 0, width, height);
	const UINT padW = frameWidth - width;
	const UINT padH = frameHeight - height;
	if (padW)
		copy(width, 0, width - padW, 0, width, height);
	if (padH) {
		copy(0, height, 0, height - padH, width, height);
		if (padW)
			copy(width, height, width - padW, height - padH, width, height);
	}

	hr = keyedMutex->ReleaseSync(texture.nextKey);
	if (hr != S_OK) {
		SetFatal("IDXGIKeyedMutex::ReleaseSync failed (HRESULT=" +
				 std::to_string(static_cast<uint32_t>(hr)) + ")", errOut);
		return false;
	}
	*texture.returnedKey = texture.nextKey;
	return true;
}

bool VplEncoder::CopyRawFrame(const RawNv12Frame &frame, mfxFrameSurface1 *surface,
			      std::string *errOut)
{
	const auto *api = surface->FrameInterface;
	if (!api->Map || !api->Unmap || surface->Data.Locked ||
	    surface->Info.FourCC != MFX_FOURCC_NV12 ||
	    surface->Info.CropX || surface->Info.CropY) {
		SetFatal("VPL surface cannot accept mapped NV12 input", errOut);
		return false;
	}
	const mfxStatus mapStatus = api->Map(surface, MFX_MAP_WRITE);
	if (mapStatus != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Map(MFX_MAP_WRITE) failed: " +
			 std::string(MfxStatusToString(mapStatus)), errOut);
		return false;
	}
	const uint32_t pitch = (uint32_t(surface->Data.PitchHigh) << 16) |
			       surface->Data.PitchLow;
	const uint32_t alignedW = Align16(m_config.width);
	const uint32_t alignedH = Align16(m_config.height);
	const bool valid = surface->Data.Y && surface->Data.UV && pitch >= alignedW &&
		surface->Info.Width >= alignedW && surface->Info.Height >= alignedH &&
		frame.yPlane && frame.uvPlane && frame.yLinesize >= m_config.width &&
		frame.uvLinesize >= m_config.width;
	// All operations between successful Map and Unmap are non-throwing.
	if (valid)
		CopyNv12WithAlignedEdgePadding(frame, surface->Data.Y, surface->Data.UV,
			pitch, m_config.width, m_config.height, alignedW, alignedH);
	const mfxStatus unmapStatus = api->Unmap(surface);
	if (!valid) {
		SetFatal("Mapped VPL surface or source planes do not satisfy aligned NV12 layout", errOut);
		return false;
	}
	if (unmapStatus != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Unmap failed: " +
			 std::string(MfxStatusToString(unmapStatus)), errOut);
		return false;
	}
	return true;
}

bool VplEncoder::CopyStagedTexture(const StagedNv12Texture &input,
				   mfxFrameSurface1 *surface, std::string *errOut)
{
	if (!input.texture || !input.context || !m_d3dContext) {
		SetFatal("Missing staging texture or device context", errOut);
		return false;
	}
	D3D11_TEXTURE2D_DESC sourceDesc{};
	input.texture->GetDesc(&sourceDesc);
	ComPtr<ID3D11Device> sourceOwner, contextOwner;
	input.texture->GetDevice(&sourceOwner);
	input.context->GetDevice(&contextOwner);
	if (!SameDevice(sourceOwner, contextOwner) ||
	    input.context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
	    sourceDesc.Format != DXGI_FORMAT_NV12 || sourceDesc.Width != m_config.width ||
	    sourceDesc.Height != m_config.height || sourceDesc.MipLevels != 1 ||
	    sourceDesc.ArraySize != 1 || sourceDesc.SampleDesc.Count != 1 ||
	    sourceDesc.Usage != D3D11_USAGE_STAGING ||
	    !(sourceDesc.CPUAccessFlags & D3D11_CPU_ACCESS_READ) ||
	    surface->Data.Locked || surface->Info.CropX || surface->Info.CropY ||
	    surface->Info.FourCC != MFX_FOURCC_NV12) {
		SetFatal("Invalid source staging ownership or NV12 surface layout", errOut);
		return false;
	}

	mfxHDL native{};
	mfxResourceType resourceType{};
	ID3D11Texture2D *target = nullptr; // Borrowed from VPL, never Release.
	if (surface->FrameInterface->GetNativeHandle &&
	    surface->FrameInterface->GetNativeHandle(surface, &native, &resourceType) == MFX_ERR_NONE &&
	    native && resourceType == MFX_RESOURCE_DX11_TEXTURE)
		target = static_cast<ID3D11Texture2D *>(native);
	bool directUpload = false;
	if (target) {
		D3D11_TEXTURE2D_DESC desc{};
		target->GetDesc(&desc);
		ComPtr<ID3D11Device> owner;
		target->GetDevice(&owner);
		if (!SameDevice(owner, m_d3dDevice)) {
			SetFatal("VPL native upload texture belongs to a different device", errOut);
			return false;
		}
		directUpload = desc.Format == DXGI_FORMAT_NV12 &&
			desc.Width == sourceDesc.Width && desc.Height == sourceDesc.Height &&
			desc.MipLevels == 1 && desc.ArraySize == 1 && desc.SampleDesc.Count == 1 &&
			desc.Usage == D3D11_USAGE_DEFAULT &&
			surface->Info.Width == desc.Width && surface->Info.Height == desc.Height &&
			desc.Width >= Align16(m_config.width) && desc.Height >= Align16(m_config.height);
	}

	D3D11_MAPPED_SUBRESOURCE mapped{};
	const HRESULT status = input.context->Map(input.texture, 0, D3D11_MAP_READ, 0, &mapped);
	if (FAILED(status)) {
		SetFatal("Map of source staging texture failed (HRESULT=" +
			 std::to_string(static_cast<uint32_t>(status)) + ")", errOut);
		return false;
	}
	struct SourceUnmap {
		const StagedNv12Texture &input;
		~SourceUnmap() { input.context->Unmap(input.texture, 0); }
	} unmap{input};
	const size_t rows = size_t(sourceDesc.Height) + sourceDesc.Height / 2;
	if (!mapped.pData || mapped.RowPitch < sourceDesc.Width ||
	    mapped.RowPitch > std::numeric_limits<size_t>::max() / rows) {
		SetFatal("Mapped source staging pitch or extent is invalid", errOut);
		return false;
	}
	const auto *y = static_cast<const uint8_t *>(mapped.pData);
	if (directUpload) {
		m_d3dContext->UpdateSubresource(target, 0, nullptr, y, mapped.RowPitch, 0);
		return true;
	}
	const RawNv12Frame frame{y, mapped.RowPitch,
		y + size_t(mapped.RowPitch) * sourceDesc.Height, mapped.RowPitch, input.obsPts};
	return CopyRawFrame(frame, surface, errOut);
}

bool VplEncoder::EncodeFrameInternal(int64_t obsPts, const RawNv12Frame *rawFrame,
				     const SharedNv12Texture *texture, const StagedNv12Texture *staged,
				     EncodedPacket **outPacket, bool *receivedPacket,
				     std::string *errOut)
{
	if (!outPacket || !receivedPacket) {
		SetFatal("Null output parameters passed to EncodeFrame", errOut);
		return false;
	}
	*outPacket = nullptr;
	*receivedPacket = false;

	if (m_fatalError || !m_encodeInitialized || !m_session) {
		if (errOut) {
			*errOut = m_lastError.empty() ? "Encoder is not initialized or in fatal state"
						      : m_lastError;
		}
		return false;
	}

	if (texture && (!texture->sharedHandle || !texture->returnedKey)) {
		SetFatal("OBS supplied an invalid shared texture handle", errOut);
		return false;
	}

	if (rawFrame && (!rawFrame->yPlane || !rawFrame->uvPlane ||
			 rawFrame->yLinesize < m_config.width ||
			 rawFrame->uvLinesize < m_config.width)) {
		SetFatal("Invalid NV12 input frame plane pointers or linesizes", errOut);
		return false;
	}

	NoProgressBudget budget(m_config.noProgressTimeoutMs);

	ScopedSurfaceGuard surfGuard;
	surfGuard.logFn = [this](LogLevel lvl, const char *m) { LogNoThrow(lvl, m); };

	// Step 1: Acquire an internal VPL video-memory encode surface within the remaining no-progress budget.
	while (true) {
		mfxFrameSurface1 *surf = nullptr;
		mfxStatus gSt = m_ops.getSurface(m_session, &surf);
		if (gSt == MFX_ERR_NONE && surf != nullptr) {
			surfGuard.surf = surf;
			break;
		}
		if (gSt == MFX_WRN_ALLOC_TIMEOUT_EXPIRED || gSt == MFX_WRN_DEVICE_BUSY ||
		    gSt == MFX_ERR_MORE_SURFACE) {
			if (!m_inFlightOrder.empty()) {
				if (!SyncOldestAndEnqueuePacket(budget, errOut))
					return false;
				continue;
			}
			if (budget.IsExpired()) {
				SetFatal("MFXMemory_GetSurfaceForEncode timed out waiting for "
					 "internal surface (" +
						 std::string(MfxStatusToString(gSt)) + ")",
					 errOut);
				return false;
			}
			m_ops.sleepMs(1);
			continue;
		}
		SetFatal("MFXMemory_GetSurfaceForEncode failed: " +
				 std::string(MfxStatusToString(gSt)) + " (" +
				 std::to_string(static_cast<int>(gSt)) + ")",
			 errOut);
		return false;
	}
	// Step 2: Fill the VPL surface using the active input path.
	mfxFrameSurface1 *surf = surfGuard.surf;
	if (!surf->FrameInterface || !surf->FrameInterface->Release) {
		// ReleaseNow() in guard handles null Release safely without crashing.
		SetFatal("VPL encode surface has incomplete FrameInterface", errOut);
		return false;
	}

	if (rawFrame) {
		if (!CopyRawFrame(*rawFrame, surf, errOut))
			return false;
	} else if (staged) {
		const ULONGLONG fillStart = m_acceptedFrames == 0 ? GetTickCount64() : 0;
		if (!CopyStagedTexture(*staged, surf, errOut))
			return false;
		if (m_acceptedFrames == 0)
			Log(LogLevel::Info, "First staged fill completed (ms=" +
				std::to_string(GetTickCount64() - fillStart) + ")");
	} else if (!CopySharedTexture(*texture, surf, budget, errOut)) {
		return false;
	}

	surf->Data.TimeStamp = TsObsToMfx(obsPts, m_config.fpsNum);
	surf->Info.CropW = static_cast<mfxU16>(m_config.width);
	surf->Info.CropH = static_cast<mfxU16>(m_config.height);

	// Step 3: Submit current input frame cleanly (always ingest input or fail; never skip input).
	auto findIdleSlot = [&]() -> std::optional<size_t> {
		for (size_t i = 0; i < m_slots.size(); ++i) {
			if (!m_slots[i].syncp)
				return i;
		}
		return std::nullopt;
	};

	while (true) {
		auto idleSlot = findIdleSlot();
		if (!idleSlot.has_value()) {
			if (m_inFlightOrder.empty()) {
				SetFatal("Internal state error: no idle slot and no in-flight tasks",
					 errOut);
				return false;
			}
			if (!SyncOldestAndEnqueuePacket(budget, errOut))
				return false;
			continue;
		}

		const size_t slotIdx = *idleSlot;
		TaskSlot &slot = m_slots[slotIdx];
		slot.BindBitstream();
		mfxSyncPoint syncp = nullptr;

		mfxStatus st = m_ops.encodeAsync(m_session, nullptr, surf, &slot.bs, &syncp);

		if (st == MFX_ERR_NONE) {
			if (syncp == nullptr) {
				// B3: MFX_ERR_NONE from EncodeFrameAsync MUST provide a valid syncp.
				SetFatal("MFXVideoENCODE_EncodeFrameAsync returned MFX_ERR_NONE "
					 "with null syncp",
					 errOut);
				return false;
			}
			++m_acceptedFrames;
			// Guard deque push_back so bad_alloc never loses track of in-flight syncp.
			try {
				m_inFlightOrder.push_back(slotIdx);
			} catch (const std::bad_alloc &) {
				slot.syncp = syncp;
				SetFatalNoAlloc("Out of memory recording in-flight encode syncp",
						errOut);
				return false;
			}
			slot.syncp = syncp;
			budget.RecordProgress();
			break;
		}

		if (st == MFX_ERR_MORE_DATA) {
			if (syncp != nullptr) {
				SetFatal("MFXVideoENCODE_EncodeFrameAsync returned MFX_ERR_MORE_DATA "
					 "with unexpected non-null syncp",
					 errOut);
				return false;
			}
			++m_acceptedFrames;
			budget.RecordProgress();
			break;
		}

		if (st == MFX_WRN_DEVICE_BUSY) {
			if (syncp != nullptr) {
				if (!HandleBusySyncPoint(syncp, budget, errOut))
					return false;
				continue;
			}
			if (!m_inFlightOrder.empty()) {
				if (!SyncOldestAndEnqueuePacket(budget, errOut))
					return false;
				continue;
			}
			if (budget.IsExpired()) {
				SetFatal("MFXVideoENCODE_EncodeFrameAsync remained MFX_WRN_DEVICE_BUSY "
					 "for " +
						 std::to_string(m_config.noProgressTimeoutMs) +
						 " ms with no in-flight sync points",
					 errOut);
				return false;
			}
			m_ops.sleepMs(1);
			continue;
		}

		if (st == MFX_ERR_NOT_ENOUGH_BUFFER) {
			if (syncp != nullptr) {
				SetFatal("MFX_ERR_NOT_ENOUGH_BUFFER returned unexpected non-null syncp",
					 errOut);
				return false;
			}
			if (!GrowIdleSlotBuffer(slot, errOut))
				return false;
			continue;
		}

		SetFatal("MFXVideoENCODE_EncodeFrameAsync failed on '" + m_adapter.displayLabel +
				 "': " + MfxStatusToString(st) + " (" +
				 std::to_string(static_cast<int>(st)) +
				 "), syncp=" + (syncp ? "non-null" : "null"),
			 errOut);
		return false;
	}

	// Release our local reference to the VPL internal surface immediately (VPL holds internal ref until done).
	mfxStatus relSt = surfGuard.ReleaseNow();
	if (relSt != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Release failed: " +
				 std::string(MfxStatusToString(relSt)) + " (" +
				 std::to_string(static_cast<int>(relSt)) + ")",
			 errOut);
		return false;
	}

	// Step 4: Steady-state delivery:
	if (m_pendingPackets.empty() &&
	    m_inFlightOrder.size() >= static_cast<size_t>(m_negotiated.asyncDepth)) {
		if (!SyncOldestAndEnqueuePacket(budget, errOut))
			return false;
	}

	PopPendingToOutput(outPacket, receivedPacket);
	return true;
}

bool VplEncoder::Drain(std::vector<EncodedPacket> &outPackets, std::string *errOut)
{
	if (m_fatalError || !m_encodeInitialized || !m_session) {
		if (errOut) {
			*errOut = m_lastError.empty() ? "Encoder is not initialized or in fatal state"
						      : m_lastError;
		}
		return false;
	}

	NoProgressBudget budget(m_config.noProgressTimeoutMs);

	auto findIdleSlot = [&]() -> std::optional<size_t> {
		for (size_t i = 0; i < m_slots.size(); ++i) {
			if (!m_slots[i].syncp)
				return i;
		}
		return std::nullopt;
	};

	while (true) {
		auto idleSlot = findIdleSlot();
		if (!idleSlot.has_value()) {
			if (m_inFlightOrder.empty())
				break;
			if (!SyncOldestAndEnqueuePacket(budget, errOut))
				return false;
			continue;
		}

		const size_t slotIdx = *idleSlot;
		TaskSlot &slot = m_slots[slotIdx];
		slot.BindBitstream();
		mfxSyncPoint syncp = nullptr;

		mfxStatus st = m_ops.encodeAsync(m_session, nullptr, nullptr, &slot.bs, &syncp);
		if (st == MFX_ERR_NONE) {
			if (syncp == nullptr) {
				SetFatal("Drain EncodeFrameAsync returned MFX_ERR_NONE with null syncp",
					 errOut);
				return false;
			}
			try {
				m_inFlightOrder.push_back(slotIdx);
			} catch (const std::bad_alloc &) {
				slot.syncp = syncp;
				SetFatalNoAlloc("Out of memory recording drain syncp", errOut);
				return false;
			}
			slot.syncp = syncp;
			budget.RecordProgress();
			continue;
		}
		if (st == MFX_ERR_MORE_DATA) {
			if (syncp != nullptr) {
				SetFatal("Drain EncodeFrameAsync returned MFX_ERR_MORE_DATA with "
					 "unexpected non-null syncp",
					 errOut);
				return false;
			}
			break;
		}
		if (st == MFX_WRN_DEVICE_BUSY) {
			if (syncp != nullptr) {
				if (!HandleBusySyncPoint(syncp, budget, errOut))
					return false;
				continue;
			}
			if (!m_inFlightOrder.empty()) {
				if (!SyncOldestAndEnqueuePacket(budget, errOut))
					return false;
				continue;
			}
			if (budget.IsExpired()) {
				SetFatal("Drain timed out on MFX_WRN_DEVICE_BUSY", errOut);
				return false;
			}
			m_ops.sleepMs(1);
			continue;
		}
		if (st == MFX_ERR_NOT_ENOUGH_BUFFER && syncp == nullptr) {
			if (!GrowIdleSlotBuffer(slot, errOut))
				return false;
			continue;
		}

		SetFatal("Drain MFXVideoENCODE_EncodeFrameAsync failed: " +
				 std::string(MfxStatusToString(st)) + " (" +
				 std::to_string(static_cast<int>(st)) + ")",
			 errOut);
		return false;
	}

	while (!m_inFlightOrder.empty()) {
		if (!SyncOldestAndEnqueuePacket(budget, errOut))
			return false;
	}

	try {
		while (!m_pendingPackets.empty()) {
			const size_t sz = m_pendingPackets.front().data.size();
			outPackets.push_back(std::move(m_pendingPackets.front()));
			m_pendingPackets.pop_front();
			m_pendingBytes = (m_pendingBytes >= sz) ? (m_pendingBytes - sz) : 0;
		}
	} catch (const std::bad_alloc &) {
		SetFatalNoAlloc("Out of memory moving drained packets", errOut);
		return false;
	}
	return true;
}

void VplEncoder::Close() noexcept
{
	m_lastCloseDiag = {};
	try {
		if (m_session && m_encodeInitialized) {
			if (!m_fatalError) {
				// Normal OBS destroy path: bounded internal NULL-surface flush (1000 ms)
				// releasing internally buffered VPL reorder surfaces (discarding bytes,
				// never emitting tail packets to OBS).
				m_lastCloseDiag.normalFlushAttempted = true;
				NoProgressBudget closeBudget(1000);

				auto syncOldestInFlight = [&]() noexcept -> bool {
					if (m_inFlightOrder.empty())
						return true;
					const size_t slotIdx = m_inFlightOrder.front();
					TaskSlot &slot = m_slots[slotIdx];
					while (slot.syncp) {
						const uint32_t rem = closeBudget.RemainingMs();
						if (rem == 0) {
							m_lastCloseDiag.flushTimedOut = true;
							return false;
						}
						const mfxStatus st = m_ops.syncOp(
							m_session, slot.syncp,
							std::min<mfxU32>(rem, 100u));
						if (st == MFX_WRN_IN_EXECUTION)
							continue;
						if (st == MFX_ERR_NONE) {
							slot.syncp = nullptr;
							m_inFlightOrder.pop_front();
							return true;
						}
						// B2: Preserve the sync point on Sync failure until Close terminates session.
						m_lastCloseDiag.flushStatus = st;
						return false;
					}
					return true;
				};

				bool flushAborted = false;
				while (!m_slots.empty()) {
					if (closeBudget.IsExpired()) {
						m_lastCloseDiag.flushTimedOut = true;
						flushAborted = true;
						break;
					}
					size_t idleIdx = m_slots.size();
					for (size_t i = 0; i < m_slots.size(); ++i) {
						if (!m_slots[i].syncp) {
							idleIdx = i;
							break;
						}
					}
					if (idleIdx == m_slots.size()) {
						if (!syncOldestInFlight()) {
							flushAborted = true;
							break;
						}
						continue;
					}
					TaskSlot &slot = m_slots[idleIdx];
					slot.BindBitstream();
					mfxSyncPoint syncp = nullptr;
					const mfxStatus st = m_ops.encodeAsync(
						m_session, nullptr, nullptr, &slot.bs, &syncp);
					if (st == MFX_ERR_NONE) {
						if (syncp == nullptr) {
							m_lastCloseDiag.flushStatus =
								MFX_ERR_UNDEFINED_BEHAVIOR;
							flushAborted = true;
							break;
						}
						try {
							m_inFlightOrder.push_back(idleIdx);
						} catch (...) {
							slot.syncp = syncp;
							m_lastCloseDiag.flushStatus =
								MFX_ERR_MEMORY_ALLOC;
							flushAborted = true;
							break;
						}
						slot.syncp = syncp;
						continue;
					}
					if (st == MFX_ERR_MORE_DATA) {
						m_lastCloseDiag.reachedMoreData = true;
						break;
					}
					if (st == MFX_WRN_DEVICE_BUSY) {
						if (syncp != nullptr) {
							// Match known slot or wait barrier without fabricating output.
							bool matchedKnown = false;
							for (size_t pos = 0; pos < m_inFlightOrder.size(); ++pos) {
								if (m_slots[m_inFlightOrder[pos]].syncp == syncp) {
									matchedKnown = true;
									for (size_t k = 0; k <= pos; ++k) {
										if (!syncOldestInFlight()) {
											flushAborted = true;
											break;
										}
									}
									break;
								}
							}
							if (flushAborted)
								break;
							if (!matchedKnown) {
								const uint32_t rem = closeBudget.RemainingMs();
								if (rem == 0) {
									m_lastCloseDiag.flushTimedOut = true;
									flushAborted = true;
									break;
								}
								const mfxStatus bst = m_ops.syncOp(
									m_session, syncp,
									std::min<mfxU32>(rem, 100u));
								if (bst < MFX_ERR_NONE) {
									m_lastCloseDiag.flushStatus = bst;
									flushAborted = true;
									break;
								}
							}
							continue;
						}
						if (!m_inFlightOrder.empty()) {
							if (!syncOldestInFlight()) {
								flushAborted = true;
								break;
							}
						} else {
							m_ops.sleepMs(1);
						}
						continue;
					}
					m_lastCloseDiag.flushStatus = st;
					flushAborted = true;
					break;
				}

				while (!flushAborted && !m_inFlightOrder.empty()) {
					if (!syncOldestInFlight()) {
						flushAborted = true;
						break;
					}
				}

				m_lastCloseDiag.unfinishedInFlight = m_inFlightOrder.size();
				if (!m_lastCloseDiag.reachedMoreData ||
				    m_lastCloseDiag.flushTimedOut ||
				    m_lastCloseDiag.flushStatus != MFX_ERR_NONE ||
				    m_lastCloseDiag.unfinishedInFlight > 0) {
					char msg[256]{};
					std::snprintf(
						msg, sizeof(msg),
						"Normal close flush incomplete: reachedMoreData=%d timedOut=%d status=%s(%d) unfinished=%zu",
						m_lastCloseDiag.reachedMoreData ? 1 : 0,
						m_lastCloseDiag.flushTimedOut ? 1 : 0,
						MfxStatusToString(m_lastCloseDiag.flushStatus),
						static_cast<int>(m_lastCloseDiag.flushStatus),
						m_lastCloseDiag.unfinishedInFlight);
					LogNoThrow(LogLevel::Warning, msg);
				}
			} else {
				m_lastCloseDiag.unfinishedInFlight = m_inFlightOrder.size();
				LogNoThrow(LogLevel::Warning,
					   "Fast teardown on fatal state: skipping EOS flush and secondary wait");
			}

			m_lastCloseDiag.encodeCloseStatus = m_ops.encodeClose(m_session);
			if (m_lastCloseDiag.encodeCloseStatus != MFX_ERR_NONE) {
				char msg[160]{};
				std::snprintf(
					msg, sizeof(msg),
					"MFXVideoENCODE_Close returned %s (%d)",
					MfxStatusToString(m_lastCloseDiag.encodeCloseStatus),
					static_cast<int>(m_lastCloseDiag.encodeCloseStatus));
				LogNoThrow(LogLevel::Warning, msg);
			}
			m_encodeInitialized = false;
		}

		if (m_session) {
			m_lastCloseDiag.sessionCloseStatus = m_ops.sessionClose(m_session);
			if (m_lastCloseDiag.sessionCloseStatus != MFX_ERR_NONE) {
				char msg[160]{};
				std::snprintf(
					msg, sizeof(msg), "MFXClose returned %s (%d)",
					MfxStatusToString(m_lastCloseDiag.sessionCloseStatus),
					static_cast<int>(m_lastCloseDiag.sessionCloseStatus));
				LogNoThrow(LogLevel::Error, msg);
			}
			m_session = nullptr;
		}
		if (m_sessionFromRuntime) {
			VplRuntime::Instance().NotifySessionClosed();
			m_sessionFromRuntime = false;
		}

		m_inFlightOrder.clear();
		m_pendingPackets.clear();
		m_pendingBytes = 0;
		m_slots.clear();
		m_outputPacket = {};
		m_vps.clear();
		m_sps.clear();
		m_pps.clear();
		m_extraData.clear();

		m_d3dContext.Reset();
		m_d3dDevice.Reset();
	} catch (...) {
		// Guaranteed non-throwing Close() / destructor boundary (B4).
	}
}

} // namespace qsv_ma
