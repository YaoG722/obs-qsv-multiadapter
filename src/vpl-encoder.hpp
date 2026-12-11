// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "vpl-runtime.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>
#include <vpl/mfx.h>

namespace qsv_ma {

enum class LowPowerMode {
	Auto,
	On,
	Off,
};

enum class LatencyMode {
	UltraLow,
	Low,
	Normal,
};

enum class RateControlMode {
	CBR,
	VBR,
	CQP,
	ICQ,
};

enum class LogLevel {
	Debug,
	Info,
	Warning,
	Error,
};

using LogCallback = std::function<void(LogLevel level, const std::string &message)>;

struct ColorVuiParams {
	uint16_t videoFormat = 5; // Unspecified
	uint16_t videoFullRange = 0;
	uint16_t colourPrimaries = 1;         // BT.709
	uint16_t transferCharacteristics = 1; // BT.709
	uint16_t matrixCoefficients = 1;      // BT.709
	uint16_t chromaSampleLocTop = 0;
	uint16_t chromaSampleLocBottom = 0;
};

struct EncoderConfig {
	uint32_t width = 1920;
	uint32_t height = 1080;
	uint32_t fpsNum = 60;
	uint32_t fpsDen = 1;

	RateControlMode rateControl = RateControlMode::CBR;
	int64_t targetBitrateKbps = 5000;
	int64_t maxBitrateKbps = 6000;
	int64_t cqp = 23;
	int64_t icqQuality = 23;

	uint16_t targetUsage = MFX_TARGETUSAGE_4; // TU1..TU7
	uint16_t profile = MFX_PROFILE_HEVC_MAIN;
	int64_t keyintSec = 0; // 0 => 240 frames
	int64_t bframes = 3;   // 0..3
	LatencyMode latency = LatencyMode::Normal;
	LowPowerMode lowPower = LowPowerMode::Auto;
	bool repeatHeaders = false;

	ColorVuiParams color{};
	uint32_t noProgressTimeoutMs = 60000;
};

struct RawNv12Frame {
	const uint8_t *yPlane = nullptr;
	uint32_t yLinesize = 0;
	const uint8_t *uvPlane = nullptr;
	uint32_t uvLinesize = 0;
	int64_t obsPts = 0;
};

struct StagedNv12Texture {
	ID3D11Texture2D *texture = nullptr;
	ID3D11DeviceContext *context = nullptr;
	int64_t obsPts = 0;
};

struct SharedNv12Texture {
	HANDLE sharedHandle = nullptr;
	uint64_t lockKey = 0;
	uint64_t nextKey = 0;
	uint64_t *returnedKey = nullptr;
	int64_t obsPts = 0;
};

struct EncodedPacket {
	std::vector<uint8_t> data;
	int64_t pts = 0;
	int64_t dts = 0;
	bool keyframe = false;
	uint16_t frameType = 0; // MFX_FRAMETYPE_*
};

struct NegotiatedInfo {
	uint16_t apiMajor = 0;
	uint16_t apiMinor = 0;
	uint16_t platformCodeName = 0;
	uint16_t platformDeviceId = 0;
	uint16_t lowPower = MFX_CODINGOPTION_UNKNOWN;
	uint16_t targetUsage = 0;
	uint16_t rateControl = 0;
	uint16_t asyncDepth = 0;
	uint16_t lookAheadDepth = 0;
	uint16_t gopPicSize = 0;
	uint16_t gopRefDist = 0;
	uint16_t idrInterval = 0;
	uint16_t repeatPps = 0;
	uint16_t bufferSizeInKB = 0;
	uint16_t brcParamMultiplier = 1;
	size_t initialSlotBytes = 0;
};

struct CloseDiagnostics {
	bool normalFlushAttempted = false;
	bool reachedMoreData = false;
	bool flushTimedOut = false;
	mfxStatus flushStatus = MFX_ERR_NONE;
	size_t unfinishedInFlight = 0;
	mfxStatus encodeCloseStatus = MFX_ERR_NONE;
	mfxStatus sessionCloseStatus = MFX_ERR_NONE;
};

// Lightweight VPL API dispatch table (defaults to real Intel VPL functions; overridable in unit tests
// to deterministically test BUSY, MORE_DATA, IN_EXECUTION, NOT_ENOUGH_BUFFER, timeout, and Close paths).
struct VplOps {
	std::function<mfxStatus(mfxSession, mfxFrameSurface1 **)> getSurface;
	std::function<mfxStatus(mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *, mfxBitstream *,
				mfxSyncPoint *)>
		encodeAsync;
	std::function<mfxStatus(mfxSession, mfxSyncPoint, mfxU32)> syncOp;
	std::function<mfxStatus(mfxSession)> encodeClose;
	std::function<mfxStatus(mfxSession)> sessionClose;
	std::function<void(uint32_t)> sleepMs;

