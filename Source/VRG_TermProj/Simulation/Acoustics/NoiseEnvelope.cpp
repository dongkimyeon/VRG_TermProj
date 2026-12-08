#include "Simulation/Acoustics/NoiseEnvelope.h"

#include <cmath>
#include <limits>

namespace VrgNoise
{
namespace
{
	constexpr double EnvelopeHz[EnvelopeOctaves] = {63, 125, 250, 500, 1000, 2000, 4000, 8000};
	constexpr double NegInf = -std::numeric_limits<double>::infinity();
}

void EnvelopeReductionDb(double Rw, double (&OutDb)[EnvelopeOctaves])
{
	// ISO 717-1 airborne reference curve (value 52 at 500 Hz), octave means of the one-third-octave values
	// (125: 33/36/39, 250: 42/45/48, 500: 51/52/53, 1k: 54/55/56, 2k: 56, 4k: 56 [3150 Hz held]).
	// 63 Hz continues the 9 dB/octave low-frequency slope and 8 kHz holds the top value (both extrapolated, ESTIMATE).
	constexpr double Reference[EnvelopeOctaves] = {27, 36, 45, 52, 55, 56, 56, 56};
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band) OutDb[Band] = Reference[Band] + (Rw - 52.0);
}

void EnvelopeCompositeReductionDb(double Rw, double OpenFraction, double (&OutDb)[EnvelopeOctaves])
{
	EnvelopeReductionDb(Rw, OutDb);
	const double F = FMath::Clamp(std::isfinite(OpenFraction) ? OpenFraction : 0.0, 0.0, MaxEnvelopeOpenFraction);
	if (F <= 0.0) return;
	for (double& R : OutDb) R = -10.0 * std::log10((1.0 - F) * std::pow(10.0, -R / 10.0) + F);
}

namespace
{
	// Rw values: concrete 150 mm from the Australian NCC 2019 Spec F5.2 table (as before). The others are typical
	// published ranges for the construction type, picked as one number each - ESTIMATE, not a specific product.
	const FEnvelopeWallPreset WallPresets[] = {
		{TEXT("concrete"), TEXT("콘크리트 150 mm"), 50.0, false, TEXT("콘크리트")},
		{TEXT("block"), TEXT("콘크리트 블록 190 mm"), 45.0, true, TEXT("블록")},
		{TEXT("drywall"), TEXT("경량 철골 + 석고보드 2겹·흡음재"), 40.0, true, TEXT("석고보드")},
		{TEXT("glass"), TEXT("복층 유리 커튼월"), 33.0, true, TEXT("유리")},
		{TEXT("panel"), TEXT("단열 샌드위치 패널 100 mm"), 25.0, true, TEXT("패널")},
	};
}

int32 EnvelopeWallPresetCount() { return UE_ARRAY_COUNT(WallPresets); }

const FEnvelopeWallPreset& EnvelopeWallPreset(int32 Index)
{
	return WallPresets[FMath::Clamp(Index, 0, EnvelopeWallPresetCount() - 1)];
}

void EmptyOctaves(double (&OutDb)[EnvelopeOctaves])
{
	for (double& Db : OutDb) Db = NegInf;
}

bool SplitAWeighted(double TotalDbA, const double (&ShapeDb)[EnvelopeOctaves], double (&OutDb)[EnvelopeOctaves])
{
	if (!std::isfinite(TotalDbA)) return false;
	double Sum = 0.0;
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		double A = 0.0;
		TryOctaveACorrection(EnvelopeHz[Band], A);
		Sum += std::pow(10.0, (ShapeDb[Band] + A) / 10.0);
	}
	if (!(Sum > 0.0) || !std::isfinite(Sum)) return false;
	const double Offset = TotalDbA - 10.0 * std::log10(Sum);
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band) OutDb[Band] = ShapeDb[Band] + Offset;
	return true;
}

double OctavesToAPa2(const double (&LpDb)[EnvelopeOctaves])
{
	double Sum = 0.0;
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		if (!std::isfinite(LpDb[Band])) continue;
		double A = 0.0, Pa2 = 0.0;
		TryOctaveACorrection(EnvelopeHz[Band], A);
		if (TryDbToLinear(LpDb[Band] + A, EQuantity::SoundPressure, Pa2)) Sum += Pa2;
	}
	return Sum;
}

void AddOctaves(double (&AccumulatorDb)[EnvelopeOctaves], const double (&LevelDb)[EnvelopeOctaves])
{
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		const double A = AccumulatorDb[Band], B = LevelDb[Band];
		if (!std::isfinite(B)) continue;
		if (!std::isfinite(A)) { AccumulatorDb[Band] = B; continue; }
		const double Max = FMath::Max(A, B);
		AccumulatorDb[Band] = Max + 10.0 * std::log10(std::pow(10.0, (A - Max) / 10.0) + std::pow(10.0, (B - Max) / 10.0));
	}
}

bool BuildEnvelopePatches(const FBox& RoomM, double MaxPatchM, TArray<FEnvelopePatch>& Out)
{
	Out.Reset();
	if (!RoomM.IsValid || RoomM.Min.ContainsNaN() || RoomM.Max.ContainsNaN() || !(MaxPatchM > 0.0)) return false;
	const FVector Size = RoomM.GetSize();
	if (!(Size.X > 0.0 && Size.Y > 0.0 && Size.Z > 0.0)) return false;
	// Face: fixed axis, sign, the two in-plane axes.
	struct FFace { int32 Axis; double Sign; int32 U; int32 V; };
	const FFace Faces[5] = {{0, -1, 1, 2}, {0, 1, 1, 2}, {1, -1, 0, 2}, {1, 1, 0, 2}, {2, 1, 0, 1}};
	for (int32 F = 0; F < 5; ++F)
	{
		const FFace& Face = Faces[F];
		const int32 Nu = FMath::Max(1, int32(std::ceil(Size[Face.U] / MaxPatchM)));
		const int32 Nv = FMath::Max(1, int32(std::ceil(Size[Face.V] / MaxPatchM)));
		const double Du = Size[Face.U] / Nu, Dv = Size[Face.V] / Nv;
		for (int32 I = 0; I < Nu; ++I)
			for (int32 J = 0; J < Nv; ++J)
			{
				FEnvelopePatch& Patch = Out.AddDefaulted_GetRef();
				Patch.Face = F;
				Patch.CenterM[Face.Axis] = Face.Sign > 0 ? RoomM.Max[Face.Axis] : RoomM.Min[Face.Axis];
				Patch.CenterM[Face.U] = RoomM.Min[Face.U] + (I + .5) * Du;
				Patch.CenterM[Face.V] = RoomM.Min[Face.V] + (J + .5) * Dv;
				Patch.NormalM[Face.Axis] = Face.Sign;
				Patch.AreaM2 = Du * Dv;
				Patch.HalfSizeM = .5 * std::sqrt(Du * Du + Dv * Dv);
			}
	}
	return true;
}

void OutdoorOctaveLp(const FOutdoorPathLoss& Path, const double (&LwDb)[EnvelopeOctaves], double ExtraDb, double (&OutDb)[EnvelopeOctaves])
{
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		const auto& Loss = Path.Bands[Band];
		OutDb[Band] = std::isfinite(LwDb[Band])
			? LwDb[Band] + ExtraDb - Path.DivergenceDb - Loss.AtmosphereDb - Loss.GroundDb - Loss.BarrierDb + Loss.ReflectionGainDb
			: NegInf;
	}
}
}
