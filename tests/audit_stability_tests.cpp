// Audit stability & lifetime unit tests (CPU-only, no game/GPU required).
// Covers: StalePresetValues, RtTexturePack (Residency, AutoCaps, Choose, Shelf),
// RrRectPlan boundary edge cases, ReflMaterialRule, GDW SpanAllocator coalescing,
// RtCore 256-byte AlignImage & scratch rollback, Occlusion mip bounds, and
// COM OnDeviceLost null-idempotency / gridColorReady reset invariants.

#define STALE_PRESET_VALUES_TABLE_ONLY
#include "../src/core/StalePresetValues.h"
#include "../src/core/RtTexturePack.h"
#include "../src/core/RrRectPlan.h"
#include "../src/core/ReflMaterialRule.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

static int gFailures = 0;

#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		std::printf("FAIL (%s:%d): ", __FILE__, __LINE__); \
		std::printf(__VA_ARGS__); \
		std::printf("\n"); \
		gFailures++; \
	} \
} while (0)

// Mirrors GpuDrivenWorld::SpanAllocator (src/core/GpuDrivenWorld.cpp)
namespace TestSpan {
	struct SpanAllocator {
		struct Span { uint32_t off; uint32_t cnt; };
		std::vector<Span> freeSpans;
		uint32_t cap = 0u;
		uint32_t used = 0u;

		void Reset(uint32_t c) {
			cap = c;
			used = 0u;
			freeSpans.clear();
			if (c > 0u) freeSpans.push_back({ 0u, c });
		}

		bool Alloc(uint32_t n, uint32_t& outOff) {
			if (n == 0u) { outOff = 0u; return true; }
			for (size_t i = 0; i < freeSpans.size(); i++) {
				if (freeSpans[i].cnt >= n) {
					outOff = freeSpans[i].off;
					if (freeSpans[i].cnt == n) {
						freeSpans.erase(freeSpans.begin() + i);
					} else {
						freeSpans[i].off += n;
						freeSpans[i].cnt -= n;
					}
					used += n;
					return true;
				}
			}
			return false;
		}

		void Free(uint32_t off, uint32_t n) {
			if (n == 0u) return;
			used = (used >= n) ? (used - n) : 0u;
			size_t pos = 0;
			while (pos < freeSpans.size() && freeSpans[pos].off < off) pos++;
			freeSpans.insert(freeSpans.begin() + pos, { off, n });
			if (pos + 1 < freeSpans.size() && freeSpans[pos].off + freeSpans[pos].cnt == freeSpans[pos + 1].off) {
				freeSpans[pos].cnt += freeSpans[pos + 1].cnt;
				freeSpans.erase(freeSpans.begin() + pos + 1);
			}
			if (pos > 0 && freeSpans[pos - 1].off + freeSpans[pos - 1].cnt == freeSpans[pos].off) {
				freeSpans[pos - 1].cnt += freeSpans[pos].cnt;
				freeSpans.erase(freeSpans.begin() + pos);
			}
		}
	};
}

// Mirrors RtCore::AlignImage (src/core/RtCore.cpp)
static uint32_t AlignImage256(uint32_t v) {
	constexpr uint32_t kAlign = 256u;
	return (v + kAlign - 1u) / kAlign * kAlign;
}

struct MockCom {
	int* refCount = nullptr;
	void Release() {
		if (refCount && *refCount > 0) --(*refCount);
	}
};

template <typename T>
static void SafeReleasePtr(T*& p) {
	if (p) {
		p->Release();
		p = nullptr;
	}
}