	static VplOps Default();
};

// ---- Pure, unit-testable helper primitives ----

constexpr size_t kMaxBitstreamBufferBytes = 256ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxPendingPacketBytes = 64ULL * 1024ULL * 1024ULL;

// Validates NV12 dimensions (even width & height >= 16, aligned 16 fits mfxU16 without overflow).
bool ValidateNv12Dimensions(uint32_t width, uint32_t height, std::string *errOut = nullptr);

// OBS timestamp <-> 90 kHz VPL timestamp conversion (honors effective fpsNum/fpsDen including frame_rate_divisor).
mfxU64 TsObsToMfx(int64_t obsTs, uint32_t fpsNum) noexcept;
int64_t TsMfxToObs(int64_t mfxTs, uint32_t fpsNum, uint32_t fpsDen) noexcept;

// Computes initial bitstream buffer size from aligned NV12 size and VPL BufferSizeInKB * 1000 * max(1, BRCParamMultiplier).
size_t ComputeInitialBitstreamSize(uint32_t width, uint32_t height, uint16_t bufferSizeInKB,
				   uint16_t brcParamMultiplier) noexcept;

// Doubles a bitstream buffer size safely within mfxU32 and maxBytes limits; returns std::nullopt on overflow/ceiling.
std::optional<size_t> ComputeNextBitstreamSize(size_t currentSize,
					       size_t maxBytes = kMaxBitstreamBufferBytes) noexcept;

// Splits concatenated HEVC Annex-B parameter sets into individual VPS (32), SPS (33), PPS (34) NAL units (with start codes).
void SplitHevcParameterSets(const uint8_t *data, size_t size, std::vector<uint8_t> &vps,
			    std::vector<uint8_t> &sps, std::vector<uint8_t> &pps);

// Ensures an HEVC IDR Annex-B packet contains VPS (32), SPS (33), and PPS (34) in canonical order:
//   [leading AUD (35), if present] -> VPS -> SPS -> PPS -> remaining NALs.
// Injects ONLY missing parameter set(s), never duplicating parameter sets already emitted by the driver.
// Returns true if outPacket was populated with a rewritten packet; false if packet already had all present parameter sets in order.
bool EnsureHevcIdrParameterSets(const uint8_t *packetData, size_t packetSize,
				const std::vector<uint8_t> &cachedVps,
				const std::vector<uint8_t> &cachedSps,
				const std::vector<uint8_t> &cachedPps,
				std::vector<uint8_t> &outPacket);

// Tracks remaining no-progress wait budget (MFX_WRN_IN_EXECUTION does not reset progress).
class NoProgressBudget {
public:
	using Clock = std::chrono::steady_clock;

	explicit NoProgressBudget(uint32_t budgetMs, Clock::time_point startTime = Clock::now()) noexcept
		: m_budgetMs(budgetMs), m_lastProgress(startTime)
	{
	}

	uint32_t RemainingMs(Clock::time_point now = Clock::now()) const noexcept
	{
		if (now <= m_lastProgress)
			return m_budgetMs;
		const auto elapsed =
			std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastProgress)
				.count();
		if (elapsed >= static_cast<int64_t>(m_budgetMs))
			return 0;
		return static_cast<uint32_t>(static_cast<int64_t>(m_budgetMs) - elapsed);
	}

	bool IsExpired(Clock::time_point now = Clock::now()) const noexcept
	{
		return RemainingMs(now) == 0;
	}

