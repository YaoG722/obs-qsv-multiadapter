// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-encoder.hpp"
#include "vpl-runtime.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace qsv_ma;

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                   \
	do {                                                                               \
		if (!(cond)) {                                                             \
			std::cerr << "[FAIL] " << __FUNCTION__ << ":" << __LINE__ << " - " \
				  << (msg) << "\n";                                        \
			++g_failures;                                                      \
		}                                                                          \
	} while (0)

AdapterInfo MakeAdapter(uint32_t implIdx, uint16_t devId, uint32_t subsys, uint32_t bus,
			uint32_t dev, uint32_t fn, uint64_t luid, bool isDiscrete,
			bool supportsHevc, bool supportsAv1, const char *name)
{
	AdapterInfo a{};
	a.implIdx = implIdx;
	a.apiMajor = 2;
	a.apiMinor = isDiscrete ? 17 : 15;
	a.isDiscrete = isDiscrete;
	a.vendorId = 0x8086;
	a.deviceId = devId;
	a.subSysId = subsys;
	a.pciDomain = 0;
	a.pciBus = bus;
	a.pciDevice = dev;
	a.pciFunction = fn;
	a.luid = luid;
	a.name = name;
	a.persistentKey = FormatPersistentKey(a.vendorId, a.deviceId, a.subSysId, a.pciDomain,
					      a.pciBus, a.pciDevice, a.pciFunction);
	a.displayLabel = std::string(name) + (isDiscrete ? " (dGPU)" : " (iGPU)");
	a.supportsHevc = supportsHevc;
	a.supportsAvc = true;
	a.supportsAv1 = supportsAv1;
	return a;
}

// Tiny fake VPL surface helper for deterministic async state-machine unit tests.
struct FakeSurfacePool {
	std::vector<uint8_t> yBuf;
	std::vector<uint8_t> uvBuf;
	mfxFrameSurfaceInterface iface{};
	mfxFrameSurface1 surf{};
	int mapCount = 0;
	int unmapCount = 0;
	int releaseCount = 0;
	mfxStatus mapStatus = MFX_ERR_NONE;
	mfxStatus unmapStatus = MFX_ERR_NONE;
	bool invalidPitch = false;
	bool missingUv = false;

	explicit FakeSurfacePool(uint32_t w, uint32_t h)
		: yBuf(static_cast<size_t>(w) * h, 0), uvBuf(static_cast<size_t>(w) * (h / 2), 0)
	{
		iface.Context = this;
		iface.Map = [](mfxFrameSurface1 *s, mfxU32) -> mfxStatus {
			auto *self = static_cast<FakeSurfacePool *>(s->FrameInterface->Context);
			++self->mapCount;
			if (self->mapStatus != MFX_ERR_NONE)
				return self->mapStatus;
			s->Data.Y = self->yBuf.data();
			s->Data.UV = self->missingUv ? nullptr : self->uvBuf.data();
			s->Data.Pitch = self->invalidPitch ? 1 : static_cast<mfxU16>(s->Info.Width);
			return MFX_ERR_NONE;
		};
		iface.Unmap = [](mfxFrameSurface1 *s) -> mfxStatus {
			auto *self = static_cast<FakeSurfacePool *>(s->FrameInterface->Context);
			++self->unmapCount;
			return self->unmapStatus;
		};
		iface.Release = [](mfxFrameSurface1 *s) -> mfxStatus {
			auto *self = static_cast<FakeSurfacePool *>(s->FrameInterface->Context);
			++self->releaseCount;
			return MFX_ERR_NONE;
		};
		surf.Info.FourCC = MFX_FOURCC_NV12;
		surf.Info.Width = static_cast<mfxU16>(w);
		surf.Info.Height = static_cast<mfxU16>(h);
		surf.FrameInterface = &iface;
	}
};

void TestPersistentKeyFormatAndParse()
{
	const std::string key = FormatPersistentKey(0x8086, 0xA780, 0xD0001458, 0, 0, 2, 0);
	CHECK(key == "pci:8086:a780:d0001458@0000:00:02.0", "Unexpected key format: " + key);

	ParsedAdapterKey parsed{};
	CHECK(ParsePersistentKey(key, parsed), "Failed to parse valid key");
	CHECK(parsed.vendorId == 0x8086 && parsed.deviceId == 0xA780 &&
		      parsed.subSysId == 0xD0001458 && parsed.pciDomain == 0 &&
		      parsed.pciBus == 0 && parsed.pciDevice == 2 && parsed.pciFunction == 0,
	      "Parsed fields mismatch");

	ParsedAdapterKey bad{};
	CHECK(!ParsePersistentKey("", bad), "Empty key must fail");
	CHECK(!ParsePersistentKey("auto", bad), "'auto' must fail");
	CHECK(!ParsePersistentKey("pci:8086:a780:d0001458@0000:00:20.0", bad),
	      "Invalid PCI device 0x20 (>0x1f) must fail");
	CHECK(!ParsePersistentKey("pci:8086:a780:d0001458@0000:00:02.8", bad),
	      "Invalid PCI function 8 (>7) must fail");
	CHECK(!ParsePersistentKey("pci:0000:a780:d0001458@0000:00:02.0", bad),
	      "Zero vendor ID must fail");
}

