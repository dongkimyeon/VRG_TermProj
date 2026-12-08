#include "Misc/AutomationTest.h"
#include "Simulation/Acoustics/NoiseListener.h"
#include "Simulation/Acoustics/NoiseSynth.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Actors/AirFieldDebugActor.h"
#include "Actors/CoolingDistributionUnitActor.h"
#include "Actors/DataCenterRoomActor.h"
#include "Actors/DataCenterSimulationActor.h"
#include "Actors/PlantEquipmentActor.h"
#include "Actors/RackThermalActor.h"
#include "Actors/SpineCabinetActor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Simulation/Air/RoomAirDomain.h"
#include "Visualization/GjRackLayout.h"

#include "Algo/Reverse.h"

#include <cmath>
#include <limits>

// 2026-12-02 소음 청취(공간음향 재생) 검증: 배분의 에너지 보존, 재생 크기 변환, 합성 소리 정규화,
// 실제 월드에서 청취점 LpA = 같은 점 N4 수신점 LpA.
namespace
{
	constexpr EAutomationTestFlags ListenerTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter;

	double SumVoices(const VrgNoise::FListenerMix& Mix)
	{
		double Sum = 0.0;
		for (const auto& Voice : Mix.Voices) Sum += Voice.MeanSquarePa2;
		return Sum;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNoiseListenerMixTest, "VRG.Noise.Listener.Mix", ListenerTestFlags)
bool FNoiseListenerMixTest::RunTest(const FString& Parameters)
{
	using namespace VrgNoise;
	TArray<FListenerPath> Paths;
	// Group 1: two slots of one rack (direct 4e-2 + 2e-2 Pa^2), group 2 louder CRAH, group 3 quiet rack, one blocked CDU.
	Paths.Add({1, EListenerSound::ServerFan, FVector(0, 0, 1), 4e-2, 1e-2});
	Paths.Add({1, EListenerSound::ServerFan, FVector(0, 0, 2), 2e-2, 1e-2});
	Paths.Add({2, EListenerSound::Crah, FVector(5, 0, 1), 9e-2, 3e-2});
	Paths.Add({3, EListenerSound::ServerFan, FVector(9, 0, 1), 1e-3, 1e-2});
	Paths.Add({4, EListenerSound::DryCooler, FVector(2, 2, 1), 0.0, 5e-3});
	const double Total = 4e-2 + 1e-2 + 2e-2 + 1e-2 + 9e-2 + 3e-2 + 1e-3 + 1e-2 + 5e-3;

	const FListenerMix Two = MixListener(Paths, 2);
	double MaxRelative = FMath::Abs(SumVoices(Two) - Total) / Total;
	TestTrue(TEXT("two loudest groups are spatial, loudest first"), Two.Voices.Num() >= 2 && Two.Voices[0].bSpatial && Two.Voices[0].Group == 2
		&& Two.Voices[1].bSpatial && Two.Voices[1].Group == 1);
	const FVector Centre = Two.Voices.Num() >= 2 ? Two.Voices[1].PositionM : FVector::ZeroVector;
	const double CentreErrorM = FVector::Distance(Centre, FVector(0, 0, (4e-2 * 1 + 2e-2 * 2) / 6e-2));
	TestTrue(TEXT("spatial voice sits at the direct-energy centre of its group"), CentreErrorM < 1e-12);
	TestTrue(TEXT("bed holds one voice per kind with energy (server fan, crah, drycooler)"),
		Two.Voices.FilterByPredicate([](const FListenerVoice& V) { return !V.bSpatial; }).Num() == 3);

	const FListenerMix None = MixListener(Paths, 0);
	const FListenerMix Many = MixListener(Paths, 16);
	MaxRelative = FMath::Max(MaxRelative, FMath::Abs(SumVoices(None) - Total) / Total);
	MaxRelative = FMath::Max(MaxRelative, FMath::Abs(SumVoices(Many) - Total) / Total);
	TestTrue(TEXT("no spatial voices puts everything in the bed"), None.SpatialPa2 == 0.0 && !None.Voices.ContainsByPredicate([](const FListenerVoice& V) { return V.bSpatial; }));
	TestTrue(TEXT("blocked source never becomes a spatial voice"), !Many.Voices.ContainsByPredicate([](const FListenerVoice& V) { return V.bSpatial && V.Group == 4; }));
	double TotalDb = 0.0;
	TryLinearToDb(Total, EQuantity::SoundPressure, TotalDb);
	const double DbError = Two.TotalDb.IsSet() ? FMath::Abs(*Two.TotalDb - TotalDb) : 1.0;

	TArray<FListenerPath> Reversed = Paths;
	Algo::Reverse(Reversed);
	const FListenerMix Back = MixListener(Reversed, 2);
	TestTrue(TEXT("voice order does not depend on input order"), Back.Voices.Num() == Two.Voices.Num() && Back.Voices[0].Group == 2 && Back.Voices[1].Group == 1);
	const TArray<FListenerPath> Empty;
	TArray<FListenerPath> Invalid;
	Invalid.Add({1, EListenerSound::ServerFan, FVector::ZeroVector, -1.0, 0.0});
	Invalid.Add({2, EListenerSound::ServerFan, FVector::ZeroVector, 1.0, std::numeric_limits<double>::quiet_NaN()});
	TestTrue(TEXT("empty and invalid paths are silent"), !MixListener(Empty, 4).TotalDb.IsSet() && MixListener(Invalid, 4).TotalPa2 == 0.0);

	// Playback level: RefDb plays at .25 RMS, 6.0206 dB less at half, clamped at .7.
	double RefPa2 = 0.0;
	TryDbToLinear(100.0, EQuantity::SoundPressure, RefPa2);
	const double RefError = FMath::Abs(PlaybackRms(RefPa2, 100.0) - .25);
	const double HalfError = FMath::Abs(PlaybackRms(RefPa2 * .25, 100.0) - .125);
	TestTrue(TEXT("loud levels are limited, silence is zero"), PlaybackRms(RefPa2 * 100.0, 100.0) == .3 && PlaybackRms(0.0, 100.0) == 0.0);
	AddInfo(FString::Printf(TEXT("Listener mix: energy relative %.3e, LpA %.3e dB, centre %.3e m, playback %.3e / %.3e"),
		MaxRelative, DbError, CentreErrorM, RefError, HalfError));
	TestTrue(TEXT("energy, dB and playback mapping meet measured bounds"), MaxRelative < 1e-14 && DbError < 1e-12 && RefError < 1e-15 && HalfError < 1e-15);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNoiseListenerSynthTest, "VRG.Noise.Listener.Synth", ListenerTestFlags)
bool FNoiseListenerSynthTest::RunTest(const FString& Parameters)
{
	using namespace VrgNoise;
	constexpr double Rate = 48000.0;
	double WorstRmsError = 0.0, WorstPeak = 0.0;
	for (const EListenerSound Kind : {EListenerSound::ServerFan, EListenerSound::Crah, EListenerSound::DryCooler, EListenerSound::Envelope})
	{
		FNoiseVoiceSynth Synth;
		Synth.Init(Kind, Rate, 12345u);
		TArray<float> Buffer;
		Buffer.SetNumZeroed(int32(Rate * 2.0));
		Synth.Generate(Buffer.GetData(), Buffer.Num(), .25);
		double Sum = 0.0, Peak = 0.0;
		const int32 Skip = int32(Rate * .5);   // ramp and filter start-up
		for (int32 I = Skip; I < Buffer.Num(); ++I) { Sum += double(Buffer[I]) * Buffer[I]; Peak = FMath::Max(Peak, double(FMath::Abs(Buffer[I]))); }
		const double Rms = std::sqrt(Sum / (Buffer.Num() - Skip));
		WorstRmsError = FMath::Max(WorstRmsError, FMath::Abs(Rms / .25 - 1.0));
		WorstPeak = FMath::Max(WorstPeak, Peak);
		TestTrue(TEXT("first sample starts from silence (ramp)"), FMath::Abs(Buffer[0]) < .01f);

		FNoiseVoiceSynth Again;
		Again.Init(Kind, Rate, 12345u);
		TArray<float> Second;
		Second.SetNumZeroed(Buffer.Num());
		Again.Generate(Second.GetData(), Second.Num(), .25);
		TestTrue(TEXT("same seed gives the same samples"), FMemory::Memcmp(Buffer.GetData(), Second.GetData(), Buffer.Num() * sizeof(float)) == 0);

		Synth.Generate(Buffer.GetData(), Buffer.Num(), 0.0);
		TestTrue(TEXT("target zero fades to silence"), Synth.CurrentRms() == 0.0 && Buffer.Last() == 0.f);
	}
	AddInfo(FString::Printf(TEXT("Listener synth: worst RMS error %.4f (relative), worst crest factor %.2f"), WorstRmsError, WorstPeak / .25));
	// Crest factor bound: at the playback limit (.3 RMS) a peak stays near full scale.
	TestTrue(TEXT("unit-RMS generator within 5% over 1.5 s, crest factor below 4.5"), WorstRmsError < .05 && WorstPeak / .25 < 4.5);

	// Server-fan whine: the blade-pass tone of the fastest rotor (San Ace 9HVA 38,000 min^-1, 5 blades estimate) stands
	// out of the broadband and follows the model's fan speed.
	const auto BandPower = [Rate](const TArray<float>& Samples, int32 First, double CentreHz)
	{
		double Sum = 0.0;
		for (int32 K = -10; K <= 10; ++K)   // +-1% around the centre: covers the detuned copies and the slow wander
		{
			const double W = 2.0 * UE_DOUBLE_PI * CentreHz * (1.0 + .001 * K) / Rate;
			double S1 = 0.0, S2 = 0.0;
			const double C = 2.0 * std::cos(W);
			for (int32 I = First; I < Samples.Num(); ++I) { const double S0 = Samples[I] + C * S1 - S2; S2 = S1; S1 = S0; }
			Sum += S1 * S1 + S2 * S2 - C * S1 * S2;
		}
		return Sum;
	};
	double WorstToneDb = 1e9, WorstScaleError = 0.0;
	for (const double Speed : {1.0, .5})
	{
		FNoiseVoiceSynth Fan;
		Fan.Init(EListenerSound::ServerFan, Rate, 777u);
		TArray<float> Samples;
		Samples.SetNumZeroed(int32(Rate * 3.0));
		Fan.Generate(Samples.GetData(), Samples.Num(), .25, Speed);
		const double ToneHz = Fan.ToneHz(0, Speed);
		WorstScaleError = FMath::Max(WorstScaleError, FMath::Abs(ToneHz - 38000.0 / 60.0 * 5.0 * Speed));
		const int32 First = Samples.Num() - int32(Rate * .5);   // after the 0.5 s spin-up time constant
		const double ToneDb = 10.0 * std::log10(BandPower(Samples, First, ToneHz) / BandPower(Samples, First, ToneHz * 1.2));
		WorstToneDb = FMath::Min(WorstToneDb, ToneDb);
		AddInfo(FString::Printf(TEXT("Server fan at speed %.2f: blade-pass %.1f Hz stands %.1f dB above the band 20%% higher"), Speed, ToneHz, ToneDb));
	}
	TestTrue(TEXT("server-fan blade-pass tone audible (> 10 dB above nearby broadband) and scales with speed"),
		WorstToneDb > 10.0 && WorstScaleError < 1e-9);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNoiseListenerRuntimeTest, "VRG.Noise.Listener.Runtime", ListenerTestFlags)
bool FNoiseListenerRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace VrgNoise;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	const double PreviousSpeed = ADataCenterSimulationActor::GetRequestedSimSpeed();
	ADataCenterSimulationActor::SetRequestedSimSpeed(1.0);
	ON_SCOPE_EXIT
	{
		ADataCenterSimulationActor::SetRequestedSimSpeed(PreviousSpeed);
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	auto* Sim = World->SpawnActor<ADataCenterSimulationActor>();
	Sim->bShowSummary = Sim->bShowPlant = Sim->bFloorDrains = false;
	auto* Room = World->SpawnActor<ADataCenterRoomActor>();
	World->SpawnActor<AAirFieldDebugActor>()->bShowSummary = false;
	for (const double Y : {0.0, 66.0})
	{
		auto* Rack = World->SpawnActor<ARackThermalActor>(FVector(0, Y, 0), FRotator::ZeroRotator);
		Rack->ApplyGb200Nvl72Preset();
		Rack->bShowReadout = false;
		Rack->RackSizeM = FVector(GjRackLayout::FrameDepthM, GjRackLayout::FrameWidthM, GjRackLayout::FrameHeightM);
		Rack->Input.FanSpeedOverride = .5;
	}
	auto* Spine = World->SpawnActor<ASpineCabinetActor>(FVector(0, 150, 0), FRotator::ZeroRotator);
	Spine->EnsureThermalModel();
	Spine->GetMutableInput().FanSpeedOverride = .5;
	World->SpawnActor<ACoolingDistributionUnitActor>(FVector(-280, 100, 0), FRotator::ZeroRotator);
	Room->RebuildRoomNow();
	Sim->EnterLayoutMode();
	FRoomAirDomainSettings Manual;
	Manual.bManual = true;
	Manual.MinXYM = FVector2D(-4.0, -2.0); Manual.MaxXYM = FVector2D(5.0, 4.0); Manual.CeilingHeightM = 3.5;
	FString Reason;
	if (!TestTrue(TEXT("manual room contains all devices"), Sim->TrySetRoomAirDomain(Manual, Reason))) { AddError(Reason); return false; }
	auto Command = [&](const TCHAR* Cmd) { return IConsoleManager::Get().ProcessUserConsoleInput(Cmd, *GLog, World); };

	// 1) Listener at an N4 probe gives the probe's LpA (two probes: open floor, and beside the racks).
	double WorstDb = 0.0, WorstVoiceRelative = 0.0;
	for (const TCHAR* Probe : {TEXT("vrg.Noise.IndoorProbe -2 1 1.5"), TEXT("vrg.Noise.IndoorProbe 2 -1.2 1.2")})
	{
		Sim->EnterLayoutMode();
		TestTrue(TEXT("probe registered"), Command(Probe));
		Sim->EnterSimulationMode();
		Sim->Tick(.021f);
		const auto Snapshot = Sim->GetIndoorNoiseSnapshot();
		if (!TestTrue(TEXT("probe produced an LpA"), Snapshot.IsSet() && Snapshot->Receivers.Num() == 1 && Snapshot->Receivers[0].Pressure.Db.IsSet())) return false;
		const FIndoorReceiverLevel& Receiver = Snapshot->Receivers[0];
		FListenerMix Mix;
		if (!TestTrue(TEXT("listener evaluated in the room"), Sim->EvaluateNoiseListener(Receiver.PositionM, 8, Mix) && Mix.bInRoom && Mix.TotalDb.IsSet())) return false;
		AddInfo(FString::Printf(TEXT("counts listener/receiver: missing %d/%d blocked %d/%d near %d/%d"), Mix.MissingSources, Receiver.Pressure.MissingSources,
			Mix.BlockedDirectSources, Receiver.BlockedDirectSources, Mix.ClampedNearSources, Receiver.NearSources));
		// Listening is fans only: the CDU (pumps; unrated here, so no energy on either side) is left out, which is why
		// the counts can be smaller than the receiver's. The receiver's near count also holds that CDU (0.97 m away).
		TestTrue(TEXT("no near clamp at these points, fan-only counts within the receiver's"), Mix.ClampedNearSources == 0
			&& Mix.MissingSources <= Receiver.Pressure.MissingSources && Mix.BlockedDirectSources <= Receiver.BlockedDirectSources
			&& !Mix.Voices.ContainsByPredicate([](const FListenerVoice& V) { return V.Sound == EListenerSound::Envelope; }));
		WorstDb = FMath::Max(WorstDb, FMath::Abs(*Mix.TotalDb - *Receiver.Pressure.Db));
		WorstVoiceRelative = FMath::Max(WorstVoiceRelative, FMath::Abs(SumVoices(Mix) - Mix.TotalPa2) / Mix.TotalPa2);
		TestTrue(TEXT("nearby cabinets play as directional voices"), Mix.SpatialPa2 > 0.0 && Mix.Voices.Num() > 0 && Mix.Voices[0].bSpatial);
		AddInfo(FString::Printf(TEXT("Listener vs N4 receiver at (%.2f, %.2f, %.2f) m: %.6f / %.6f dBA, spatial share %.3f, voices %d"),
			Receiver.PositionM.X, Receiver.PositionM.Y, Receiver.PositionM.Z, *Mix.TotalDb, *Receiver.Pressure.Db,
			Mix.SpatialPa2 / Mix.TotalPa2, Mix.Voices.Num()));
	}

	// 2) Listening alone keeps the sources current without publishing a receiver snapshot.
	Command(TEXT("vrg.Noise.IndoorProbe clear"));
	Sim->SetNoiseListenerActive(true);
	Sim->Tick(.021f);
	const FVector Ear = Sim->GetAirDomainBoundsM().Min + FVector(2.0, 3.0, 1.5);
	FListenerMix Before;
	const bool bBefore = Sim->EvaluateNoiseListener(Ear, 8, Before);
	TestTrue(TEXT("listening-only build evaluates without receivers"), bBefore && Before.TotalDb.IsSet() && !Sim->GetIndoorNoiseSnapshot().IsSet());
	Spine->SetPowered(false);
	for (int32 Frame = 0; Frame < 16; ++Frame) Sim->Tick(.021f);
	FListenerMix After;
	Sim->EvaluateNoiseListener(Ear, 8, After);
	TestTrue(TEXT("spine off lowers the listened level"), bBefore && After.TotalDb.IsSet() && *After.TotalDb < *Before.TotalDb && After.Sources < Before.Sources);
	// Outside, the indoor fans come through the walls and roof (no plant here, so nothing else).
	const FVector OutsideM = Sim->GetAirDomainBoundsM().Max + FVector(5.0, 5.0, -2.0);
	FListenerMix Outside, Heavier;
	const bool bOutside = Sim->EvaluateNoiseListener(OutsideM, 8, Outside);
	TestTrue(TEXT("outside: indoor fans heard through the walls only, far quieter than inside"), bOutside && !Outside.bInRoom && Outside.bOutdoor
		&& Outside.EnvelopePa2 > 0.0 && Outside.EnvelopePa2 == Outside.TotalPa2 && Outside.TotalDb.IsSet() && After.TotalDb.IsSet()
		&& *Outside.TotalDb < *After.TotalDb - 30.0
		&& !Outside.Voices.ContainsByPredicate([](const FListenerVoice& V) { return V.Sound != EListenerSound::Envelope; }));
	const double DefaultRw = Sim->GetNoiseEnvelopeRw();
	Sim->SetNoiseEnvelopeRw(DefaultRw + 10.0);
	Sim->EvaluateNoiseListener(OutsideM, 8, Heavier);
	Sim->SetNoiseEnvelopeRw(DefaultRw);
	const double RwShiftError = Outside.EnvelopePa2 > 0.0 ? FMath::Abs(Heavier.EnvelopePa2 / Outside.EnvelopePa2 - .1) : 1.0;
	AddInfo(FString::Printf(TEXT("Through the walls: inside %.2f dBA, outside %.2f dBA, Rw +10 dB energy ratio error %.3e"),
		After.TotalDb.Get(0.0), Outside.TotalDb.Get(0.0), RwShiftError));
	TestTrue(TEXT("Rw +10 dB lowers the through-wall energy by exactly 10 dB"), RwShiftError < 1e-12);
	// Wall presets (2026-12-08): lighter walls let more through, in preset order; an open part adds on top.
	{
		double R0[EnvelopeOctaves], Rc[EnvelopeOctaves];
		EnvelopeReductionDb(DefaultRw, R0);
		EnvelopeCompositeReductionDb(DefaultRw, 0.0, Rc);
		bool bSame = true;
		for (int32 B = 0; B < EnvelopeOctaves; ++B) bSame &= R0[B] == Rc[B];
		TestTrue(TEXT("no open part = the plain wall"), bSame);
		double Previous = -1.0;
		bool bOrdered = true;
		FString Levels;
		for (int32 I = 0; I < EnvelopeWallPresetCount(); ++I)
		{
			Sim->SetNoiseEnvelopeRw(EnvelopeWallPreset(I).Rw);
			FListenerMix Wall;
			Sim->EvaluateNoiseListener(OutsideM, 8, Wall);
			bOrdered &= Wall.TotalDb.IsSet() && *Wall.TotalDb > Previous;
			Previous = Wall.TotalDb.Get(-1.0);
			Levels += FString::Printf(TEXT(" %s %.2f"), EnvelopeWallPreset(I).Key, Previous);
		}
		Sim->SetNoiseEnvelopeRw(DefaultRw);
		FListenerMix Open;
		Sim->SetNoiseEnvelopeOpenFraction(.01);
		Sim->EvaluateNoiseListener(OutsideM, 8, Open);
		Sim->SetNoiseEnvelopeOpenFraction(0.0);
		AddInfo(FString::Printf(TEXT("Outside by wall [dBA]:%s; concrete + 1%% open %.2f"), *Levels, Open.TotalDb.Get(0.0)));
		TestTrue(TEXT("lighter wall presets are louder outside, in order"), bOrdered && EnvelopeWallPreset(0).Rw == DefaultRw);
		TestTrue(TEXT("1% open part on concrete is much louder than the closed wall"), Open.TotalDb.IsSet() && *Open.TotalDb > *Outside.TotalDb + 10.0);
	}
	FListenerMix Close;
	Sim->EvaluateNoiseListener(FVector(-.75, 0.0, 1.0), 8, Close);
	TestTrue(TEXT("standing at a rack front clamps the nearest slots instead of dropping them"), Close.ClampedNearSources > 0 && Close.TotalDb.IsSet());
	Sim->SetNoiseListenerActive(false);
	Sim->EnterLayoutMode();

	AddInfo(FString::Printf(TEXT("Listener runtime: worst |LpA listener - N4 receiver| %.3e dB, voice energy relative %.3e"), WorstDb, WorstVoiceRelative));
	TestTrue(TEXT("listener equals the N4 receiver within the measured bound"), WorstDb < 1e-9 && WorstVoiceRelative < 1e-13);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNoiseListenerOutdoorTest, "VRG.Noise.Listener.Outdoor", ListenerTestFlags)
bool FNoiseListenerOutdoorTest::RunTest(const FString& Parameters)
{
	using namespace VrgNoise;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	const double PreviousSpeed = ADataCenterSimulationActor::GetRequestedSimSpeed();
	ADataCenterSimulationActor::SetRequestedSimSpeed(1.0);
	ON_SCOPE_EXIT
	{
		ADataCenterSimulationActor::SetRequestedSimSpeed(PreviousSpeed);
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	auto* Sim = World->SpawnActor<ADataCenterSimulationActor>();
	Sim->bShowSummary = Sim->bShowPlant = Sim->bFloorDrains = false;
	Sim->bFacilityPlant = true;
	Sim->PlantThermalSpec.AmbientK = 298.15;
	Sim->PlantThermalSpec.MinFanRatio = .35;
	Sim->MaxStepsPerFrame = 1;
	auto* Room = World->SpawnActor<ADataCenterRoomActor>();
	World->SpawnActor<AAirFieldDebugActor>()->bShowSummary = false;
	for (const double Y : {0.0, 66.0})
	{
		auto* Rack = World->SpawnActor<ARackThermalActor>(FVector(0, Y, 0), FRotator::ZeroRotator);
		Rack->ApplyGb200Nvl72Preset();
		Rack->bShowReadout = false;
		Rack->RackSizeM = FVector(GjRackLayout::FrameDepthM, GjRackLayout::FrameWidthM, GjRackLayout::FrameHeightM);
		Rack->Input.Utilization = .4;
	}
	World->SpawnActor<ACoolingDistributionUnitActor>(FVector(-300, 100, 0), FRotator::ZeroRotator);
	Room->RebuildRoomNow();
	const auto SpawnCooler = [World](const TCHAR* Id, EPlantUnitKind Kind, FVector PositionCm)
	{
		return VrgPlantEquipment::Spawn(World, {Id, FName(Id), FTransform(PositionCm), Kind, APlantEquipmentActor::DefaultSizeM(Kind)});
	};
	if (!TestTrue(TEXT("two FWS coolers and one CW cooler are placed"),
		SpawnCooler(TEXT("ListenFwsA"), EPlantUnitKind::FwsDryCooler, FVector(2000, 0, 0))
		&& SpawnCooler(TEXT("ListenFwsB"), EPlantUnitKind::FwsDryCooler, FVector(2000, 1500, 0))
		&& SpawnCooler(TEXT("ListenCw"), EPlantUnitKind::CwDryCooler, FVector(1500, -1700, 0)))) return false;
	Sim->EnterLayoutMode();
	FRoomAirDomainSettings Domain;
	Domain.bManual = true;
	Domain.MinXYM = FVector2D(-4, -2); Domain.MaxXYM = FVector2D(5, 4); Domain.CeilingHeightM = 3.5;
	FString Reason;
	if (!TestTrue(TEXT("manual room fits the fixtures"), Sim->TrySetRoomAirDomain(Domain, Reason))) { AddError(Reason); return false; }
	// N3 boundary receivers on a line at x = 45 m, 2 m above ground: (45,-10), (45,0), (45,10).
	TestTrue(TEXT("boundary set"), Sim->SetOutdoorNoiseBoundary({{45, -10}, {45, 10}}, 10.0, 2.0));
	Sim->SetNoiseListenerActive(true);
	Sim->EnterSimulationMode();
	for (int32 Frame = 0; Frame < 20; ++Frame) Sim->Tick(.021f);
	const auto& Snapshot = Sim->GetOutdoorBoundarySnapshot();
	if (!TestTrue(TEXT("plant runs and the boundary has levels"), Sim->IsFacilityPlantActive() && Snapshot.IsSet() && Snapshot->bPlantRunning
		&& Snapshot->Receivers.Num() == 3)) return false;

	double WorstDb = 0.0;
	for (const FBoundaryReceiverLevel& Receiver : Snapshot->Receivers)
	{
		FListenerMix Mix;
		if (!TestTrue(TEXT("outdoor listener evaluated"), Sim->EvaluateNoiseListener(Receiver.PositionM, 8, Mix) && Mix.bOutdoor && Mix.bPlantRunning)) return false;
		if (!TestTrue(TEXT("both sides have a level"), Mix.TotalDb.IsSet() && Receiver.Pressure.Db.IsSet())) return false;
		// The drycooler part (everything except the through-wall indoor fans) is the N3 boundary receiver's level.
		double DryDb = 0.0;
		TryLinearToDb(Mix.TotalPa2 - Mix.EnvelopePa2, EQuantity::SoundPressure, DryDb);
		WorstDb = FMath::Max(WorstDb, FMath::Abs(DryDb - *Receiver.Pressure.Db));
		const auto Dry = Mix.Voices.FilterByPredicate([](const FListenerVoice& V) { return V.Sound == EListenerSound::DryCooler; });
		TestTrue(TEXT("each running drycooler is a directional voice with its fan speed"), Dry.Num() == Mix.Sources && Mix.Sources > 0
			&& !Dry.ContainsByPredicate([](const FListenerVoice& V) { return !V.bSpatial || !(V.SpeedRatio > 0.0); }));
		TestTrue(TEXT("the +X wall faces this line: indoor fans heard through it"), Mix.EnvelopePa2 > 0.0);
		AddInfo(FString::Printf(TEXT("Outdoor listener vs N3 boundary at (%.1f, %.1f, %.1f) m: drycoolers %.6f / %.6f dBA, through-wall share %.4f, fan speed %.3f"),
			Receiver.PositionM.X, Receiver.PositionM.Y, Receiver.PositionM.Z, DryDb, *Receiver.Pressure.Db, Mix.EnvelopePa2 / Mix.TotalPa2,
			Dry.Num() ? Dry[0].SpeedRatio : 0.0));
	}
	FListenerMix Inside, Near;
	Sim->EvaluateNoiseListener(FVector(-2, 1, 1.5), 8, Inside);
	TestTrue(TEXT("inside the room the drycoolers come through the walls as a non-directional bed"), Inside.bInRoom && !Inside.bOutdoor
		&& Inside.EnvelopePa2 > 0.0 && Inside.EnvelopePa2 < .01 * Inside.TotalPa2
		&& !Inside.Voices.ContainsByPredicate([](const FListenerVoice& V) { return V.Sound == EListenerSound::DryCooler || (V.Sound == EListenerSound::Envelope && V.bSpatial); }));
	AddInfo(FString::Printf(TEXT("Inside: total %.2f dBA, drycoolers through the walls %.2f dBA"), Inside.TotalDb.Get(0.0),
		Inside.EnvelopePa2 > 0.0 ? 10.0 * std::log10(Inside.EnvelopePa2 / 4e-10) : 0.0));
	Sim->EvaluateNoiseListener(FVector(20, 0, 1.5), 8, Near);
	TestTrue(TEXT("standing next to a drycooler clamps it instead of dropping it"), Near.bOutdoor && Near.ClampedNearSources > 0 && Near.TotalDb.IsSet());
	Sim->SetNoiseListenerActive(false);
	Sim->EnterLayoutMode();
	AddInfo(FString::Printf(TEXT("Outdoor listener: worst |LpA listener - N3 boundary| %.3e dB"), WorstDb));
	TestTrue(TEXT("outdoor listener equals the N3 boundary receiver within the measured bound"), WorstDb < 1e-9);
	return true;
}

#endif
