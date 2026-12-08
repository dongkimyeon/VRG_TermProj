#pragma once

// 2026-12-02 건물 외피(벽·지붕) 투과(소음 청취용). 옥타브 8개(63 Hz~8 kHz), 단위 dB·m·m².
// 사용자 결정(같은 날): 청취는 팬이 있는 장비만(랙·스파인 서버 팬, CRAH, 드라이쿨러). 칠러·펌프·CDU는 넣지 않는다.
//  - 실내 → 실외(ISO 12354-4의 단순형): 벽면 조각 음향 파워 Lw = Lp,in + Cd − R + 10 lg S, Cd = −6 dB(확산장).
//    조각은 바깥 반공간으로 내므로 점음원 전달(구면 발산)에 +3 dB.
//  - 실외 → 실내(ISO 12354-3 부속서 E의 단순형): Lp,in = Lp,ext − R + 10 lg(S / A), A = 실내 등가 흡음 면적.
//  - 벽 투과손실 R: ISO 717-1 공기음 기준 곡선 모양을 단일 수치 Rw에 맞춰 옥타브로 편 추정값. 기본 Rw 50 =
//    150 mm 콘크리트 패널(호주 NCC 2019 Spec F5.2 표). 개구부(문·환기구·루버)·측로 전달은 없다(추정, 실제보다 조용함).
#include "Simulation/Acoustics/NoiseOutdoorPropagation.h"

namespace VrgNoise
{
inline constexpr int32 EnvelopeOctaves = 8;
inline constexpr double DefaultEnvelopeRw = 50.0;
inline constexpr double EnvelopeDiffuseCd = -6.0;

// Octave sound reduction index [dB] for a single-number Rw (ISO 717-1 reference curve shape, 63 Hz and 8 kHz extrapolated).
VRG_TERMPROJ_API void EnvelopeReductionDb(double Rw, double (&OutDb)[EnvelopeOctaves]);
// 2026-12-08 (user: wall options): wall with an open part (louvres, door gaps, vents; R = 0 there). Composite by area
// (transmission coefficients add): tau = (1 - f) 10^(-R/10) + f. f = 0 gives EnvelopeReductionDb exactly.
VRG_TERMPROJ_API void EnvelopeCompositeReductionDb(double Rw, double OpenFraction, double (&OutDb)[EnvelopeOctaves]);
inline constexpr double MaxEnvelopeOpenFraction = 0.5;

// Wall/roof construction presets (single-number Rw). Index 0 is the default.
struct FEnvelopeWallPreset
{
	const TCHAR* Key;     // console name
	const TCHAR* Label;   // Korean label for logs/HUD
	double Rw = 0.0;
	bool bEstimate = true;
	const TCHAR* Short = TEXT("");   // button label (settings panel)
};
VRG_TERMPROJ_API int32 EnvelopeWallPresetCount();
VRG_TERMPROJ_API const FEnvelopeWallPreset& EnvelopeWallPreset(int32 Index);

// Spreads an A-weighted total over octaves with an unweighted relative shape; the A-weighted sum of Out equals TotalDbA.
VRG_TERMPROJ_API bool SplitAWeighted(double TotalDbA, const double (&ShapeDb)[EnvelopeOctaves], double (&OutDb)[EnvelopeOctaves]);
// A-weighted mean square [Pa^2] of unweighted octave pressure levels (bands at -inf are skipped).
VRG_TERMPROJ_API double OctavesToAPa2(const double (&LpDb)[EnvelopeOctaves]);
// Energy sum of two octave level sets into Accumulator (dB; -inf = empty).
VRG_TERMPROJ_API void AddOctaves(double (&AccumulatorDb)[EnvelopeOctaves], const double (&LevelDb)[EnvelopeOctaves]);
VRG_TERMPROJ_API void EmptyOctaves(double (&OutDb)[EnvelopeOctaves]);

struct FEnvelopePatch
{
	int32 Face = INDEX_NONE;          // 0..3 walls (-X, +X, -Y, +Y), 4 roof
	FVector CenterM = FVector::ZeroVector;
	FVector NormalM = FVector::ZeroVector; // outward
	double AreaM2 = 0.0;
	double HalfSizeM = 0.0;           // near-field clamp distance (half the patch diagonal)
};
// Walls and roof of an axis-aligned room box (the floor is on the ground), split into patches no larger than MaxPatchM.
VRG_TERMPROJ_API bool BuildEnvelopePatches(const FBox& RoomM, double MaxPatchM, TArray<FEnvelopePatch>& Out);

// Received octave levels of an octave source power through one outdoor path (same terms as OutdoorOctaveTransferDb).
VRG_TERMPROJ_API void OutdoorOctaveLp(const FOutdoorPathLoss& Path, const double (&LwDb)[EnvelopeOctaves], double ExtraDb, double (&OutDb)[EnvelopeOctaves]);
}
