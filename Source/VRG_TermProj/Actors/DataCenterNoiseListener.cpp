// 2026-12-02 소음 청취(카메라 위치 재생): 청취점 한 점의 팬 소음을 계산 경로 그대로 모은다(재생 전용, 장부·리포트 불변).
// 방 안 = N4 실내(서버 팬·CRAH, CDU 제외) + 벽 너머 드라이쿨러(ISO 12354-3 단순형), 방 밖 = N3 실외 드라이쿨러 +
// 벽·지붕 너머 실내 팬(ISO 12354-4 단순형). 근거·한계는 Simulation/Acoustics/NoiseEnvelope.h, docs/기록/10_소음.md.
#include "Actors/DataCenterSimulationActor.h"
#include "Actors/AirFieldDebugActor.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Simulation/Air/UniformAirGrid.h"

#include <cmath>

using namespace VrgNoise;

namespace
{
	constexpr int32 DryCoolerGroupBase = 4000000;
	constexpr int32 EnvelopeGroupBase = 5000000;

	double DbToPa2(double Db)
	{
		double Pa2 = 0.0;
		return TryDbToLinear(Db, EQuantity::SoundPressure, Pa2) ? Pa2 : 0.0;
	}
}

void ADataCenterSimulationActor::SetNoiseEnvelopeRw(double Rw)
{
	if (FMath::IsFinite(Rw) && Rw >= 0.0 && Rw <= 100.0) NoiseEnvelopeRw = Rw;
}

void ADataCenterSimulationActor::SetNoiseEnvelopeOpenFraction(double Fraction)
{
	if (FMath::IsFinite(Fraction) && Fraction >= 0.0 && Fraction <= MaxEnvelopeOpenFraction) NoiseEnvelopeOpenFraction = Fraction;
}

bool ADataCenterSimulationActor::EvaluateNoiseListener(const FVector& PositionM, int32 MaxSpatialVoices, FListenerMix& Out) const
{
	Out = FListenerMix();
	if (!bIndoorNoisePrepared || !AirField || IndoorNoiseGeometry.CellZone.IsEmpty() || PositionM.ContainsNaN()) return false;
	TArray<FListenerPath> Paths;
	FListenerMix Counts;
	Counts.bPlantRunning = bOutdoorListenerPlant;
	double EnvelopePa2 = 0.0;
	if (!GetAirDomainBoundsM().IsInsideOrOn(PositionM))
	{
		Counts.bOutdoor = true;
		AddOutdoorListenerPaths(PositionM, Paths, Counts);
		EnvelopePa2 = AddEnvelopeOutwardPaths(PositionM, Paths);
	}
	else
	{
		const int32 Zone = IndoorNoiseGeometry.ZoneAt(AirField->GetSolver().GetGrid(), PositionM);
		if (Zone == INDEX_NONE) { Out = Counts; return true; }   // inside equipment or a wall: no field
		Counts.bInRoom = true;
		AddIndoorListenerPaths(PositionM, Zone, Paths, Counts);
		EnvelopePa2 = AddEnvelopeInwardPaths(Zone, Paths);
	}
	FListenerMix Mixed = MixListener(Paths, MaxSpatialVoices);
	Mixed.bInRoom = Counts.bInRoom;
	Mixed.bOutdoor = Counts.bOutdoor;
	Mixed.bPlantRunning = Counts.bPlantRunning;
	Mixed.Sources = Counts.Sources;
	Mixed.MissingSources = Counts.MissingSources;
	Mixed.BlockedDirectSources = Counts.BlockedDirectSources;
	Mixed.ClampedNearSources = Counts.ClampedNearSources;
	Mixed.EnvelopePa2 = EnvelopePa2;
	Out = MoveTemp(Mixed);
	return true;
}

