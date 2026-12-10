// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-encoder.hpp"
#include "vpl-runtime.hpp"

#include <chrono>
#include <cstdint>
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

void TestThreeTierAdapterResolution()
{
	const auto uhd = MakeAdapter(1, 0xA780, 0xD0001458, 0, 2, 0, 0x15C6A, false, true, false,
				     "Intel UHD 770");
	const auto b580 = MakeAdapter(0, 0xE20B, 0x21151EF7, 3, 0, 0, 0x15823, true, true, true,
				      "Intel Arc B580");
	std::vector<AdapterInfo> dual = {uhd, b580};

	// Tier 1: exact match supporting HEVC
	{
		auto r = ResolveAdapter(dual, uhd.persistentKey, CodecKind::HEVC);
		CHECK(r.ok && r.tier == ResolveTier::ExactMatch && r.selected.luid == uhd.luid,
		      "Tier 1 exact HEVC match should succeed");
	}

	// Tier 1: exact physical card present, lacks AV1 -> MUST fail immediately, NEVER fall into Tier 2!
	{
		const auto uhdOtherSlot = MakeAdapter(2, 0xA780, 0xD0001458, 5, 0, 0, 0x99999,
						      false, true, true, "Hypothetical AV1 Card");
		std::vector<AdapterInfo> withOther = {uhd, uhdOtherSlot};
		auto r = ResolveAdapter(withOther, uhd.persistentKey, CodecKind::AV1);
		CHECK(!r.ok && r.tier == ResolveTier::Failed,
		      "Exact card lacking codec must fail instead of falling through to Tier 2");
	}

	// Tier 2: PCI bus shifted (03:00.0 -> 04:00.0), single physical model -> rematch with WARNING
	{
		const auto b580Shifted = MakeAdapter(0, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						     true, true, "Intel Arc B580");
		std::vector<AdapterInfo> shifted = {uhd, b580Shifted};
		auto r = ResolveAdapter(shifted, b580.persistentKey, CodecKind::HEVC);
		CHECK(r.ok && r.tier == ResolveTier::PciShiftRematch &&
			      r.selected.pciBus == 4 && !r.warning.empty(),
		      "Tier 2 unique model shift should rematch with warning");
	}

	// Tier 2: duplicate entries with SAME physical LUID -> deduplicated to 1 physical GPU -> succeeds
	{
		const auto b580DupLuid1 = MakeAdapter(0, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						      true, true, "Intel Arc B580");
		const auto b580DupLuid2 = MakeAdapter(3, 0xE20B, 0x21151EF7, 4, 0, 0, 0x15823, true,
						      true, true, "Intel Arc B580");
		std::vector<AdapterInfo> dupLuid = {uhd, b580DupLuid1, b580DupLuid2};
		auto r = ResolveAdapter(dupLuid, b580.persistentKey, CodecKind::HEVC);
		CHECK(r.ok && r.tier == ResolveTier::PciShiftRematch,
		      "Duplicate entries sharing one physical LUID must deduplicate to 1 card");
	}

	// Tier 3: TWO distinct physical LUIDs of same model after PCI shift -> AMBIGUOUS failure,
	// even if one lacks target codec (must NOT mask physical ambiguity via codec filtering!).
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

	// Tier 3: saved GPU completely missing -> MUST fail, NEVER fall back to another model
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

	// OBS renders on B580 -> preselect UHD 770
	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, b580.luid, &reason);
		CHECK(sel.has_value() && sel->luid == uhd.luid,
		      "Should preselect UHD 770 when OBS renders on B580");
	}
	// OBS renders on UHD 770 -> preselect B580
	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, uhd.luid, &reason);
		CHECK(sel.has_value() && sel->luid == b580.luid,
		      "Should preselect B580 when OBS renders on UHD 770");
	}
	// OBS video uninitialized (nullopt) -> deterministic fallback prefers integrated GPU (UHD 770)
	{
		std::string reason;
		auto sel = SelectInitialDefaultAdapter(dual, CodecKind::HEVC, std::nullopt, &reason);
		CHECK(sel.has_value() && sel->luid == uhd.luid && !reason.empty(),
		      "Video-uninitialized fallback should deterministically pick iGPU");
	}
	// Single GPU matching OBS render LUID -> still preselects it
	{
		std::vector<AdapterInfo> single = {b580};
		auto sel = SelectInitialDefaultAdapter(single, CodecKind::HEVC, b580.luid);
		CHECK(sel.has_value() && sel->luid == b580.luid,
		      "Single GPU system should select the only capable GPU");
	}
}