void TestValidateNv12Dimensions()
{
	std::string err;
	CHECK(ValidateNv12Dimensions(1920, 1080, &err), "1920x1080 must be valid");
	CHECK(ValidateNv12Dimensions(1600, 900, &err), "1600x900 must be valid");
	CHECK(ValidateNv12Dimensions(2560, 1440, &err), "2560x1440 must be valid");
	CHECK(!ValidateNv12Dimensions(1921, 1080, &err), "Odd width must be rejected");
	CHECK(!ValidateNv12Dimensions(1920, 1081, &err), "Odd height must be rejected");
	CHECK(!ValidateNv12Dimensions(14, 14, &err), "Below 16x16 must be rejected");
	CHECK(!ValidateNv12Dimensions(65536, 1080, &err), "mfxU16 overflow width must be rejected");
}

void TestThreeTierAdapterResolution()
{
	const auto uhd = MakeAdapter(1, 0xA780, 0xD0001458, 0, 2, 0, 0x15C6A, false, true, false,
				     "Intel UHD 770");
	const auto b580 = MakeAdapter(0, 0xE20B, 0x21151EF7, 3, 0, 0, 0x15823, true, true, true,
				      "Intel Arc B580");
	std::vector<AdapterInfo> dual = {uhd, b580};

	{
		auto r = ResolveAdapter(dual, uhd.persistentKey, CodecKind::HEVC);
		CHECK(r.ok && r.tier == ResolveTier::ExactMatch && r.selected.luid == uhd.luid,
		      "Tier 1 exact HEVC match should succeed");
	}

	{
		const auto uhdOtherSlot = MakeAdapter(2, 0xA780, 0xD0001458, 5, 0, 0, 0x99999,
						      false, true, true, "Hypothetical AV1 Card");
		std::vector<AdapterInfo> withOther = {uhd, uhdOtherSlot};
		auto r = ResolveAdapter(withOther, uhd.persistentKey, CodecKind::AV1);
		CHECK(!r.ok && r.tier == ResolveTier::Failed,
		      "Exact card lacking codec must fail instead of falling through to Tier 2");
	}

	{
		const auto b580Shifted = MakeAdapter(0, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						     true, true, "Intel Arc B580");
		std::vector<AdapterInfo> shifted = {uhd, b580Shifted};
		auto r = ResolveAdapter(shifted, b580.persistentKey, CodecKind::HEVC);
		CHECK(r.ok && r.tier == ResolveTier::PciShiftRematch &&
			      r.selected.pciBus == 4 && !r.warning.empty(),
		      "Tier 2 unique model shift should rematch with warning");
	}

	// S2: Same-LUID deduplication must NOT OR-merge codec capabilities from another implIdx!
	{
		const auto implHevcOnly = MakeAdapter(0, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						      true, false, "Arc B580 Impl0");
		const auto implAv1Only = MakeAdapter(3, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						     false, true, "Arc B580 Impl3");
		std::vector<AdapterInfo> dupLuid = {uhd, implHevcOnly, implAv1Only};
		auto rHevc = ResolveAdapter(dupLuid, b580.persistentKey, CodecKind::HEVC);
		CHECK(rHevc.ok && rHevc.selected.implIdx == 0 && !rHevc.selected.supportsAv1,
		      "Deduplication must keep winning implIdx truthful capabilities without OR-merging AV1");
	}

	{
		const auto cardA = MakeAdapter(0, 0xE20B, 0x21151EF7, 4, 0, 0, 0xAAA01, true, true,
					       true, "Arc B580 #1");
		const auto cardB = MakeAdapter(1, 0xE20B, 0x21151EF7, 5, 0, 0, 0xAAA02, true, false,
					       false, "Arc B580 #2");
		std::vector<AdapterInfo> twoSameModel = {cardA, cardB};
		auto r = ResolveAdapter(twoSameModel, b580.persistentKey, CodecKind::HEVC);
		CHECK(!r.ok && r.tier == ResolveTier::Failed &&
			      r.error.find("2 physical GPUs") != std::string::npos,
		      "Two physical GPUs of same model must fail as ambiguous even if one lacks codec");
	}

	{
		std::vector<AdapterInfo> onlyB580 = {b580};
		auto r = ResolveAdapter(onlyB580, uhd.persistentKey, CodecKind::HEVC);
		CHECK(!r.ok && r.tier == ResolveTier::Failed,
		      "Missing saved GPU must fail without switching to another GPU model");
	}
}