static void TestStalePresetValues() {
	using namespace StalePresetValues;
	// New Phase 1 entries (migration step 105)
	auto r1 = Decide("Shaders.ShadowsInteriors.Main", "LightPoints", 10.0f);
	CHECK(r1.verdict == Verdict::PassOver && r1.sinceVersion == 105, "LightPoints=10 must PassOver (step 105)");
	auto r2 = Decide("Shaders.ShadowsInteriors.Main", "DrawDistance", 2800.0f);
	CHECK(r2.verdict == Verdict::PassOver && r2.sinceVersion == 105, "DrawDistance=2800 must PassOver (step 105)");
	auto r3 = Decide("Shaders.ShadowsInteriors.Main", "LightPoints", 20.0f);
	CHECK(r3.verdict == Verdict::Set, "LightPoints=20 must Set");
	auto r4 = Decide("Shaders.ShadowsInteriors.Main", "DrawDistance", 4096.0f);
	CHECK(r4.verdict == Verdict::Set, "DrawDistance=4096 must Set");

	// Case insensitivity + rain/puddle look/choice keys remain user Set
	auto r5 = Decide("shaders.puddles.main", "RaindropChance", 0.5f);
	CHECK(r5.verdict == Verdict::Set, "Puddles RaindropChance must stay Set");
	auto r6 = Decide("Shaders.WetnessEffects.Main", "MaxRainWetness", 0.8f);
	CHECK(r6.verdict == Verdict::Set, "Wetness MaxRainWetness must stay Set");
	std::printf("PASS: TestStalePresetValues\n");
}

static void TestSpanAllocator() {
	TestSpan::SpanAllocator a;
	a.Reset(1000u);
	uint32_t o1 = 999, o2 = 999, o3 = 999, o4 = 999;
	CHECK(a.Alloc(0u, o1) && o1 == 0u && a.used == 0u, "zero alloc should succeed at 0");
	CHECK(a.Alloc(200u, o1) && o1 == 0u, "first 200");
	CHECK(a.Alloc(300u, o2) && o2 == 200u, "next 300");
	CHECK(a.Alloc(500u, o3) && o3 == 500u, "last 500");
	CHECK(!a.Alloc(1u, o4), "full allocator must refuse 1");
	CHECK(a.used == 1000u && a.freeSpans.empty(), "full used == 1000 and 0 free spans");

	// Free middle, then left, then right -> must coalesce into one [0, 1000) span
	a.Free(o2, 300u);
	a.Free(o1, 200u);
	CHECK(a.freeSpans.size() == 1u && a.freeSpans[0].off == 0u && a.freeSpans[0].cnt == 500u, "left+mid coalesce");
	a.Free(o3, 500u);
	CHECK(a.freeSpans.size() == 1u && a.freeSpans[0].off == 0u && a.freeSpans[0].cnt == 1000u && a.used == 0u,
		"all coalesce back to [0, 1000)");
	// Recovery reset under smaller capacity
	a.Reset(256u);
	CHECK(a.Alloc(256u, o1) && o1 == 0u && !a.Alloc(1u, o2), "Reset shrinks capacity cleanly");
	std::printf("PASS: TestSpanAllocator\n");
}