void TestTimestampsNonIntegerAndDivisor()
{
	// 59.94 fps (60000/1001): frame k has obsPts = k * 1001
	for (int64_t k = 0; k < 5000; ++k) {
		const int64_t obsPts = k * 1001;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 60000);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 60000, 1001);
		CHECK(backPts == obsPts, "59.94 fps PTS roundtrip mismatch at frame " +
						 std::to_string(k));
	}

	// Negative initial DTS for B-frames at 59.94 fps (-1, -2, -3 frames)
	// Frame duration in 90 kHz is 90000 * 1001 / 60000 = 1501.5 ticks
	CHECK(TsMfxToObs(-1501, 60000, 1001) == -1001, "59.94 fps -1 frame DTS mismatch");
	CHECK(TsMfxToObs(-3003, 60000, 1001) == -2002, "59.94 fps -2 frame DTS mismatch");
	CHECK(TsMfxToObs(-4504, 60000, 1001) == -3003, "59.94 fps -3 frame DTS mismatch");

	// frame_rate_divisor = 2 on 60/1 -> effective voi = 60/2, step = 2
	for (int64_t k = 0; k < 1000; ++k) {
		const int64_t obsPts = k * 2;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 60);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 60, 2);
		CHECK(backPts == obsPts, "60/2 (divisor=2) PTS roundtrip mismatch");
	}
	CHECK(TsMfxToObs(-6000, 60, 2) == -4, "60/2 -2 frame DTS mismatch");

	// 119.88 fps (120000/1001) - ensures uint32_t fpsNum does not truncate to uint16_t
	for (int64_t k = 0; k < 500; ++k) {
		const int64_t obsPts = k * 1001;
		const mfxU64 mfxPts = TsObsToMfx(obsPts, 120000);
		const int64_t backPts = TsMfxToObs(static_cast<int64_t>(mfxPts), 120000, 1001);
		CHECK(backPts == obsPts, "119.88 fps PTS roundtrip mismatch");
	}
}