void TestInitialDefaultPreselection()
{
	const auto uhd = MakeAdapter(1, 0xA780, 0xD0001458, 0, 2, 0, 0x15C6A, false, true, false,
				     "Intel UHD 770");
	const auto b580 = MakeAdapter(0, 0xE20B, 0x21151EF7, 3, 0, 0, 0x15823, true, true, true,
				      "Intel Arc B580");
	std::vector<AdapterInfo> dual = {b580, uhd};

	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, b580.luid, &reason);
		CHECK(sel.has_value() && sel->luid == b580.luid,
		      "Should preselect the supported B580 render GPU");
	}
	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, uhd.luid, &reason);
		CHECK(sel.has_value() && sel->luid == uhd.luid,
		      "Should preselect the supported UHD render GPU");
	}
	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, std::nullopt, &reason);
		CHECK(!sel.has_value() && !reason.empty(),
		      "Video-uninitialized selection must remain unset");
	}
}

void TestTimestampsNonIntegerAndDivisor()
{
	for (int64_t k = 0; k < 5000; ++k) {
		const int64_t obsPts = k * 1001;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 60000);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 60000, 1001);
		CHECK(backPts == obsPts, "59.94 fps PTS roundtrip mismatch");
	}
	CHECK(TsMfxToObs(-1501, 60000, 1001) == -1001, "59.94 fps -1 frame DTS mismatch");
	CHECK(TsMfxToObs(-3003, 60000, 1001) == -2002, "59.94 fps -2 frame DTS mismatch");
	CHECK(TsMfxToObs(-4504, 60000, 1001) == -3003, "59.94 fps -3 frame DTS mismatch");

	for (int64_t k = 0; k < 1000; ++k) {
		const int64_t obsPts = k * 2;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 60);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 60, 2);
		CHECK(backPts == obsPts, "60/2 (divisor=2) PTS roundtrip mismatch");
	}
	CHECK(TsMfxToObs(-6000, 60, 2) == -4, "60/2 -2 frame DTS mismatch");

	for (int64_t k = 0; k < 500; ++k) {
		const int64_t obsPts = k * 1001;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 120000);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 120000, 1001);
		CHECK(backPts == obsPts, "119.88 fps PTS roundtrip mismatch");
	}
}