void ADataCenterSimulationActor::AddIndoorListenerPaths(const FVector& PositionM, int32 Zone, TArray<FListenerPath>& Paths, FListenerMix& Counts) const
{
	const FUniformAirGrid& Grid = AirField->GetSolver().GetGrid();
	// Line of sight is re-traced only when the listener changes cell or the sources were rebuilt.
	const FVector InCells = (PositionM - IndoorNoiseGeometry.OriginM) / Grid.GetCellSizeM();
	const FIntVector Cell(FMath::FloorToInt32(InCells.X), FMath::FloorToInt32(InCells.Y), FMath::FloorToInt32(InCells.Z));
	if (Cell != ListenerCacheCell || ListenerCacheSources != IndoorSources.Num())
	{
		ListenerCacheCell = Cell;
		ListenerCacheSources = IndoorSources.Num();
		ListenerCacheDirect.SetNumZeroed(IndoorSources.Num());
		for (int32 S = 0; S < IndoorSources.Num(); ++S)
			ListenerCacheDirect[S] = IndoorSources[S].Zone == Zone && IndoorNoiseGeometry.HasDirectPath(Grid, IndoorSources[S].PositionM, PositionM);
	}
	Paths.Reserve(Paths.Num() + IndoorSources.Num());
	for (int32 S = 0; S < IndoorSources.Num(); ++S)
	{
		const FIndoorSourceLevel& Source = IndoorSources[S];
		const FLevel& Power = Source.Power;
		const TOptional<EListenerSound> Sound = ListenerSoundOf(Source.Kind);
		if (!Sound.IsSet() || Source.Zone != Zone || Power.State == ELevelState::Silent) continue;   // fans only
		if (!ListenerCacheDirect[S]) ++Counts.BlockedDirectSources;
		const int32 DiffuseSet = Source.Kind == EIndoorSourceKind::Crah ? 1 : 0;
		const TOptional<double> Diffuse = IndoorZoneDiffuse[DiffuseSet].IsValidIndex(Zone) ? IndoorZoneDiffuse[DiffuseSet][Zone] : TOptional<double>();
		if (!Power.Db.IsSet() || !Diffuse.IsSet() || Power.Quantity != EQuantity::SoundPower || Power.Weighting != EWeighting::A)
		{
			++Counts.MissingSources;
			continue;
		}
		FListenerPath& Path = Paths.AddDefaulted_GetRef();
		const int32 Unit = Source.Kind == EIndoorSourceKind::Crah ? S : IndoorSourceBindings[S].Index;
		Path.Group = int32(Source.Kind) * 1000000 + Unit;
		Path.Sound = *Sound;
		Path.SpeedRatio = Source.SpeedRatio;
		Path.PositionM = Source.PositionM;
		// Same terms as an N4 receiver (diffuse 4/R + direct 1/(4 pi r^2)).
		if (*Diffuse > 0.0) Path.DiffusePa2 = DbToPa2(*Power.Db + 10.0 * std::log10(*Diffuse));
		if (ListenerCacheDirect[S])
		{
			double DistanceM = FVector::Distance(Source.PositionM, PositionM);
			if (DistanceM < IndoorSourceBindings[S].MinDistanceM) { DistanceM = IndoorSourceBindings[S].MinDistanceM; ++Counts.ClampedNearSources; }
			Path.DirectPa2 = DbToPa2(*Power.Db + 10.0 * std::log10(IndoorDirectGain(DistanceM)));
		}
		++Counts.Sources;
	}
}

