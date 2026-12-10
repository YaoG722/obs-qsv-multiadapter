// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-encoder.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>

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

// Finds next Annex-B start code (3-byte 00 00 01 or 4-byte 00 00 00 01) at or after `from`.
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

struct ScopedSurfaceRelease {
	mfxFrameSurface1 *surf = nullptr;
	bool mapped = false;
	~ScopedSurfaceRelease()
	{
		if (surf && surf->FrameInterface) {
			if (mapped)
				surf->FrameInterface->Unmap(surf);
			surf->FrameInterface->Release(surf);
		}
	}
};

} // namespace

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
	// OBS frame->pts is in units of 1 / fpsNum seconds; convert to 90 kHz ticks.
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

	// Build canonical access unit:
	//   [leading AUD(35), if any] -> VPS(32) -> SPS(33) -> PPS(34) -> remaining NALs
	// preserving existing parameter sets without duplicating them.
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

VplEncoder::VplEncoder(LogCallback logger) : m_logger(std::move(logger)) {}

VplEncoder::~VplEncoder()
{
	Close();
}

void VplEncoder::Log(LogLevel level, const std::string &msg) const
{
	if (m_logger)
		m_logger(level, msg);
}

void VplEncoder::SetFatal(const std::string &reason, std::string *errOut)
{
	m_fatalError = true;
	m_lastError = reason;
	if (errOut)
		*errOut = reason;
	Log(LogLevel::Error, reason);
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
		oss << "D3D11CreateDevice failed for '" << adapter.displayLabel
		    << "' (hr=0x" << std::hex << static_cast<unsigned long>(hr) << ")";
		if (errOut)
			*errOut = oss.str();
		return false;
	}

	// Bidirectional verification step 1: back-query D3D11 device's actual DXGI adapter LUID.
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
	m_sessionCreated = true;

	mfxStatus st = MFXVideoCORE_SetHandle(m_session, MFX_HANDLE_D3D11_DEVICE, m_d3dDevice.Get());
	if (st != MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoCORE_SetHandle(D3D11_DEVICE) failed: " +
				  std::string(MfxStatusToString(st)) + " (" +
				  std::to_string(static_cast<int>(st)) + ")";
		}
		return false;
	}

	// Bidirectional verification step 2: verify GetHandle matches our D3D11 device + QueryVersion + QueryPlatform.
	mfxHDL boundHandle = nullptr;
	st = MFXVideoCORE_GetHandle(m_session, MFX_HANDLE_D3D11_DEVICE, &boundHandle);
	if (st != MFX_ERR_NONE || boundHandle != m_d3dDevice.Get()) {
		if (errOut) {
			*errOut = "MFXVideoCORE_GetHandle verification failed (status=" +
				  std::string(MfxStatusToString(st)) + ")";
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
	if (config.width == 0 || config.height == 0 || config.fpsNum == 0 || config.fpsDen == 0) {
		if (errOut)
			*errOut = "Invalid video dimensions or frame rate";
		return false;
	}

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

	struct AttemptSpec {
		mfxU16 lowPower;
		mfxU16 lookAheadDepth;
		const char *label;
	};

	// Build bounded configuration-only retry list preserving original user intent.
	std::vector<AttemptSpec> attempts;
	attempts.push_back({reqLowPower, reqLaDepth, "requested"});
	if (reqLaDepth > 0) {
		// LookAheadDepth=0 instructs driver to use its default (not hardcoded disable).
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
		// Unconditionally set IdrInterval = 1 for HEVC so every GOP starts with an IDR keyframe
		// (both repeat_headers=false Recording/Replay Buffer and repeat_headers=true muxers).
		params.mfx.IdrInterval = 1;
		params.mfx.GopPicSize = gopPicSize;
		params.mfx.GopRefDist = static_cast<mfxU16>(std::min<uint16_t>(config.bframes, 3) + 1);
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
		case MFX_RATECONTROL_CBR: {
			const uint32_t target = std::max<uint32_t>(50, config.targetBitrateKbps);
			const uint32_t bufKB = std::max<uint32_t>(1, (target / 8u) * 2u);
			const uint32_t initDelayKB = std::max<uint32_t>(1, bufKB / 2u);
			uint32_t maxField = std::max<uint32_t>({target, bufKB, initDelayKB});
			mfxU16 mult = 1;
			if (maxField > 65535u)
				mult = static_cast<mfxU16>((maxField + 65534u) / 65535u);
			params.mfx.BRCParamMultiplier = mult;
			params.mfx.TargetKbps = static_cast<mfxU16>(target / mult);
			params.mfx.BufferSizeInKB = static_cast<mfxU16>(bufKB / mult);
			params.mfx.InitialDelayInKB = static_cast<mfxU16>(initDelayKB / mult);
			break;
		}
		case MFX_RATECONTROL_VBR: {
			const uint32_t target = std::max<uint32_t>(50, config.targetBitrateKbps);
			const uint32_t maxB = std::max<uint32_t>(target, config.maxBitrateKbps);
			const uint32_t bufKB = std::max<uint32_t>(1, (target / 8u) * 2u);
			const uint32_t initDelayKB = std::max<uint32_t>(1, target / 8u);
			uint32_t maxField = std::max<uint32_t>({target, maxB, bufKB, initDelayKB});
			mfxU16 mult = 1;
			if (maxField > 65535u)
				mult = static_cast<mfxU16>((maxField + 65534u) / 65535u);
			params.mfx.BRCParamMultiplier = mult;
			params.mfx.TargetKbps = static_cast<mfxU16>(target / mult);
			params.mfx.MaxKbps = static_cast<mfxU16>(maxB / mult);
			params.mfx.BufferSizeInKB = static_cast<mfxU16>(bufKB / mult);
			params.mfx.InitialDelayInKB = static_cast<mfxU16>(initDelayKB / mult);
			break;
		}
		case MFX_RATECONTROL_CQP: {
			const mfxU16 qp = std::clamp<mfxU16>(config.cqp, 1, 51);
			params.mfx.QPI = qp;
			params.mfx.QPP = qp;
			params.mfx.QPB = qp;
			break;
		}
		case MFX_RATECONTROL_ICQ: {
			params.mfx.ICQQuality = std::clamp<mfxU16>(config.icqQuality, 1, 51);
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
			MFXVideoENCODE_Close(m_session);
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

		// Verify Query did not silently mutate core encoding contract.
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
			MFXVideoENCODE_Close(m_session);
			lastFailure = "MFXVideoENCODE_Init returned MFX_WRN_PARTIAL_ACCELERATION "
				      "(refusing partial/software acceleration fallback)";
			break;
		}
		if (iSt < MFX_ERR_NONE) {
			// Ensure encoder state is cleanly closed before any retry.
			MFXVideoENCODE_Close(m_session);
			lastFailure = "MFXVideoENCODE_Init [" + std::string(attempt.label) +
				      "] failed: " + MfxStatusToString(iSt) + " (" +
				      std::to_string(static_cast<int>(iSt)) + ")";
			// Scoped driver quirk: Intel Arc drivers (e.g. B580 32.0.101.9175) return
			// MFX_ERR_NULL_PTR (-2) from Init specifically when LookAheadDepth > 0 is
			// rejected under CBR/VBR + LowPower=ON even though all pointers are non-null.
			const bool retryableLaInitQuirk =
				(attempt.lookAheadDepth > 0 && iSt == MFX_ERR_NULL_PTR);
			if ((IsConfigClassFailure(iSt) || retryableLaInitQuirk) &&
			    (i + 1 < attempts.size())) {
				Log(LogLevel::Warning,
				    lastFailure + "; retrying next bounded configuration");
				continue;
			}
			break;
		}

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

	// Read back actual negotiated parameters via GetVideoParam.
	mfxVideoParam actual{};
	mfxExtCodingOption2 actualCo2{};
	actualCo2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
	actualCo2.Header.BufferSz = sizeof(actualCo2);
	mfxExtBuffer *actualExt[] = {&actualCo2.Header};
	actual.ExtParam = actualExt;
	actual.NumExtParam = 1;

	mfxStatus gSt = MFXVideoENCODE_GetVideoParam(m_session, &actual);
	if (gSt < MFX_ERR_NONE) {
		if (errOut) {
			*errOut = "MFXVideoENCODE_GetVideoParam failed: " +
				  std::string(MfxStatusToString(gSt));
		}
		return false;
	}

	// Verify GetVideoParam confirms core contract was preserved.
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

	// Warn clearly if driver overrode explicit LowPower or LookAheadDepth request.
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
	logOss << "Negotiated HEVC params: " << config.width << "x" << config.height << " @"
	       << config.fpsNum << "/" << config.fpsDen
	       << ", RC=" << RateControlToString(actual.mfx.RateControlMethod)
	       << ", TU=" << actual.mfx.TargetUsage
	       << ", LowPower=" << LowPowerToString(actual.mfx.LowPower)
	       << ", AsyncDepth=" << m_negotiated.asyncDepth
	       << ", LookAheadDepth=" << actualCo2.LookAheadDepth
	       << ", GopPicSize=" << actual.mfx.GopPicSize
	       << ", GopRefDist=" << actual.mfx.GopRefDist
	       << ", IdrInterval=" << actual.mfx.IdrInterval
	       << ", RepeatPPS=" << actualCo2.RepeatPPS
	       << ", BufferSizeInKB=" << actual.mfx.BufferSizeInKB
	       << ", BRCParamMultiplier=" << mult
	       << ", initialSlotBytes=" << initialSlotBytes;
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

	// Fallback if driver returned raw buffers without split overlap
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

	try {
		m_slots.resize(poolSize);
		for (auto &slot : m_slots) {
			slot.buffer.resize(initialSlotBytes);
			slot.BindBitstream();
			slot.syncp = nullptr;
			slot.inFlight = false;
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
	m_adapter = adapter;
	m_config = config;
	m_negotiated = {};
	m_fatalError = false;
	m_lastError.clear();

	if (!CreateAndVerifyD3D11(adapter, errOut) ||
	    !CreateAndVerifySession(adapter, errOut) ||
	    !NegotiateAndInitEncoder(config, errOut) ||
	    !ExtractHeaders(errOut)) {
		// RAII-consistent partial-init cleanup
		Close();
		return false;
	}
	return true;
}

bool VplEncoder::GrowIdleSlotBuffer(TaskSlot &slot, std::string *errOut)
{
	if (slot.inFlight || slot.syncp != nullptr) {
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
		SetFatal("Out of memory growing bitstream slot buffer to " +
				 std::to_string(*nextSize) + " bytes",
			 errOut);
		return false;
	}
}

bool VplEncoder::SyncSlotAndEnqueuePacket(size_t slotIdx, NoProgressBudget &budget,
					  std::string *errOut)
{
	TaskSlot &slot = m_slots[slotIdx];
	if (!slot.inFlight || !slot.syncp) {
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
		// Wait in bounded slices up to remaining budget (never reset budget to 60s per wait).
		const mfxU32 waitSlice = std::min<mfxU32>(rem, 1000u);
		mfxStatus st = MFXVideoCORE_SyncOperation(m_session, slot.syncp, waitSlice);
		if (st == MFX_WRN_IN_EXECUTION) {
			// Still executing: NOT forward progress, and MUST NOT touch or resize slot.buffer!
			continue;
		}
		if (st != MFX_ERR_NONE) {
			SetFatal("MFXVideoCORE_SyncOperation failed on '" + m_adapter.displayLabel +
					 "': " + MfxStatusToString(st) + " (" +
					 std::to_string(static_cast<int>(st)) + ")",
				 errOut);
			return false;
		}

		// Sync completed: forward progress achieved!
		budget.RecordProgress();
		slot.syncp = nullptr;
		slot.inFlight = false;

		if (!m_inFlightOrder.empty() && m_inFlightOrder.front() == slotIdx) {
			m_inFlightOrder.pop_front();
		} else {
			auto it = std::find(m_inFlightOrder.begin(), m_inFlightOrder.end(), slotIdx);
			if (it != m_inFlightOrder.end())
				m_inFlightOrder.erase(it);
		}

		// Validate DataOffset / DataLength against actual slot buffer bounds.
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

		if (length > 0) {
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
			m_pendingPackets.push_back(std::move(pkt));
		}

		slot.bs.DataOffset = 0;
		slot.bs.DataLength = 0;
		return true;
	}
}

bool VplEncoder::SyncExternalSyncPoint(mfxSyncPoint syncp, size_t slotIdx, NoProgressBudget &budget,
				       std::string *errOut)
{
	// Used if MFX_WRN_DEVICE_BUSY ever returns a non-null syncp on the current slot.
	TaskSlot &slot = m_slots[slotIdx];
	slot.syncp = syncp;
	slot.inFlight = true;
	m_inFlightOrder.push_back(slotIdx);
	return SyncSlotAndEnqueuePacket(slotIdx, budget, errOut);
}

bool VplEncoder::PopPendingToOutput(EncodedPacket **outPacket, bool *receivedPacket)
{
	if (m_pendingPackets.empty()) {
		if (outPacket)
			*outPacket = nullptr;
		if (receivedPacket)
			*receivedPacket = false;
		return false;
	}
	m_outputPacket = std::move(m_pendingPackets.front());
	m_pendingPackets.pop_front();
	if (outPacket)
		*outPacket = &m_outputPacket;
	if (receivedPacket)
		*receivedPacket = true;
	return true;
}

bool VplEncoder::EncodeFrame(const RawNv12Frame &frame, EncodedPacket **outPacket,
			     bool *receivedPacket, std::string *errOut)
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

	if (!frame.yPlane || !frame.uvPlane || frame.yLinesize < m_config.width ||
	    frame.uvLinesize < m_config.width) {
		SetFatal("Invalid NV12 input frame plane pointers or linesizes", errOut);
		return false;
	}

	NoProgressBudget budget(m_config.noProgressTimeoutMs);

	// Step 1: Acquire an internal VPL video-memory encode surface, handling transient timeout/backpressure
	// within the shared remaining no-progress budget.
	ScopedSurfaceRelease surfGuard;
	while (true) {
		mfxFrameSurface1 *surf = nullptr;
		mfxStatus gSt = MFXMemory_GetSurfaceForEncode(m_session, &surf);
		if (gSt == MFX_ERR_NONE && surf != nullptr) {
			surfGuard.surf = surf;
			break;
		}
		if (gSt == MFX_WRN_ALLOC_TIMEOUT_EXPIRED || gSt == MFX_WRN_DEVICE_BUSY ||
		    gSt == MFX_ERR_MORE_SURFACE) {
			if (!m_inFlightOrder.empty()) {
				if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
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
			Sleep(1);
			continue;
		}
		SetFatal("MFXMemory_GetSurfaceForEncode failed: " +
				 std::string(MfxStatusToString(gSt)) + " (" +
				 std::to_string(static_cast<int>(gSt)) + ")",
			 errOut);
		return false;
	}

	// Step 2: Map surface for write and copy Y + UV planes honoring independent OBS linesizes and VPL Pitch.
	mfxFrameSurface1 *surf = surfGuard.surf;
	if (!surf->FrameInterface || !surf->FrameInterface->Map || !surf->FrameInterface->Unmap ||
	    !surf->FrameInterface->Release) {
		SetFatal("VPL encode surface has incomplete FrameInterface", errOut);
		return false;
	}

	mfxStatus mapSt = surf->FrameInterface->Map(surf, MFX_MAP_WRITE);
	if (mapSt != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Map(MFX_MAP_WRITE) failed: " +
				 std::string(MfxStatusToString(mapSt)) + " (" +
				 std::to_string(static_cast<int>(mapSt)) + ")",
			 errOut);
		return false;
	}
	surfGuard.mapped = true;

	const uint32_t pitch = static_cast<uint32_t>(surf->Data.Pitch);
	if (!surf->Data.Y || !surf->Data.UV || pitch < m_config.width) {
		SetFatal("Mapped VPL surface has invalid Y/UV pointers or pitch < width", errOut);
		return false;
	}

	const uint32_t h = m_config.height;
	const uint32_t uvH = (h + 1u) / 2u;
	for (uint32_t row = 0; row < h; ++row) {
		std::memcpy(surf->Data.Y + static_cast<size_t>(row) * pitch,
			    frame.yPlane + static_cast<size_t>(row) * frame.yLinesize,
			    m_config.width);
	}
	for (uint32_t row = 0; row < uvH; ++row) {
		std::memcpy(surf->Data.UV + static_cast<size_t>(row) * pitch,
			    frame.uvPlane + static_cast<size_t>(row) * frame.uvLinesize,
			    m_config.width);
	}

	mfxStatus unmapSt = surf->FrameInterface->Unmap(surf);
	surfGuard.mapped = false;
	if (unmapSt != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Unmap failed: " +
				 std::string(MfxStatusToString(unmapSt)) + " (" +
				 std::to_string(static_cast<int>(unmapSt)) + ")",
			 errOut);
		return false;
	}

	surf->Data.TimeStamp = TsObsToMfx(frame.obsPts, m_config.fpsNum);
	surf->Info.CropW = static_cast<mfxU16>(m_config.width);
	surf->Info.CropH = static_cast<mfxU16>(m_config.height);

	// Step 3: Submit current input frame cleanly (always ingest input or fail; never skip input to drain queue).
	auto findIdleSlot = [&]() -> std::optional<size_t> {
		for (size_t i = 0; i < m_slots.size(); ++i) {
			if (!m_slots[i].inFlight)
				return i;
		}
		return std::nullopt;
	};

	while (true) {
		auto idleSlot = findIdleSlot();
		if (!idleSlot.has_value()) {
			// Task ring full: sync oldest in-flight task to free a slot.
			if (m_inFlightOrder.empty()) {
				SetFatal("Internal state error: no idle slot and no in-flight tasks",
					 errOut);
				return false;
			}
			if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
				return false;
			continue;
		}

		const size_t slotIdx = *idleSlot;
		TaskSlot &slot = m_slots[slotIdx];
		slot.BindBitstream();
		mfxSyncPoint syncp = nullptr;

		mfxStatus st = MFXVideoENCODE_EncodeFrameAsync(m_session, nullptr, surf, &slot.bs,
							       &syncp);

		if (st == MFX_ERR_NONE) {
			if (syncp != nullptr) {
				slot.syncp = syncp;
				slot.inFlight = true;
				m_inFlightOrder.push_back(slotIdx);
			}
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
			// Input accepted, encoder needs more frames (e.g., B-frame/LookAhead warmup).
			budget.RecordProgress();
			break;
		}

		if (st == MFX_WRN_DEVICE_BUSY) {
			// Input NOT accepted. Per Intel VPL Error Handling Guide:
			// 1. Handle any returned syncp first;
			// 2. Else sync oldest in-flight syncp within remaining 60s budget;
			// 3. Else Sleep(1) and retry (no busy-spin).
			if (syncp != nullptr) {
				if (!SyncExternalSyncPoint(syncp, slotIdx, budget, errOut))
					return false;
				continue;
			}
			if (!m_inFlightOrder.empty()) {
				if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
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
			Sleep(1);
			continue;
		}

		if (st == MFX_ERR_NOT_ENOUGH_BUFFER) {
			// Input NOT accepted; grow only if no syncp was returned on this idle slot.
			if (syncp != nullptr) {
				SetFatal("MFX_ERR_NOT_ENOUGH_BUFFER returned unexpected non-null syncp",
					 errOut);
				return false;
			}
			if (!GrowIdleSlotBuffer(slot, errOut))
				return false;
			continue;
		}

		// Any other status (including unknown positive warnings or fatal device errors):
		// NEVER silently drop input; fail explicitly.
		SetFatal("MFXVideoENCODE_EncodeFrameAsync failed on '" + m_adapter.displayLabel +
				 "': " + MfxStatusToString(st) + " (" +
				 std::to_string(static_cast<int>(st)) +
				 "), syncp=" + (syncp ? "non-null" : "null"),
			 errOut);
		return false;
	}

	// Release our local reference to the VPL internal surface immediately (VPL holds internal ref until done).
	mfxStatus relSt = surf->FrameInterface->Release(surf);
	surfGuard.surf = nullptr;
	if (relSt != MFX_ERR_NONE) {
		SetFatal("FrameInterface->Release failed: " +
				 std::string(MfxStatusToString(relSt)) + " (" +
				 std::to_string(static_cast<int>(relSt)) + ")",
			 errOut);
		return false;
	}

	// Step 4: Steady-state delivery:
	// - If pending FIFO already has a packet, deliver oldest queued packet immediately.
	// - Else if in-flight count has reached AsyncDepth, sync oldest in-flight task to deliver 1 packet
	//   (keeps pipeline full while maintaining bounded latency matching AsyncDepth).
	if (m_pendingPackets.empty() &&
	    m_inFlightOrder.size() >= static_cast<size_t>(m_negotiated.asyncDepth)) {
		if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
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
			if (!m_slots[i].inFlight)
				return i;
		}
		return std::nullopt;
	};

	// Flush buffered frames by submitting NULL surface until MFX_ERR_MORE_DATA.
	while (true) {
		auto idleSlot = findIdleSlot();
		if (!idleSlot.has_value()) {
			if (m_inFlightOrder.empty())
				break;
			if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
				return false;
			continue;
		}

		const size_t slotIdx = *idleSlot;
		TaskSlot &slot = m_slots[slotIdx];
		slot.BindBitstream();
		mfxSyncPoint syncp = nullptr;

		mfxStatus st = MFXVideoENCODE_EncodeFrameAsync(m_session, nullptr, nullptr,
							       &slot.bs, &syncp);
		if (st == MFX_ERR_NONE) {
			if (syncp != nullptr) {
				slot.syncp = syncp;
				slot.inFlight = true;
				m_inFlightOrder.push_back(slotIdx);
			}
			budget.RecordProgress();
			continue;
		}
		if (st == MFX_ERR_MORE_DATA) {
			break;
		}
		if (st == MFX_WRN_DEVICE_BUSY) {
			if (syncp != nullptr) {
				if (!SyncExternalSyncPoint(syncp, slotIdx, budget, errOut))
					return false;
				continue;
			}
			if (!m_inFlightOrder.empty()) {
				if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
					return false;
				continue;
			}
			if (budget.IsExpired()) {
				SetFatal("Drain timed out on MFX_WRN_DEVICE_BUSY", errOut);
				return false;
			}
			Sleep(1);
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

	// Sync all remaining in-flight tasks in FIFO order.
	while (!m_inFlightOrder.empty()) {
		if (!SyncSlotAndEnqueuePacket(m_inFlightOrder.front(), budget, errOut))
			return false;
	}

	while (!m_pendingPackets.empty()) {
		outPackets.push_back(std::move(m_pendingPackets.front()));
		m_pendingPackets.pop_front();
	}
	return true;
}

void VplEncoder::Close()
{
	if (m_session && m_encodeInitialized) {
		if (!m_fatalError) {
			// Normal OBS destroy path: perform a bounded internal flush (submitting NULL
			// surface until MFX_ERR_MORE_DATA and syncing in-flight tasks, discarding bytes
			// without emitting tail packets to OBS). Empirically verified on Intel VPL 2.15
			// (UHD 770): closing without flushing buffered B-frame/reorder surfaces leaks
			// +1 kernel handle per session, whereas flushing before MFXVideoENCODE_Close
			// achieves exact +0 handles/session.
			NoProgressBudget closeBudget(1000);
			auto syncOldestInFlight = [&]() -> bool {
				if (m_inFlightOrder.empty())
					return true;
				const size_t slotIdx = m_inFlightOrder.front();
				TaskSlot &slot = m_slots[slotIdx];
				while (slot.inFlight && slot.syncp && !closeBudget.IsExpired()) {
					const uint32_t rem = closeBudget.RemainingMs();
					mfxStatus st = MFXVideoCORE_SyncOperation(
						m_session, slot.syncp, std::min<mfxU32>(rem, 100u));
					if (st == MFX_WRN_IN_EXECUTION)
						continue;
					slot.syncp = nullptr;
					slot.inFlight = false;
					m_inFlightOrder.pop_front();
					return (st == MFX_ERR_NONE);
				}
				return false;
			};

			// Bounded NULL-surface flush so VPL releases all internally held reorder surfaces.
			while (!closeBudget.IsExpired() && !m_slots.empty()) {
				size_t idleIdx = m_slots.size();
				for (size_t i = 0; i < m_slots.size(); ++i) {
					if (!m_slots[i].inFlight) {
						idleIdx = i;
						break;
					}
				}
				if (idleIdx == m_slots.size()) {
					if (!syncOldestInFlight())
						break;
					continue;
				}
				TaskSlot &slot = m_slots[idleIdx];
				slot.BindBitstream();
				mfxSyncPoint syncp = nullptr;
				mfxStatus st = MFXVideoENCODE_EncodeFrameAsync(
					m_session, nullptr, nullptr, &slot.bs, &syncp);
				if (st == MFX_ERR_NONE) {
					if (syncp != nullptr) {
						slot.syncp = syncp;
						slot.inFlight = true;
						m_inFlightOrder.push_back(idleIdx);
					}
					continue;
				}
				if (st == MFX_ERR_MORE_DATA) {
					break;
				}
				if (st == MFX_WRN_DEVICE_BUSY) {
					if (syncp != nullptr) {
						slot.syncp = syncp;
						slot.inFlight = true;
						m_inFlightOrder.push_back(idleIdx);
					}
					if (!m_inFlightOrder.empty()) {
						if (!syncOldestInFlight())
							break;
					} else {
						Sleep(1);
					}
					continue;
				}
				break;
			}

			// Sync any remaining in-flight tasks within the same bounded close budget.
			while (!m_inFlightOrder.empty() && !closeBudget.IsExpired()) {
				if (!syncOldestInFlight())
					break;
			}
		} else {
			// Fatal/timeout path: skip EOS flush and NEVER start a second 60s wait.
			Log(LogLevel::Warning,
			    "Fast teardown on fatal state: skipping EOS flush and secondary wait");
		}

		MFXVideoENCODE_Close(m_session);
		m_encodeInitialized = false;
	}

	// Close session BEFORE releasing D3D11 device/context and bitstream buffers
	// (respecting VPL Close lifecycle for driver-referenced memory).
	if (m_session) {
		MFXClose(m_session);
		m_session = nullptr;
	}
	if (m_sessionCreated) {
		VplRuntime::Instance().NotifySessionClosed();
		m_sessionCreated = false;
	}

	m_inFlightOrder.clear();
	m_pendingPackets.clear();
	m_slots.clear();
	m_outputPacket = {};
	m_vps.clear();
	m_sps.clear();
	m_pps.clear();
	m_extraData.clear();

	m_d3dContext.Reset();
	m_d3dDevice.Reset();
}

} // namespace qsv_ma