void TestBitstreamSizingAndGrowth()
{
	const size_t s1 = ComputeInitialBitstreamSize(2560, 1440, 1250, 1);
	CHECK(s1 == 2560ULL * 1440ULL * 3ULL / 2ULL, "1440p initial buffer >= NV12 size");

	const size_t s2 = ComputeInitialBitstreamSize(1920, 1080, 10000, 2);
	CHECK(s2 == 20000000ULL, "BufferSizeInKB * 1000 * BRCParamMultiplier mismatch");

	auto next = ComputeNextBitstreamSize(8ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(next.has_value() && *next == 16ULL * 1024 * 1024, "Expected 16 MiB");
	next = ComputeNextBitstreamSize(20ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(next.has_value() && *next == 32ULL * 1024 * 1024, "Expected clamp to 32 MiB");
	next = ComputeNextBitstreamSize(32ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(!next.has_value(), "At ceiling must return nullopt");
}

void TestHevcIdrParameterSetInjection()
{
	const std::vector<uint8_t> aud = {0x00, 0x00, 0x00, 0x01, 0x46, 0x01, 0x50};
	const std::vector<uint8_t> vps = {0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0xAA, 0xBB};
	const std::vector<uint8_t> sps = {0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0xCC, 0xDD};
	const std::vector<uint8_t> pps = {0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xEE};
	const std::vector<uint8_t> idr = {0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0x11, 0x22, 0x33};

	auto concat = [](std::initializer_list<std::vector<uint8_t>> parts) {
		std::vector<uint8_t> out;
		for (const auto &p : parts)
			out.insert(out.end(), p.begin(), p.end());
		return out;
	};

	{
		auto pkt = concat({aud, vps, sps, pps, idr});
		std::vector<uint8_t> out;
		CHECK(!EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "Complete packet should not be rewritten");
	}
	{
		auto pkt = concat({aud, pps, idr});
		std::vector<uint8_t> out;
		CHECK(EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "AUD+PPS+IDR should inject missing VPS/SPS");
		CHECK(out == concat({aud, vps, sps, pps, idr}),
		      "Partial header injection must preserve AUD->VPS->SPS->PPS without duplicating PPS");
	}
}

void TestNoProgressBudget()
{
	using Clock = NoProgressBudget::Clock;
	const auto t0 = Clock::now();
	NoProgressBudget b(60000, t0);

	CHECK(b.RemainingMs(t0) == 60000, "Initial remaining budget must be 60000 ms");
	CHECK(b.RemainingMs(t0 + std::chrono::seconds(25)) == 35000, "Remaining budget shrinks");
	CHECK(!b.IsExpired(t0 + std::chrono::seconds(59)), "Not expired at 59s");
	CHECK(b.IsExpired(t0 + std::chrono::seconds(60)), "Expired at 60s");
	b.RecordProgress(t0 + std::chrono::seconds(55));
	CHECK(b.RemainingMs(t0 + std::chrono::seconds(60)) == 55000, "Progress resets timer");
}

// ---- B2 & B3 Deterministic Async State-Machine Tests ----

void TestAsyncBusyKnownAndUnknownSyncPointsAndInExecution()
{
	// Tests:
	// - Frame 0 -> MFX_ERR_NONE (sp1)
	// - Frame 1 -> MFX_ERR_NONE (sp2)
	// - Frame 2 -> MFX_WRN_DEVICE_BUSY returning KNOWN non-oldest syncp (sp2!) -> must sync sp1 THEN sp2 in strict FIFO decode order, then retry Frame 2!
	// - Frame 3 -> MFX_WRN_DEVICE_BUSY returning UNKNOWN external syncp (spExt) -> waits as barrier WITHOUT emitting fabricated packet, then accepts Frame 3!
	// - Frame 4 -> MFX_ERR_MORE_DATA -> input accepted, still delivers already-queued packet!
	// - SyncOperation returns MFX_WRN_IN_EXECUTION once before MFX_ERR_NONE (slot intact).
	// - Idle-slot MFX_ERR_NOT_ENOUGH_BUFFER doubles buffer and retries Frame 5 cleanly.
	EncoderConfig cfg{};
	cfg.width = 64;
	cfg.height = 16;
	cfg.fpsNum = 60;
	cfg.fpsDen = 1;
	cfg.noProgressTimeoutMs = 500;

	FakeSurfacePool fakeSurf(cfg.width, cfg.height);
	std::vector<uint8_t> yIn(cfg.width * cfg.height, 11), uvIn(cfg.width * (cfg.height / 2), 22);

	const mfxSyncPoint sp1 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x101));
	const mfxSyncPoint sp2 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x102));
	const mfxSyncPoint sp3 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x103));
	const mfxSyncPoint sp4 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x104));
	const mfxSyncPoint sp5 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x105));
	const mfxSyncPoint spExt = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x999));

	int encodeCalls = 0;
	int extSyncCalls = 0;
	int inExecReturned = 0;
	bool grewBufferOnce = false;
	std::vector<mfxSyncPoint> syncOrder;

	struct PendingFake {
		mfxBitstream *bs;
		int64_t pts;
		int64_t dts;
		uint8_t tag;
	};
	std::vector<std::pair<mfxSyncPoint, PendingFake>> pending;

	auto writeFakeBs = [](mfxBitstream *bs, int64_t obsPts, int64_t obsDts, uint8_t tag) {
		bs->DataOffset = 4; // Verify non-zero DataOffset handling too!
		bs->DataLength = 8;
		std::memset(bs->Data + bs->DataOffset, tag, bs->DataLength);
		bs->TimeStamp = TsObsToMfx(obsPts, 60);
		bs->DecodeTimeStamp = static_cast<mfxI64>(TsObsToMfx(obsDts, 60));
		bs->FrameType = (obsPts == 0) ? (MFX_FRAMETYPE_I | MFX_FRAMETYPE_IDR) : MFX_FRAMETYPE_P;
	};

	VplOps ops{};
	ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
		*out = &fakeSurf.surf;
		return MFX_ERR_NONE;
	};
	ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *surf, mfxBitstream *bs,
			      mfxSyncPoint *sp) -> mfxStatus {
		if (!surf)
			return MFX_ERR_MORE_DATA; // Flush reached MORE_DATA
		++encodeCalls;
		const int64_t pts = TsMfxToObs(static_cast<int64_t>(surf->Data.TimeStamp), 60, 1);
		if (pts == 0) {
			*sp = sp1;
			pending.push_back({sp1, {bs, 0, 0, 0xA0}});
			return MFX_ERR_NONE;
		}
		if (pts == 1) {
			*sp = sp2;
			pending.push_back({sp2, {bs, 1, 1, 0xA1}});
			return MFX_ERR_NONE;
		}
		if (pts == 2) {
			static bool busied2 = false;
			if (!busied2) {
				busied2 = true;
				*sp = sp2; // Known NON-oldest syncp -> must sync sp1 then sp2!
				return MFX_WRN_DEVICE_BUSY;
			}
			*sp = sp3;
			pending.push_back({sp3, {bs, 2, 2, 0xA2}});
			return MFX_ERR_NONE;
		}
		if (pts == 3) {
			static bool busied3 = false;
			if (!busied3) {
				busied3 = true;
				*sp = spExt; // Unknown external syncp -> barrier only, NO fake output!
				return MFX_WRN_DEVICE_BUSY;
			}
			*sp = sp4;
			pending.push_back({sp4, {bs, 3, 3, 0xA3}});
			return MFX_ERR_NONE;
		}
		if (pts == 4) {
			*sp = nullptr;
			return MFX_ERR_MORE_DATA; // Must still deliver queued packet!
		}
		if (pts == 5) {
			if (!grewBufferOnce && bs->MaxLength < 2048) {
				grewBufferOnce = true;
				*sp = nullptr;
				return MFX_ERR_NOT_ENOUGH_BUFFER;
			}
			CHECK(bs->MaxLength >= 2048, "Idle slot buffer must have doubled to >= 2048");
			*sp = sp5;
			pending.push_back({sp5, {bs, 5, 5, 0xA5}});
			return MFX_ERR_NONE;
		}
		return MFX_ERR_ABORTED;
	};
	ops.syncOp = [&](mfxSession, mfxSyncPoint sp, mfxU32) -> mfxStatus {
		if (sp == spExt) {
			++extSyncCalls;
			return MFX_ERR_NONE;
		}
		if (sp == sp1 && inExecReturned == 0) {
			++inExecReturned;
			return MFX_WRN_IN_EXECUTION;
		}
		syncOrder.push_back(sp);
		for (auto it = pending.begin(); it != pending.end(); ++it) {
			if (it->first == sp) {
				writeFakeBs(it->second.bs, it->second.pts, it->second.dts,
					    it->second.tag);
				pending.erase(it);
				return MFX_ERR_NONE;
			}
		}
		return MFX_ERR_INVALID_HANDLE;
	};
	ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
	ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };
	ops.sleepMs = [](uint32_t) {};

	VplEncoder enc;
	std::string err;
	CHECK(enc.InitForUnitTest(cfg, 4, 1024, ops, &err), "InitForUnitTest failed: " + err);

	std::vector<int64_t> gotPts;
	for (int64_t pts = 0; pts <= 5; ++pts) {
		RawNv12Frame f{yIn.data(), cfg.width, uvIn.data(), cfg.width, pts};
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(enc.EncodeFrame(f, &pkt, &got, &err),
		      "EncodeFrame failed at pts=" + std::to_string(pts) + ": " + err);
		if (got && pkt) {
			CHECK(pkt->data.size() == 8, "Expected 8-byte payload after DataOffset=4");
			gotPts.push_back(pkt->pts);
		}
	}

	std::vector<EncodedPacket> drained;
	CHECK(enc.Drain(drained, &err), "Drain failed: " + err);
	for (const auto &p : drained)
		gotPts.push_back(p.pts);

	enc.Close();
	const auto diag = enc.LastCloseDiagnostics();
	CHECK(diag.normalFlushAttempted && diag.reachedMoreData && diag.unfinishedInFlight == 0,
	      "Normal close diagnostics should report clean MORE_DATA flush");

	// Verify exact decode order: sp1 synced BEFORE sp2 even though BUSY returned sp2!
	CHECK(syncOrder.size() == 5 && syncOrder[0] == sp1 && syncOrder[1] == sp2 &&
		      syncOrder[2] == sp3 && syncOrder[3] == sp4 && syncOrder[4] == sp5,
	      "Sync order violated FIFO decode order on BUSY known non-oldest syncp");
	CHECK(extSyncCalls == 1, "Unknown external BUSY syncp must be waited once as barrier");
	CHECK(grewBufferOnce, "Idle-slot NOT_ENOUGH_BUFFER must trigger buffer growth");
	CHECK(inExecReturned == 1, "IN_EXECUTION path must have been exercised");
	CHECK((gotPts == std::vector<int64_t>{0, 1, 2, 3, 5}),
	      "Delivered PTS list must match exact non-duplicated decode order {0,1,2,3,5}");
	CHECK(fakeSurf.mapCount == 6 && fakeSurf.unmapCount == 6 && fakeSurf.releaseCount == 6,
	      "Every acquired surface must be mapped/unmapped/released exactly once");
}

