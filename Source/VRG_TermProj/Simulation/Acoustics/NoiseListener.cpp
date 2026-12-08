#include "Simulation/Acoustics/NoiseListener.h"

#include <cmath>

namespace VrgNoise
{
TOptional<EListenerSound> ListenerSoundOf(EIndoorSourceKind Kind)
{
	switch (Kind)
	{
	case EIndoorSourceKind::Rack:
	case EIndoorSourceKind::Spine: return EListenerSound::ServerFan;   // small server fans in every slot
	case EIndoorSourceKind::Crah: return EListenerSound::Crah;
	default: return {};   // CDU: pumps, no fan - not played (user decision 2026-12-02)
	}
}

FListenerMix MixListener(TConstArrayView<FListenerPath> Paths, int32 MaxSpatialVoices)
{
	FListenerMix Mix;
	struct FGroup { int32 Group; EListenerSound Sound; FVector Weighted; double Direct; double SpeedWeighted; };
	TArray<FGroup> Groups;
	TMap<int32, int32> GroupIndex;
	constexpr int32 Sounds = int32(EListenerSound::Count);
	double Bed[Sounds] = {}, BedSpeed[Sounds] = {};
	for (const FListenerPath& Path : Paths)
	{
		if (!(Path.DirectPa2 >= 0.0) || !(Path.DiffusePa2 >= 0.0) || !FMath::IsFinite(Path.DirectPa2 + Path.DiffusePa2)) continue;
		const int32 S = FMath::Clamp(int32(Path.Sound), 0, Sounds - 1);
		const double Speed = FMath::IsFinite(Path.SpeedRatio) ? FMath::Max(0.0, Path.SpeedRatio) : 1.0;
		Mix.TotalPa2 += Path.DirectPa2 + Path.DiffusePa2;
		Bed[S] += Path.DiffusePa2;
		BedSpeed[S] += Path.DiffusePa2 * Speed;
		if (Path.DirectPa2 <= 0.0) continue;
		if (Path.Group == INDEX_NONE) { Bed[S] += Path.DirectPa2; BedSpeed[S] += Path.DirectPa2 * Speed; continue; }
		const int32* Found = GroupIndex.Find(Path.Group);
		FGroup& G = Found ? Groups[*Found]
			: Groups[GroupIndex.Add(Path.Group, Groups.Add({Path.Group, EListenerSound(S), FVector::ZeroVector, 0.0, 0.0}))];
		G.Weighted += Path.PositionM * Path.DirectPa2;
		G.Direct += Path.DirectPa2;
		G.SpeedWeighted += Path.DirectPa2 * Speed;
	}
	// Loudest first; ties by group id so the order never depends on the input order.
	Groups.Sort([](const FGroup& A, const FGroup& B) { return A.Direct != B.Direct ? A.Direct > B.Direct : A.Group < B.Group; });
	for (int32 I = 0; I < Groups.Num(); ++I)
	{
		const FGroup& G = Groups[I];
		if (I < FMath::Max(0, MaxSpatialVoices))
		{
			FListenerVoice& Voice = Mix.Voices.AddDefaulted_GetRef();
			Voice.Sound = G.Sound;
			Voice.Group = G.Group;
			Voice.PositionM = G.Weighted / G.Direct;
			Voice.MeanSquarePa2 = G.Direct;
			Voice.SpeedRatio = G.SpeedWeighted / G.Direct;
			Voice.bSpatial = true;
			Mix.SpatialPa2 += G.Direct;
		}
		else
		{
			Bed[int32(G.Sound)] += G.Direct;
			BedSpeed[int32(G.Sound)] += G.SpeedWeighted;
		}
	}
	for (int32 S = 0; S < Sounds; ++S)
		if (Bed[S] > 0.0)
		{
			FListenerVoice& Voice = Mix.Voices.AddDefaulted_GetRef();
			Voice.Sound = EListenerSound(S);
			Voice.MeanSquarePa2 = Bed[S];
			Voice.SpeedRatio = BedSpeed[S] / Bed[S];
		}
	double Db;
	if (Mix.TotalPa2 > 0.0 && TryLinearToDb(Mix.TotalPa2, EQuantity::SoundPressure, Db)) Mix.TotalDb = Db;
	return Mix;
}

double PlaybackRms(double MeanSquarePa2, double RefDb, double RefRms, double MaxRms, double Compression)
{
	double RefPa2;
	if (!(MeanSquarePa2 > 0.0) || !FMath::IsFinite(MeanSquarePa2) || !TryDbToLinear(RefDb, EQuantity::SoundPressure, RefPa2)) return 0.0;
	const double K = FMath::IsFinite(Compression) ? FMath::Clamp(Compression, .1, 1.0) : 1.0;
	const double Ratio = MeanSquarePa2 / RefPa2;
	// Below the reference the dB difference is scaled by K; at or above it the ratio is kept (then the cap limits it).
	const double Rms = RefRms * (Ratio < 1.0 ? std::pow(Ratio, .5 * K) : std::sqrt(Ratio));
	return FMath::IsFinite(Rms) ? FMath::Min(Rms, MaxRms) : 0.0;
}
}