	void RecordProgress(Clock::time_point now = Clock::now()) noexcept
	{
		m_lastProgress = now;
	}

private:
	uint32_t m_budgetMs = 60000;
	Clock::time_point m_lastProgress;
};

// Copy NV12 planes and replicate border pixels into any non-16-aligned crop-outside
// region [cropW..alignedW) / [cropH..alignedH) per Intel VPL encoding guidelines.
// Zero extra work when cropW == alignedW && cropH == alignedH (e.g., 2560x1440).
void CopyNv12WithAlignedEdgePadding(const RawNv12Frame &frame, uint8_t *dstY, uint8_t *dstUV,
				    uint32_t dstPitch, uint32_t cropW, uint32_t cropH,
				    uint32_t alignedW, uint32_t alignedH) noexcept;

const char *MfxStatusToString(mfxStatus st) noexcept;

// Per-instance VPL 2.x HEVC encoder owning its own ID3D11Device, ID3D11DeviceContext, mfxSession,
// task ring, bounded pending packet FIFO, and owned output buffer.
class VplEncoder {
public:
	explicit VplEncoder(LogCallback logger = nullptr);
	~VplEncoder() noexcept;

	VplEncoder(const VplEncoder &) = delete;
	VplEncoder &operator=(const VplEncoder &) = delete;

	bool Init(const AdapterInfo &adapter, const EncoderConfig &config, std::string *errOut);

	// Lightweight deterministic test initializer for unit-testing the async state machine
	// (BUSY/MORE_DATA/IN_EXECUTION/NOT_ENOUGH_BUFFER/queue bounds/timeout/Close) without GPU hardware.
	bool InitForUnitTest(const EncoderConfig &config, uint32_t asyncDepth,
			     size_t initialSlotBytes, VplOps ops, std::string *errOut = nullptr);

	// Steady-state OBS encode contract:
	// - Always ingests `frame` or fails cleanly (returns false).
	// - Delivers at most 1 packet into `outPacket` (whose data pointer stays valid until next EncodeFrame or Close).
	// - If pending FIFO already has a packet, delivers it even if current EncodeFrameAsync returns MFX_ERR_MORE_DATA.
	// - Only sets `*receivedPacket = false` when no queued packet is available.
	bool EncodeFrame(const RawNv12Frame &frame, EncodedPacket **outPacket, bool *receivedPacket,
			 std::string *errOut);
	bool EncodeStagedFrame(const StagedNv12Texture &frame, EncodedPacket **outPacket,
				bool *receivedPacket, std::string *errOut);
	bool EncodeTexture(const SharedNv12Texture &texture, EncodedPacket **outPacket,
			   bool *receivedPacket, std::string *errOut);

	// Standalone backend EOS drain (for unit/backend verification ONLY — NOT called for OBS destroy packet delivery).
	bool Drain(std::vector<EncodedPacket> &outPackets, std::string *errOut);

	// Explicit non-throwing resource cleanup (also invoked automatically by RAII destructor).
	// Normal close performs bounded internal flush (1000 ms) -> ENCODE_Close -> MFXClose -> D3D11 release.
	// Fatal close (m_fatalError == true) skips flush and skips any second 60s wait.
	void Close() noexcept;

	const std::vector<uint8_t> &ExtraData() const noexcept { return m_extraData; }
	const std::vector<uint8_t> &CachedVps() const noexcept { return m_vps; }
	const std::vector<uint8_t> &CachedSps() const noexcept { return m_sps; }
	const std::vector<uint8_t> &CachedPps() const noexcept { return m_pps; }
	const NegotiatedInfo &Negotiated() const noexcept { return m_negotiated; }
	const AdapterInfo &Adapter() const noexcept { return m_adapter; }
	const CloseDiagnostics &LastCloseDiagnostics() const noexcept { return m_lastCloseDiag; }
	bool HasFatalError() const noexcept { return m_fatalError; }
	const std::string &LastError() const noexcept { return m_lastError; }
	uint64_t AcceptedFrameCount() const noexcept { return m_acceptedFrames; }
	bool IsReady() const noexcept { return m_encodeInitialized && m_session && !m_fatalError; }
	bool PrepareStagedUpload(std::string *errOut);