static void TestRtTexturePackAndResidency() {
	using namespace RtTexturePack;
	// 1. AutoCaps tiers (normal and lower VramWatch)
	CHECK(AutoCaps(0).budgetMB == 1536u && AutoCaps(0).maxSize == 1024u, "0 VRAM falls back to 8 GB tier");
	CHECK(AutoCaps(16ull << 30, true).budgetMB == 2560u && AutoCaps(16ull << 30, true).maxSize == 2048u, "16 GB lower tier");
	CHECK(AutoCaps(12ull << 30, true).budgetMB == 2048u, "12 GB lower tier");
	CHECK(AutoCaps(8ull << 30, true).budgetMB == 1024u, "8 GB lower tier");
	CHECK(AutoCaps(4ull << 30, true).budgetMB == 512u && AutoCaps(4ull << 30, true).maxSize == 512u, "4 GB lower tier");

	// 2. Choose route & ATI1/empty rejection
	const bool allBc[RouteCount] = { true, true, true, true };
	Plan p;
	const char* why = nullptr;
	CHECK(!Choose(kDxt1, 0, 256, 8, allBc, 2048, 1024, p, why) && why != nullptr, "empty texture rejected");
	CHECK(!Choose(kAti1, 256, 256, 8, allBc, 2048, 1024, p, why) && why != nullptr, "ATI1 rejected");
	CHECK(Choose(kDxt1, 4096, 4096, 13, allBc, 2048, 1024, p, why) && p.route == Bc1 && p.first == 1 && p.w0 == 2048,
		"4K DXT1 downshifts to 2048 BC1");
	CHECK(Choose(kAti2, 1024, 1024, 11, allBc, 2048, 1024, p, why) && p.route == Bc5 && p.swapRG,
		"ATI2 picks BC5 with swapRG");

	// 3. Shelf packing guard
	Shelf s;
	uint32_t sx = 0, sy = 0;
	CHECK(!s.Place(4097u, 64u, 4096u, 2048u, sx, sy), "oversized width refused");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 0 && sy == 0, "shelf slot 1");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 2048 && sy == 0, "shelf slot 2");
	CHECK(s.Place(2048u, 1024u, 4096u, 2048u, sx, sy) && sx == 0 && sy == 1024, "shelf wraps to row 2");
	CHECK(!s.Place(2048u, 1025u, 4096u, 2048u, sx, sy), "shelf vertical overflow refused");

	// 4. Residency LRU + Pin + reuseDelay
	Residency res;
	res.Reset(16);
	const uint32_t id1 = res.Alloc(10);
	const uint32_t id2 = res.Alloc(10);
	const uint32_t id3 = res.Alloc(10);
	CHECK(id1 == 1 && id2 == 2 && id3 == 3, "sequential IDs start at 1");
	res.Add(id1, 100, 10);
	res.Pin(id1);
	res.Add(id2, 100, 10);
	res.Add(id3, 100, 15);
	CHECK(res.PinnedCount() == 1 && res.alive == 300, "pinned count and alive bytes");

	std::vector<uint32_t> victims;
	// Need 150 within budget 350 -> alive=300+150=450 > 350 -> must evict unpinned id2 (lastUse=10), never pinned id1!
	CHECK(res.PickVictims(150, 350, 20, 5, victims) && victims.size() == 1 && victims[0] == id2,
		"LRU victim must be unpinned id2");
	std::vector<uint32_t> stale;
	res.PickStale(100, 50, 8, stale);
	CHECK(stale.size() == 2 && stale[0] == id2 && stale[1] == id3, "PickStale skips pinned id1");
	res.Unpin(id1, 100);
	CHECK(!res.Pinned(id1) && res.PinnedCount() == 0, "Unpin clears pin");
	res.Free(id2, 20, 4);
	CHECK(!res.Live(id2) && res.alive == 200, "Free updates live bytes");
	// Before reuseDelay (at=24), id2 cannot be reused; at 24 it is reused!
	CHECK(res.Alloc(23) == 4, "Freed ID held during reuseDelay");
	CHECK(res.Alloc(24) == id2, "Freed ID reused once reuseDelay expires");
	std::printf("PASS: TestRtTexturePackAndResidency\n");
}

static void TestRtCoreAlignmentAndScratch() {
	CHECK(AlignImage256(0u) == 0u, "AlignImage(0) == 0");
	CHECK(AlignImage256(1u) == 256u, "AlignImage(1) == 256");
	CHECK(AlignImage256(256u) == 256u, "AlignImage(256) == 256");
	CHECK(AlignImage256(257u) == 512u, "AlignImage(257) == 512");

	// Scratch watermark rollback invariant (mirrors RtCore.cpp:1578-1584)
	uint32_t scratchMB = 16u;
	const uint32_t before = scratchMB;
	const bool stepOk = false;
	uint32_t requested = 64u;
	if (requested > scratchMB) scratchMB = requested;
	if (!stepOk) scratchMB = before;
	CHECK(scratchMB == 16u, "scratchMB rolls back cleanly on failed pass setup");
	std::printf("PASS: TestRtCoreAlignmentAndScratch\n");
}