void ADataCenterSimulationActor::AddOutdoorListenerPaths(const FVector& PositionM, TArray<FListenerPath>& Paths, FListenerMix& Counts) const
{
	if (!bOutdoorListenerPlant || OutdoorListenerPowers.Num() != OutdoorNoiseSources.Num()) return;   // drycoolers not modelled
	const auto Air = OutdoorAir(Plant.GetThermalSpec().AmbientK, OutdoorNoiseEnvironment.RelativeHumidity, OutdoorNoiseEnvironment.PressurePa);
	if (!Air.IsSet()) return;
	static const FSourceProfile EstimatedBands = Liebert940EstimatedOctaves();
	for (int32 S = 0; S < OutdoorNoiseSources.Num(); ++S)
	{
		const FOutdoorNoiseSource& Source = OutdoorNoiseSources[S];
		const FLevel& Power = OutdoorListenerPowers[S];
		if (Power.State == ELevelState::Silent) continue;
		if (!Power.Db.IsSet()) { ++Counts.MissingSources; continue; }
		// Same path terms as a boundary receiver. Inside the point-source radius the listener is moved out to that
		// radius along the same direction (audio only, counted), instead of dropping the unit.
		FVector Receiver = PositionM;
		const FVector Offset = PositionM - Source.CenterM;
		if (Offset.Size() < Source.MinDistanceM)
		{
			Receiver = Source.CenterM + (Offset.IsNearlyZero() ? FVector::UpVector : Offset.GetSafeNormal()) * Source.MinDistanceM;
			++Counts.ClampedNearSources;
		}
		const auto Loss = OutdoorPath(Source.CenterM, Receiver, OutdoorNoiseEnvironment, *Air);
		const auto Transfer = Loss.IsSet() ? OutdoorOctaveTransferDb(*Loss, EstimatedBands) : TOptional<double>();
		if (!Transfer.IsSet()) { ++Counts.MissingSources; continue; }
		if (Loss->BlockingScreens > 0) ++Counts.BlockedDirectSources;
		FListenerPath& Path = Paths.AddDefaulted_GetRef();
		Path.Group = DryCoolerGroupBase + S;
		Path.Sound = EListenerSound::DryCooler;
		Path.PositionM = Source.CenterM;
		Path.DirectPa2 = DbToPa2(*Power.Db + *Transfer);
		Path.SpeedRatio = OutdoorListenerSpeeds.IsValidIndex(S) ? OutdoorListenerSpeeds[S] : 1.0;
		++Counts.Sources;
	}
}

bool ADataCenterSimulationActor::IndoorZoneOctaves(int32 Zone, double (&LpDb)[EnvelopeOctaves]) const
{
	EmptyOctaves(LpDb);
	if (!IndoorNoiseZones.IsValidIndex(Zone)) return false;
	double Gain[EnvelopeOctaves];
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		const TOptional<double> G = IndoorDiffuseGainBand(IndoorNoiseZones[Zone], IndoorNoiseAbsorption, Band);
		Gain[Band] = G.IsSet() && *G > 0.0 ? 10.0 * std::log10(*G) : -TNumericLimits<double>::Max();
	}
	bool bAny = false;
	for (const FIndoorSourceLevel& Source : IndoorSources)
	{
		const TOptional<EListenerSound> Sound = ListenerSoundOf(Source.Kind);
		if (!Sound.IsSet() || Source.Zone != Zone || !Source.Power.Db.IsSet()) continue;
		double Lw[EnvelopeOctaves], Lp[EnvelopeOctaves];
		if (!SplitAWeighted(*Source.Power.Db, TimbreFor(*Sound).OctaveDb, Lw)) continue;
		for (int32 Band = 0; Band < EnvelopeOctaves; ++Band) Lp[Band] = Lw[Band] + Gain[Band];
		AddOctaves(LpDb, Lp);
		bAny = true;
	}
	return bAny;
}