	size_t MaxPendingPackets() const noexcept { return m_maxPendingPackets; }
	size_t PendingPacketCount() const noexcept { return m_pendingPackets.size(); }

	// Non-throwing callback boundary hook: marks encoder fatal if an exception crosses
	// the OBS encode callback so subsequent destroy() skips normal flush cleanly.
	void MarkFatalFromCallback(const char *reason) noexcept;

	// Test helper: mark fatal error state to verify fast teardown path.
	void SimulateFatalStateForTest(const std::string &reason);

private:
	struct TaskSlot {
		std::vector<uint8_t> buffer;
		mfxBitstream bs{};
		mfxSyncPoint syncp = nullptr;

		void BindBitstream() noexcept
		{
			bs = {};
			bs.Data = buffer.empty() ? nullptr : buffer.data();
			bs.MaxLength = static_cast<mfxU32>(buffer.size());
			bs.DataOffset = 0;
			bs.DataLength = 0;
		}
	};

	void Log(LogLevel level, const std::string &msg) const noexcept;
	void LogNoThrow(LogLevel level, const char *msg) const noexcept;
	bool CreateAndVerifyD3D11(const AdapterInfo &adapter, std::string *errOut);
	bool CreateAndVerifySession(const AdapterInfo &adapter, std::string *errOut);
	bool NegotiateAndInitEncoder(const EncoderConfig &config, std::string *errOut);
	bool ExtractHeaders(std::string *errOut);
	bool AllocateTaskPool(size_t initialSlotBytes, uint32_t poolSize, std::string *errOut);

	bool SyncOldestAndEnqueuePacket(NoProgressBudget &budget, std::string *errOut);
	bool HandleBusySyncPoint(mfxSyncPoint syncp, NoProgressBudget &budget, std::string *errOut);
	bool GrowIdleSlotBuffer(TaskSlot &slot, std::string *errOut);
	bool PopPendingToOutput(EncodedPacket **outPacket, bool *receivedPacket) noexcept;
	bool CopySharedTexture(const SharedNv12Texture &texture, mfxFrameSurface1 *surf,
			       NoProgressBudget &budget, std::string *errOut);
	bool CopyRawFrame(const RawNv12Frame &frame, mfxFrameSurface1 *surface,
			  std::string *errOut);
	bool CopyStagedTexture(const StagedNv12Texture &texture, mfxFrameSurface1 *surface,
			      std::string *errOut);
	bool EncodeFrameInternal(int64_t obsPts, const RawNv12Frame *rawFrame,
			 const SharedNv12Texture *texture, const StagedNv12Texture *staged,
			 EncodedPacket **outPacket,
			 bool *receivedPacket, std::string *errOut);
	void SetFatal(const std::string &reason, std::string *errOut) noexcept;
	void SetFatalNoAlloc(const char *reason, std::string *errOut) noexcept;

	LogCallback m_logger;
	VplOps m_ops;
	AdapterInfo m_adapter{};
	EncoderConfig m_config{};
	NegotiatedInfo m_negotiated{};
	CloseDiagnostics m_lastCloseDiag{};

	Microsoft::WRL::ComPtr<ID3D11Device> m_d3dDevice;
	Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_d3dContext;
	mfxSession m_session = nullptr;
	bool m_sessionFromRuntime = false;
	bool m_encodeInitialized = false;
	bool m_fatalError = false;
	std::string m_lastError;

	std::vector<uint8_t> m_vps;
	std::vector<uint8_t> m_sps;
	std::vector<uint8_t> m_pps;
	std::vector<uint8_t> m_extraData;

	std::vector<TaskSlot> m_slots;
	std::deque<size_t> m_inFlightOrder;
	std::deque<EncodedPacket> m_pendingPackets;
	uint64_t m_acceptedFrames = 0;
	size_t m_pendingBytes = 0;
	size_t m_maxPendingPackets = 12;
	EncodedPacket m_outputPacket{};
};

} // namespace qsv_ma