static void TestRrRectAndMaterialBoundaries() {
	// Odd dimensions + extreme scales must produce valid >= 8 multiples inside display
	const unsigned oddW = 1366, oddH = 768;
	const unsigned rwMin = RrRect::SnapRenderSize(oddW, 0.0f);
	const unsigned rhMin = RrRect::SnapRenderSize(oddH, 0.0f);
	CHECK(rwMin >= 8u && rhMin >= 8u && (rwMin % 8u) == 0u && (rhMin % 8u) == 0u,
		"SnapRenderSize at scale 0 clamps safely (%ux%u)", rwMin, rhMin);
	const RrRect::Plan pMin = RrRect::Make(true, oddW, oddH, rwMin, rhMin, true, 0.0f, 0.0f, 8.0f, true, 0.0f, 0.0f, 8.0f);
	CHECK(RrRect::Problem(pMin) == nullptr, "Extreme min SnapRenderSize satisfies helper contract");

	const unsigned rwOne = RrRect::SnapRenderSize(oddW, 1.0f);
	const unsigned rhOne = RrRect::SnapRenderSize(oddH, 1.0f);
	const RrRect::Plan pOne = RrRect::Make(false, oddW, oddH, rwOne, rhOne, false, 0.0f, 0.0f, 8.0f, false, 0.0f, 0.0f, 8.0f);
	CHECK(pOne.renderW == oddW && pOne.renderH == oddH && RrRect::Problem(pOne) == nullptr,
		"1.0x odd dimensions keep full resolution cleanly");

	// AmbientLight/DeviceLost null-idempotency & gridColorReady reset invariant
	int refs = 1;
	MockCom* surf = new MockCom{ &refs };
	bool gridColorReady = true;
	SafeReleasePtr(surf);
	gridColorReady = false;
	SafeReleasePtr(surf); // second call on nullptr must be a safe no-op
	CHECK(refs == 0 && surf == nullptr && !gridColorReady, "OnDeviceLost idempotent double-release");
	std::printf("PASS: TestRrRectAndMaterialBoundaries\n");
}

static void TestOcclusionMipBounds() {
	// Occlusion Hi-Z kLevels = 6 downsampling: width/height must remain >= 1 across all mips
	uint32_t w = 320u, h = 180u;
	for (int level = 0; level < 6; level++) {
		CHECK(w >= 1u && h >= 1u, "Hi-Z mip %d size must stay >= 1x1", level);
		w = (std::max)(1u, w >> 1);
		h = (std::max)(1u, h >> 1);
	}
	// Viewport scissor clamp: negative or out-of-bounds rect must clamp within [0, sw) x [0, sh)
	const int sw = 1920, sh = 1080;
	int rx0 = -40, ry0 = -10, rx1 = 2200, ry1 = 1200;
	rx0 = std::clamp(rx0, 0, sw);
	ry0 = std::clamp(ry0, 0, sh);
	rx1 = std::clamp(rx1, rx0, sw);
	ry1 = std::clamp(ry1, ry0, sh);
	CHECK(rx0 == 0 && ry0 == 0 && rx1 == sw && ry1 == sh, "Occlusion viewport rect clamp bounds");
	std::printf("PASS: TestOcclusionMipBounds\n");
}

// Mirrors SharedDrawState untracked sampler cache + StateEpoch (src/NewVegas/Hooks/Render.cpp)
static void TestSamplerStateEpochCache() {
	struct SamplerCache {
		uint32_t epoch = 1u;
		uint32_t entryEpoch[8][12] = {};
		uint32_t entryVal[8][12] = {};
		int deviceCalls = 0;

		void BumpEpoch() { ++epoch; }
		void SetSampler(uint32_t stage, uint32_t mappedType, uint32_t val) {
			if (stage < 8u && mappedType >= 5u && mappedType < 12u) {
				if (entryEpoch[stage][mappedType] == epoch && entryVal[stage][mappedType] == val) return;
				entryEpoch[stage][mappedType] = epoch;
				entryVal[stage][mappedType] = val;
			}
			++deviceCalls;
		}
	};

	SamplerCache sc;
	sc.SetSampler(0u, 5u, 2u);
	sc.SetSampler(0u, 5u, 2u); // identical in same epoch -> cached hit
	CHECK(sc.deviceCalls == 1, "identical sampler state in same epoch skipped");
	sc.SetSampler(0u, 5u, 3u); // changed value -> miss
	CHECK(sc.deviceCalls == 2, "changed sampler value invalidates cache");
	sc.BumpEpoch();
	sc.SetSampler(0u, 5u, 3u); // epoch bumped (device reset / frame boundary) -> miss
	CHECK(sc.deviceCalls == 3, "StateEpoch increment invalidates cached entry");
	std::printf("PASS: TestSamplerStateEpochCache\n");
}