double ADataCenterSimulationActor::AddEnvelopeOutwardPaths(const FVector& PositionM, TArray<FListenerPath>& Paths) const
{
	// The reverberant level of the main hall (largest air region) drives every wall and roof patch.
	int32 Main = INDEX_NONE;
	for (int32 Z = 0; Z < IndoorNoiseZones.Num(); ++Z)
		if (Main == INDEX_NONE || IndoorNoiseZones[Z].SurfaceM2 > IndoorNoiseZones[Main].SurfaceM2) Main = Z;
	double LpIn[EnvelopeOctaves];
	if (Main == INDEX_NONE || !IndoorZoneOctaves(Main, LpIn)) return 0.0;
	const auto Air = OutdoorAir(Plant.GetThermalSpec().AmbientK, OutdoorNoiseEnvironment.RelativeHumidity, OutdoorNoiseEnvironment.PressurePa);
	if (!Air.IsSet()) return 0.0;
	double R[EnvelopeOctaves];
	EnvelopeCompositeReductionDb(NoiseEnvelopeRw, NoiseEnvelopeOpenFraction, R);
	double Total = 0.0;
	for (const FEnvelopePatch& Patch : EnvelopePatches)
	{
		const FVector Offset = PositionM - Patch.CenterM;
		if (FVector::DotProduct(Offset, Patch.NormalM) <= 0.0) continue;   // behind this face: the building is in the way
		double Lw[EnvelopeOctaves], Lp[EnvelopeOctaves];
		for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
			Lw[Band] = LpIn[Band] + EnvelopeDiffuseCd - R[Band] + 10.0 * std::log10(Patch.AreaM2);
		FVector Receiver = PositionM;
		if (Offset.Size() < Patch.HalfSizeM) Receiver = Patch.CenterM + Offset.GetSafeNormal() * Patch.HalfSizeM;   // near the wall
		const auto Loss = OutdoorPath(Patch.CenterM, Receiver, OutdoorNoiseEnvironment, *Air);
		if (!Loss.IsSet()) continue;
		OutdoorOctaveLp(*Loss, Lw, 3.0103, Lp);   // radiation into the outer half space
		const double Pa2 = OctavesToAPa2(Lp);
		if (!(Pa2 > 0.0)) continue;
		FListenerPath& Path = Paths.AddDefaulted_GetRef();
		Path.Group = EnvelopeGroupBase + Patch.Face;
		Path.Sound = EListenerSound::Envelope;
		Path.PositionM = Patch.CenterM;
		Path.DirectPa2 = Pa2;
		Total += Pa2;
	}
	return Total;
}

double ADataCenterSimulationActor::AddEnvelopeInwardPaths(int32 Zone, TArray<FListenerPath>& Paths) const
{
	if (!bOutdoorListenerPlant || OutdoorListenerPowers.Num() != OutdoorNoiseSources.Num() || !IndoorNoiseZones.IsValidIndex(Zone)) return 0.0;
	const auto Air = OutdoorAir(Plant.GetThermalSpec().AmbientK, OutdoorNoiseEnvironment.RelativeHumidity, OutdoorNoiseEnvironment.PressurePa);
	if (!Air.IsSet()) return 0.0;
	double R[EnvelopeOctaves], AreaDb[EnvelopeOctaves], LpIn[EnvelopeOctaves];
	EnvelopeCompositeReductionDb(NoiseEnvelopeRw, NoiseEnvelopeOpenFraction, R);
	for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
	{
		const TOptional<double> A = IndoorAbsorptionAreaM2(IndoorNoiseZones[Zone], IndoorNoiseAbsorption, Band);
		if (!A.IsSet() || !(*A > 0.0)) return 0.0;
		AreaDb[Band] = 10.0 * std::log10(*A);
	}
	EmptyOctaves(LpIn);
	for (int32 S = 0; S < OutdoorNoiseSources.Num(); ++S)
	{
		const FLevel& Power = OutdoorListenerPowers[S];
		double Lw[EnvelopeOctaves];
		if (!Power.Db.IsSet() || !SplitAWeighted(*Power.Db, TimbreFor(EListenerSound::DryCooler).OctaveDb, Lw)) continue;
		const FVector& SourceM = OutdoorNoiseSources[S].CenterM;
		for (const FEnvelopePatch& Patch : EnvelopePatches)
		{
			if (FVector::DotProduct(SourceM - Patch.CenterM, Patch.NormalM) <= 0.0) continue;   // the face looks away
			const auto Loss = OutdoorPath(SourceM, Patch.CenterM, OutdoorNoiseEnvironment, *Air);
			if (!Loss.IsSet()) continue;
			double Outside[EnvelopeOctaves], Inside[EnvelopeOctaves];
			OutdoorOctaveLp(*Loss, Lw, 0.0, Outside);
			for (int32 Band = 0; Band < EnvelopeOctaves; ++Band)
				Inside[Band] = Outside[Band] - R[Band] + 10.0 * std::log10(Patch.AreaM2) - AreaDb[Band];
			AddOctaves(LpIn, Inside);
		}
	}
	const double Pa2 = OctavesToAPa2(LpIn);
	if (!(Pa2 > 0.0)) return 0.0;
	FListenerPath& Path = Paths.AddDefaulted_GetRef();   // diffuse inside: a non-directional bed
	Path.Sound = EListenerSound::Envelope;
	Path.DiffusePa2 = Pa2;
	return Pa2;
}