void TestAsyncErrorRejectionsAndUnknownBusyTimeout()
{
	EncoderConfig cfg{};
	cfg.width = 64;
	cfg.height = 16;
	cfg.fpsNum = 60;
	cfg.fpsDen = 1;
	cfg.noProgressTimeoutMs = 40;

	FakeSurfacePool fakeSurf(cfg.width, cfg.height);
	std::vector<uint8_t> yIn(cfg.width * cfg.height, 11), uvIn(cfg.width * (cfg.height / 2), 22);
	RawNv12Frame f{yIn.data(), cfg.width, uvIn.data(), cfg.width, 0};

	// 1. MFX_ERR_NONE + null syncp MUST fail explicitly (never silently drop frame)
	{
		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &fakeSurf.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *, mfxBitstream *,
				     mfxSyncPoint *sp) {
			*sp = nullptr;
			return MFX_ERR_NONE;
		};
		ops.syncOp = [](mfxSession, mfxSyncPoint, mfxU32) { return MFX_ERR_NONE; };
		ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };

		VplEncoder enc;
		std::string err;
		CHECK(enc.InitForUnitTest(cfg, 1, 1024, ops, &err), "InitForUnitTest failed");
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(!enc.EncodeFrame(f, &pkt, &got, &err),
		      "MFX_ERR_NONE with null syncp must fail explicitly");
		CHECK(enc.AcceptedFrameCount() == 0, "Invalid submit result must not count as accepted");
		CHECK(enc.HasFatalError(), "Must mark fatal state");
		enc.Close();
		CHECK(!enc.LastCloseDiagnostics().normalFlushAttempted,
		      "Fatal Close must skip normal flush");
	}

	// 2. SyncOperation == MFX_ERR_NONE with DataLength == 0 MUST fail explicitly
	for (int mode = 0; mode < 3; ++mode) {
		const mfxSyncPoint sp1 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x201));
		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &fakeSurf.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *,
				      mfxBitstream *bs, mfxSyncPoint *sp) {
			bs->DataLength = mode == 0 ? 0 : 1;
			bs->TimeStamp = mode == 1 ? static_cast<mfxU64>(MFX_TIMESTAMP_UNKNOWN) : 0;
			bs->DecodeTimeStamp = mode == 2 ? MFX_TIMESTAMP_UNKNOWN : -1500;
			*sp = sp1;
			return MFX_ERR_NONE;
		};
		ops.syncOp = [](mfxSession, mfxSyncPoint, mfxU32) { return MFX_ERR_NONE; };
		ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };

		VplEncoder enc;
		std::string err;
		CHECK(enc.InitForUnitTest(cfg, 1, 1024, ops, &err), "InitForUnitTest failed");
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(!enc.EncodeFrame(f, &pkt, &got, &err),
		      "Invalid synchronized output must fail explicitly");
		CHECK(!got && !pkt && err.find(mode == 0 ? "zero DataLength" : "unknown PTS or DTS") != std::string::npos,
		      "Invalid packet must report the expected cause, got: " + err);
		enc.Close();
	}

	// 3. Repeated BUSY with unknown syncp MUST NOT reset budget -> must time out cleanly!
	{
		const mfxSyncPoint spExt =
			reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x777));
		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &fakeSurf.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *, mfxBitstream *,
				      mfxSyncPoint *sp) {
			*sp = spExt;
			return MFX_WRN_DEVICE_BUSY;
		};
		ops.syncOp = [](mfxSession, mfxSyncPoint, mfxU32) {
			Sleep(10);
			return MFX_ERR_NONE;
		};
		ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sleepMs = [](uint32_t ms) { Sleep(ms); };

		VplEncoder enc;
		std::string err;
		CHECK(enc.InitForUnitTest(cfg, 1, 1024, ops, &err), "InitForUnitTest failed");
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(!enc.EncodeFrame(f, &pkt, &got, &err),
		      "Repeated BUSY with unknown syncp must time out instead of resetting budget");
		CHECK(enc.HasFatalError(), "Timeout must set fatal state");
		enc.Close();
		CHECK(!enc.LastCloseDiagnostics().normalFlushAttempted,
		      "Fatal Close after timeout must skip secondary wait");
	}
}