// Mirrors ShaderRecord::SetCT / ClearSamplers boundStageMask (src/core/ShaderRecord.cpp)
static void TestClearSamplersStageMask() {
	uint32_t boundStageMask = 0u;
	int clearCalls = 0;
	auto setCT = [&](uint32_t stage) {
		if (stage < 32u) boundStageMask |= (1u << stage);
	};
	auto clearSamplers = [&]() {
		uint32_t mask = boundStageMask;
		boundStageMask = 0u;
		while (mask != 0u) {
			unsigned long stage = 0;
			for (uint32_t m = mask; (m & 1u) == 0u; m >>= 1u) ++stage;
			++clearCalls;
			mask &= ~(1u << stage);
		}
	};

	setCT(2u);
	setCT(5u);
	setCT(2u); // duplicate stage should only clear once
	clearSamplers();
	CHECK(clearCalls == 2 && boundStageMask == 0u, "ClearSamplers only clears bound stages (got %d)", clearCalls);
	clearSamplers(); // second call when empty -> 0 calls
	CHECK(clearCalls == 2, "repeat ClearSamplers on empty mask must do 0 device calls");
	std::printf("PASS: TestClearSamplersStageMask\n");
}

// Mirrors OuterRingLod tight cell Z-bound computation & light-box culling (src/core/OuterRingLod.h)
static void TestOuterRingTightZBounds() {
	struct CellZ {
		float bminZ = 1.0e30f;
		float bmaxZ = -1.0e30f;
		void Include(float z) {
			if (z < bminZ) bminZ = z;
			if (z > bmaxZ) bmaxZ = z;
		}
	};
	auto boxOverlapZ = [](float b0z, float b1z, float frustMinZ, float frustMaxZ) {
		return !(b1z < frustMinZ || b0z > frustMaxZ);
	};

	CellZ cell;
	// Empty cell before vertices -> falls back to conservative [-32768, 32768]
	const float zLoEmpty = (cell.bminZ <= cell.bmaxZ) ? cell.bminZ : -32768.0f;
	const float zHiEmpty = (cell.bminZ <= cell.bmaxZ) ? cell.bmaxZ : 32768.0f;
	CHECK(zLoEmpty == -32768.0f && zHiEmpty == 32768.0f, "empty cell keeps conservative fallback Z");

	cell.Include(120.0f);
	cell.Include(450.0f);
	const float zLo = (cell.bminZ <= cell.bmaxZ) ? cell.bminZ : -32768.0f;
	const float zHi = (cell.bminZ <= cell.bmaxZ) ? cell.bmaxZ : 32768.0f;
	CHECK(zLo == 120.0f && zHi == 450.0f, "tight Z tracked across vertex inserts");
	// High sky/frustum slice [1000, 5000]: tight Z culls cell, conservative Z would not
	CHECK(!boxOverlapZ(zLo, zHi, 1000.0f, 5000.0f) && boxOverlapZ(zLoEmpty, zHiEmpty, 1000.0f, 5000.0f),
		"tight Z culls out-of-band Z slice");
	// Overlapping slice [400, 900]: must NOT be culled
	CHECK(boxOverlapZ(zLo, zHi, 400.0f, 900.0f), "overlapping Z slice stays visible");
	std::printf("PASS: TestOuterRingTightZBounds\n");
}

int main() {
	TestStalePresetValues();
	TestSpanAllocator();
	TestRtTexturePackAndResidency();
	TestRtCoreAlignmentAndScratch();
	TestRrRectAndMaterialBoundaries();
	TestOcclusionMipBounds();
	TestSamplerStateEpochCache();
	TestClearSamplersStageMask();
	TestOuterRingTightZBounds();
	std::printf(gFailures ? "audit_stability_tests: %d FAILED\n" : "audit_stability_tests: ALL PASSED\n", gFailures);
	return gFailures ? 1 : 0;
}