void TestBitstreamSizingAndGrowth()
{
	// 2560x1440 NV12 = 2560*1440*3/2 = 5,529,600 bytes
	const size_t s1 = ComputeInitialBitstreamSize(2560, 1440, 1250, 1);
	CHECK(s1 == 2560ULL * 1440ULL * 3ULL / 2ULL, "1440p initial buffer should be at least NV12 size");

	// High BRCParamMultiplier drives larger buffer
	const size_t s2 = ComputeInitialBitstreamSize(1920, 1080, 10000, 2);
	CHECK(s2 == 20000000ULL, "BufferSizeInKB * 1000 * BRCParamMultiplier mismatch");

	// Safe doubling up to ceiling
	auto next = ComputeNextBitstreamSize(8ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(next.has_value() && *next == 16ULL * 1024 * 1024, "Expected 16 MiB");
	next = ComputeNextBitstreamSize(20ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(next.has_value() && *next == 32ULL * 1024 * 1024, "Expected clamp to 32 MiB");
	next = ComputeNextBitstreamSize(32ULL * 1024 * 1024, 32ULL * 1024 * 1024);
	CHECK(!next.has_value(), "At ceiling must return nullopt");
}

void TestHevcIdrParameterSetInjection()
{
	// Synthetic Annex-B HEVC NAL units:
	// AUD (type 35 => hdr byte = 35 << 1 = 0x46)
	const std::vector<uint8_t> aud = {0x00, 0x00, 0x00, 0x01, 0x46, 0x01, 0x50};
	// VPS (type 32 => 0x40)
	const std::vector<uint8_t> vps = {0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0xAA, 0xBB};
	// SPS (type 33 => 0x42)
	const std::vector<uint8_t> sps = {0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0xCC, 0xDD};
	// PPS (type 34 => 0x44)
	const std::vector<uint8_t> pps = {0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xEE};
	// IDR_W_RADL (type 19 => 0x26)
	const std::vector<uint8_t> idr = {0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0x11, 0x22, 0x33};

	auto concat = [](std::initializer_list<std::vector<uint8_t>> parts) {
		std::vector<uint8_t> out;
		for (const auto &p : parts)
			out.insert(out.end(), p.begin(), p.end());
		return out;
	};

	// SplitHevcParameterSets roundtrip
	{
		auto blob = concat({vps, sps, pps});
		std::vector<uint8_t> sv, ss, sp;
		SplitHevcParameterSets(blob.data(), blob.size(), sv, ss, sp);
		CHECK(sv == vps && ss == sps && sp == pps, "SplitHevcParameterSets failed");
	}

	// Case 1: Already has AUD + VPS + SPS + PPS + IDR -> returns false (no rewrite/duplication)
	{
		auto pkt = concat({aud, vps, sps, pps, idr});
		std::vector<uint8_t> out;
		CHECK(!EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "Complete packet should not be rewritten");
	}

	// Case 2: Bare IDR only -> VPS + SPS + PPS + IDR
	{
		std::vector<uint8_t> out;
		CHECK(EnsureHevcIdrParameterSets(idr.data(), idr.size(), vps, sps, pps, out),
		      "Bare IDR should inject VPS/SPS/PPS");
		CHECK(out == concat({vps, sps, pps, idr}), "Unexpected bare IDR injection layout");
	}

	// Case 3: AUD + IDR -> AUD + VPS + SPS + PPS + IDR (preserves leading AUD!)
	{
		auto pkt = concat({aud, idr});
		std::vector<uint8_t> out;
		CHECK(EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "AUD+IDR should inject after AUD");
		CHECK(out == concat({aud, vps, sps, pps, idr}), "AUD ordering violated");
	}

	// Case 4: AUD + PPS + IDR (driver emitted PPS only) -> injects ONLY missing VPS & SPS, NO duplicate PPS!
	{
		auto pkt = concat({aud, pps, idr});
		std::vector<uint8_t> out;
		CHECK(EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "AUD+PPS+IDR should inject missing VPS/SPS");
		CHECK(out == concat({aud, vps, sps, pps, idr}),
		      "Partial header injection duplicated PPS or broke AUD->VPS->SPS->PPS order");
	}

	// Case 5: VPS + SPS + IDR (missing PPS only) -> injects ONLY PPS
	{
		auto pkt = concat({vps, sps, idr});
		std::vector<uint8_t> out;
		CHECK(EnsureHevcIdrParameterSets(pkt.data(), pkt.size(), vps, sps, pps, out),
		      "VPS+SPS+IDR should inject missing PPS");
		CHECK(out == concat({vps, sps, pps, idr}),
		      "Missing-PPS-only injection produced wrong layout");
	}
}

void TestNoProgressBudget()
{
	using Clock = NoProgressBudget::Clock;
	const auto t0 = Clock::now();
	NoProgressBudget b(60000, t0);

	CHECK(b.RemainingMs(t0) == 60000, "Initial remaining budget must be 60000 ms");
	// Simulated MFX_WRN_IN_EXECUTION polls at +25s and +50s without RecordProgress()
	CHECK(b.RemainingMs(t0 + std::chrono::seconds(25)) == 35000,
	      "Remaining budget must shrink without resetting");
	CHECK(b.RemainingMs(t0 + std::chrono::seconds(50)) == 10000,
	      "Remaining budget at 50s must be 10000 ms");
	CHECK(!b.IsExpired(t0 + std::chrono::seconds(59)), "Not expired at 59s");
	CHECK(b.IsExpired(t0 + std::chrono::seconds(60)), "Must expire at 60s");

	// Forward progress resets timer
	b.RecordProgress(t0 + std::chrono::seconds(55));
	CHECK(b.RemainingMs(t0 + std::chrono::seconds(60)) == 55000,
	      "Progress at 55s must yield 55000 ms remaining at 60s");
}

} // namespace

int main()
{
	TestPersistentKeyFormatAndParse();
	TestThreeTierAdapterResolution();
	TestInitialDefaultPreselection();
	TestTimestampsNonIntegerAndDivisor();
	TestBitstreamSizingAndGrowth();
	TestHevcIdrParameterSetInjection();
	TestNoProgressBudget();

	if (g_failures == 0) {
		std::cout << "[PASS] All unit tests passed.\n";
		return 0;
	}
	std::cerr << "[FAIL] " << g_failures << " unit test assertion(s) failed.\n";
	return 1;
}