void TestNv12AlignedEdgePadding()
{
	// Non-16-aligned 20x10 frame padded to 32x16 inside pitch=40 buffer.
	const uint32_t cropW = 20, cropH = 10, alignedW = 32, alignedH = 16, pitch = 40;
	std::vector<uint8_t> srcY(cropW * cropH, 0);
	std::vector<uint8_t> srcUV(cropW * (cropH / 2), 0);
	for (uint32_t y = 0; y < cropH; ++y) {
		for (uint32_t x = 0; x < cropW; ++x)
			srcY[y * cropW + x] = static_cast<uint8_t>(10 + y * 5 + (x == cropW - 1 ? 99 : 0));
	}
	for (uint32_t y = 0; y < cropH / 2; ++y) {
		for (uint32_t x = 0; x < cropW; x += 2) {
			srcUV[y * cropW + x] = static_cast<uint8_t>(100 + y);
			srcUV[y * cropW + x + 1] = static_cast<uint8_t>(200 + y);
		}
		srcUV[y * cropW + cropW - 2] = static_cast<uint8_t>(50 + y);
		srcUV[y * cropW + cropW - 1] = static_cast<uint8_t>(60 + y);
	}

	std::vector<uint8_t> dstY(pitch * alignedH, 0xCC);
	std::vector<uint8_t> dstUV(pitch * (alignedH / 2), 0xCC);
	RawNv12Frame f{srcY.data(), cropW, srcUV.data(), cropW, 0};
	CopyNv12WithAlignedEdgePadding(f, dstY.data(), dstUV.data(), pitch, cropW, cropH, alignedW,
				       alignedH);

	// Right edge [cropW..alignedW) replicated from column cropW-1; beyond alignedW untouched (0xCC).
	for (uint32_t y = 0; y < cropH; ++y) {
		const uint8_t expectedRight = srcY[y * cropW + (cropW - 1)];
		for (uint32_t x = cropW; x < alignedW; ++x)
			CHECK(dstY[y * pitch + x] == expectedRight, "Y right-edge padding mismatch");
		for (uint32_t x = alignedW; x < pitch; ++x)
			CHECK(dstY[y * pitch + x] == 0xCC, "Must not overwrite beyond alignedW");
	}
	// Bottom edge [cropH..alignedH) replicated from row cropH-1 (including right-edge padded cols).
	for (uint32_t y = cropH; y < alignedH; ++y) {
		for (uint32_t x = 0; x < alignedW; ++x)
			CHECK(dstY[y * pitch + x] == dstY[(cropH - 1) * pitch + x],
			      "Y bottom-edge padding mismatch");
	}
	// UV right edge replicates last (U,V) pair; bottom rows replicate last active UV row.
	for (uint32_t y = 0; y < cropH / 2; ++y) {
		for (uint32_t x = cropW; x < alignedW; x += 2) {
			CHECK(dstUV[y * pitch + x] == static_cast<uint8_t>(50 + y),
			      "U right-edge padding mismatch");
			CHECK(dstUV[y * pitch + x + 1] == static_cast<uint8_t>(60 + y),
			      "V right-edge padding mismatch");
		}
		for (uint32_t x = alignedW; x < pitch; ++x)
			CHECK(dstUV[y * pitch + x] == 0xCC, "UV must not overwrite beyond alignedW");
	}
	for (uint32_t y = cropH / 2; y < alignedH / 2; ++y) {
		for (uint32_t x = 0; x < alignedW; ++x)
			CHECK(dstUV[y * pitch + x] == dstUV[(cropH / 2 - 1) * pitch + x],
			      "UV bottom-edge padding mismatch");
	}
}