namespace
{
	FAutoConsoleCommandWithWorldAndArgs GNoiseWallRw(TEXT("vrg.Noise.Audio.WallRw"),
		TEXT("Wall and roof Rw [dB] for listening through the building (default 50 = 150 mm concrete panel)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World || Args.Num() != 1) return;
			for (TActorIterator<ADataCenterSimulationActor> It(World); It; ++It)
			{
				It->SetNoiseEnvelopeRw(FCString::Atod(*Args[0]));
				UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] wall Rw %.1f dB"), It->GetNoiseEnvelopeRw());
			}
		}));

	void ReportWall(const ADataCenterSimulationActor& Sim, const TCHAR* Label)
	{
		double R[EnvelopeOctaves];
		EnvelopeCompositeReductionDb(Sim.GetNoiseEnvelopeRw(), Sim.GetNoiseEnvelopeOpenFraction(), R);
		const FString Text = FString::Printf(TEXT("벽·지붕: %s (Rw %.0f dB), 열린 부분 %.1f%% -> 1 kHz 차음 %.1f dB"),
			Label, Sim.GetNoiseEnvelopeRw(), 100.0 * Sim.GetNoiseEnvelopeOpenFraction(), R[4]);
		UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] %s"), *Text);
		if (GEngine) GEngine->AddOnScreenDebugMessage(-1, 6.f, FColor::Cyan, Text);
	}

	// 2026-12-08 (user: "벽 옵션도 여러 개"): wall/roof construction presets and the open part, for listening outside.
	FAutoConsoleCommandWithWorldAndArgs GNoiseWall(TEXT("vrg.Noise.Wall"),
		TEXT("Wall/roof construction for hearing the room outside: vrg.Noise.Wall <0..4 | concrete|block|drywall|glass|panel | list>. "
			"0 concrete 150 mm Rw 50 (default), 1 block Rw 45, 2 drywall Rw 40, 3 glass Rw 33, 4 sandwich panel Rw 25 (1-4 ESTIMATE)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World) return;
			if (Args.Num() != 1 || Args[0] == TEXT("list"))
			{
				for (int32 I = 0; I < EnvelopeWallPresetCount(); ++I)
				{
					const FEnvelopeWallPreset& P = EnvelopeWallPreset(I);
					UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] wall %d %s: %s Rw %.0f dB%s"), I, P.Key, P.Label, P.Rw, P.bEstimate ? TEXT(" (추정)") : TEXT(""));
				}
				return;
			}
			int32 Index = INDEX_NONE;
			if (Args[0].IsNumeric()) Index = FCString::Atoi(*Args[0]);
			else for (int32 I = 0; I < EnvelopeWallPresetCount(); ++I) if (Args[0] == EnvelopeWallPreset(I).Key) Index = I;
			if (Index < 0 || Index >= EnvelopeWallPresetCount()) { UE_LOG(LogTemp, Warning, TEXT("[NoiseAudio] unknown wall '%s' (vrg.Noise.Wall list)"), *Args[0]); return; }
			const FEnvelopeWallPreset& Preset = EnvelopeWallPreset(Index);
			for (TActorIterator<ADataCenterSimulationActor> It(World); It; ++It)
			{
				It->SetNoiseEnvelopeRw(Preset.Rw);
				ReportWall(**It, Preset.Label);
			}
		}));

	FAutoConsoleCommandWithWorldAndArgs GNoiseWallOpen(TEXT("vrg.Noise.WallOpen"),
		TEXT("Open part of the walls and roof in percent (louvres, door gaps, vents; 0..50, default 0): vrg.Noise.WallOpen <%>."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World || Args.Num() != 1) return;
			const double Percent = FCString::Atod(*Args[0]);
			for (TActorIterator<ADataCenterSimulationActor> It(World); It; ++It)
			{
				It->SetNoiseEnvelopeOpenFraction(Percent / 100.0);
				ReportWall(**It, TEXT("현재 재질"));
			}
		}));
}
