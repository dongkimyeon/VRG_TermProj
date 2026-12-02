#include "Simulation/Acoustics/NoiseListener.h"

#include <cmath>

namespace VrgNoise
{
FListenerMix MixListener(TConstArrayView<FListenerPath> Paths, int32 MaxSpatialVoices)
{
	FListenerMix Mix;
	struct FGroup { int32 Group; EIndoorSourceKind Kind; FVector Weighted; double Direct; };
	TArray<FGroup> Groups;
	TMap<int32, int32> GroupIndex;
	constexpr int32 Kinds = 4;
	double Bed[Kinds] = {};
	for (const FListenerPath& Path : Paths)
	{
		if (!(Path.DirectPa2 >= 0.0) || !(Path.DiffusePa2 >= 0.0) || !FMath::IsFinite(Path.DirectPa2 + Path.DiffusePa2)) continue;
		Mix.TotalPa2 += Path.DirectPa2 + Path.DiffusePa2;
		Bed[int32(Path.Kind)] += Path.DiffusePa2;
		if (Path.DirectPa2 <= 0.0) continue;
		if (Path.Group == INDEX_NONE) { Bed[int32(Path.Kind)] += Path.DirectPa2; continue; }
		const int32* Found = GroupIndex.Find(Path.Group);
		FGroup& G = Found ? Groups[*Found] : Groups[GroupIndex.Add(Path.Group, Groups.Add({Path.Group, Path.Kind, FVector::ZeroVector, 0.0}))];
		G.Weighted += Path.PositionM * Path.DirectPa2;
		G.Direct += Path.DirectPa2;
	}
	// Loudest first; ties by group id so the order never depends on the input order.
	Groups.Sort([](const FGroup& A, const FGroup& B) { return A.Direct != B.Direct ? A.Direct > B.Direct : A.Group < B.Group; });
	for (int32 I = 0; I < Groups.Num(); ++I)
	{
		const FGroup& G = Groups[I];
		if (I < FMath::Max(0, MaxSpatialVoices))
		{
			FListenerVoice& Voice = Mix.Voices.AddDefaulted_GetRef();
			Voice.Kind = G.Kind;
			Voice.Group = G.Group;
			Voice.PositionM = G.Weighted / G.Direct;
			Voice.MeanSquarePa2 = G.Direct;
			Voice.bSpatial = true;
			Mix.SpatialPa2 += G.Direct;
		}
		else Bed[int32(G.Kind)] += G.Direct;
	}
	for (int32 Kind = 0; Kind < Kinds; ++Kind)
		if (Bed[Kind] > 0.0)
		{
			FListenerVoice& Voice = Mix.Voices.AddDefaulted_GetRef();
			Voice.Kind = EIndoorSourceKind(Kind);
			Voice.MeanSquarePa2 = Bed[Kind];
		}
	double Db;
	if (Mix.TotalPa2 > 0.0 && TryLinearToDb(Mix.TotalPa2, EQuantity::SoundPressure, Db)) Mix.TotalDb = Db;
	return Mix;
}

double PlaybackRms(double MeanSquarePa2, double RefDb, double RefRms, double MaxRms)
{
	double RefPa2;
	if (!(MeanSquarePa2 > 0.0) || !FMath::IsFinite(MeanSquarePa2) || !TryDbToLinear(RefDb, EQuantity::SoundPressure, RefPa2)) return 0.0;
	const double Rms = RefRms * std::sqrt(MeanSquarePa2 / RefPa2);
	return FMath::IsFinite(Rms) ? FMath::Min(Rms, MaxRms) : 0.0;
}
}