void TestSurfaceFillFailureCleanup()
{
	EncoderConfig config{};
	config.width = 64;
	config.height = 16;
	for (int failure = 0; failure < 6; ++failure) {
		FakeSurfacePool surface(config.width, config.height);
		switch (failure) {
		case 0: surface.surf.Data.Locked = 1; break;
		case 1: surface.surf.Info.CropX = 2; break;
		case 2: surface.mapStatus = MFX_ERR_DEVICE_FAILED; break;
		case 3: surface.invalidPitch = true; break;
		case 4: surface.missingUv = true; break;
		case 5: surface.unmapStatus = MFX_ERR_DEVICE_FAILED; break;
		}
		int submissions = 0;
		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &surface.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *, mfxBitstream *, mfxSyncPoint *) {
			++submissions;
			return MFX_ERR_MORE_DATA;
		};
		ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };
		VplEncoder encoder;
		std::string error;
		CHECK(encoder.InitForUnitTest(config, 4, 1024, ops, &error), "Fake encoder initialization");
		const RawNv12Frame input{surface.yBuf.data(), config.width,
			surface.uvBuf.data(), config.width, 0};
		EncodedPacket *packet = nullptr;
		bool received = true;
		CHECK(!encoder.EncodeFrame(input, &packet, &received, &error), "Invalid fill must fail");
		CHECK(!received && !packet && !error.empty() && encoder.HasFatalError(), "Fill failure output state");
		CHECK(submissions == 0 && encoder.AcceptedFrameCount() == 0, "Failed fill must not submit");
		CHECK(surface.mapCount == (failure < 2 ? 0 : 1), "Only valid surface state permits Map");
		CHECK(surface.unmapCount == (failure < 3 ? 0 : 1), "Each successful Map has one Unmap");
		CHECK(surface.releaseCount == 1, "Failed fill releases acquired surface once");
		encoder.Close();
		CHECK(submissions == 0 && surface.releaseCount == 1, "Fatal close skips flush and double release");
	}
}

void TestCloseAbortsImmediatelyOnSyncFatalAndCallbackFatal()
{
	EncoderConfig cfg{};
	cfg.width = 64;
	cfg.height = 16;
	cfg.fpsNum = 60;
	cfg.fpsDen = 1;
	cfg.noProgressTimeoutMs = 200;

	FakeSurfacePool fakeSurf(cfg.width, cfg.height);
	std::vector<uint8_t> yIn(cfg.width * cfg.height, 33), uvIn(cfg.width * (cfg.height / 2), 44);
	RawNv12Frame f{yIn.data(), cfg.width, uvIn.data(), cfg.width, 0};

	// Case 1: Close() BUSY with known syncp where syncOldestInFlight returns MFX_ERR_DEVICE_FAILED.
	// Must abort flush immediately (no extra NULL submit, no trailing sync loop calls).
	{
		const mfxSyncPoint sp1 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x301));
		const mfxSyncPoint sp2 = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x302));
		int submitCount = 0;
		int nullSubmits = 0;
		int syncCalls = 0;
		int encodeCloseCalls = 0;
		int sessionCloseCalls = 0;

		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &fakeSurf.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *surf,
				      mfxBitstream *bs, mfxSyncPoint *sp) {
			if (surf != nullptr) {
				++submitCount;
				bs->DataLength = 8;
				bs->DataOffset = 0;
				bs->TimeStamp = 0;
				bs->DecodeTimeStamp = 0;
				*sp = (submitCount == 1) ? sp1 : sp2;
				return MFX_ERR_NONE;
			}
			++nullSubmits;
			// Return BUSY referencing known second slot sp2.
			*sp = sp2;
			return MFX_WRN_DEVICE_BUSY;
		};
		ops.syncOp = [&](mfxSession, mfxSyncPoint, mfxU32) {
			++syncCalls;
			return MFX_ERR_DEVICE_FAILED;
		};
		ops.encodeClose = [&](mfxSession) {
			++encodeCloseCalls;
			return MFX_ERR_NONE;
		};
		ops.sessionClose = [&](mfxSession) {
			++sessionCloseCalls;
			return MFX_ERR_NONE;
		};

		VplEncoder enc;
		std::string err;
		CHECK(enc.InitForUnitTest(cfg, 4, 1024, ops, &err), "InitForUnitTest failed");
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(enc.EncodeFrame(f, &pkt, &got, &err) && !got, "Frame 0 enqueue: " + err);
		f.obsPts = 1;
		CHECK(enc.EncodeFrame(f, &pkt, &got, &err) && !got, "Frame 1 enqueue: " + err);

		enc.Close();
		const auto &diag = enc.LastCloseDiagnostics();
		CHECK(diag.normalFlushAttempted, "Normal close should attempt flush");
		CHECK(!diag.reachedMoreData, "Aborted flush must not report reachedMoreData");
		CHECK(diag.flushStatus == MFX_ERR_DEVICE_FAILED, "Must record DEVICE_FAILED status");
		CHECK(diag.unfinishedInFlight == 2, "In-flight slots must stay preserved until Close");
		CHECK(nullSubmits == 1, "Must NOT submit another NULL frame after BUSY sync fatal");
		CHECK(syncCalls == 1, "Must NOT enter trailing sync loop after flush sync fatal");
		CHECK(encodeCloseCalls == 1 && sessionCloseCalls == 1,
		      "Must proceed directly to ENCODE_Close and MFXClose");
	}

	// Case 2: MarkFatalFromCallback marks fatal so Close skips normal flush completely.
	{
		int nullSubmits = 0;
		VplOps ops{};
		ops.getSurface = [&](mfxSession, mfxFrameSurface1 **out) {
			*out = &fakeSurf.surf;
			return MFX_ERR_NONE;
		};
		ops.encodeAsync = [&](mfxSession, mfxEncodeCtrl *, mfxFrameSurface1 *surf,
				      mfxBitstream *, mfxSyncPoint *sp) {
			if (!surf)
				++nullSubmits;
			*sp = reinterpret_cast<mfxSyncPoint>(static_cast<uintptr_t>(0x303));
			return MFX_ERR_NONE;
		};
		ops.syncOp = [](mfxSession, mfxSyncPoint, mfxU32) { return MFX_ERR_NONE; };
		ops.encodeClose = [](mfxSession) { return MFX_ERR_NONE; };
		ops.sessionClose = [](mfxSession) { return MFX_ERR_NONE; };

		VplEncoder enc;
		std::string err;
		CHECK(enc.InitForUnitTest(cfg, 4, 1024, ops, &err), "InitForUnitTest failed");
		EncodedPacket *pkt = nullptr;
		bool got = false;
		CHECK(enc.EncodeFrame(f, &pkt, &got, &err), "Enqueue frame: " + err);
		enc.MarkFatalFromCallback("Simulated callback exception");
		CHECK(enc.HasFatalError(), "MarkFatalFromCallback must mark fatal");
		enc.Close();
		CHECK(!enc.LastCloseDiagnostics().normalFlushAttempted && nullSubmits == 0,
		      "Close after MarkFatalFromCallback must skip normal flush");
	}
}

} // namespace

int main()
{
	TestPersistentKeyFormatAndParse();
	TestValidateNv12Dimensions();
	TestNv12AlignedEdgePadding();
	TestThreeTierAdapterResolution();
	TestInitialDefaultPreselection();
	TestTimestampsNonIntegerAndDivisor();
	TestBitstreamSizingAndGrowth();
	TestHevcIdrParameterSetInjection();
	TestNoProgressBudget();
	TestAsyncBusyKnownAndUnknownSyncPointsAndInExecution();
	TestAsyncErrorRejectionsAndUnknownBusyTimeout();
	TestSurfaceFillFailureCleanup();
	TestCloseAbortsImmediatelyOnSyncFatalAndCallbackFatal();

	if (g_failures == 0) {
		std::cout << "[PASS] All unit tests passed.\n";
		return 0;
	}
	std::cerr << "[FAIL] " << g_failures << " unit test assertion(s) failed.\n";
	return 1;
}
