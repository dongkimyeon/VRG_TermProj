#include "Misc/AutomationTest.h"
#include "Simulation/Acoustics/NoiseListener.h"
#include "Simulation/Acoustics/NoiseSynth.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Actors/AirFieldDebugActor.h"
#include "Actors/CoolingDistributionUnitActor.h"
#include "Actors/DataCenterRoomActor.h"
#include "Actors/DataCenterSimulationActor.h"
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
	Paths.Add({1, EIndoorSourceKind::Rack, FVector(0, 0, 1), 4e-2, 1e-2});
	Paths.Add({1, EIndoorSourceKind::Rack, FVector(0, 0, 2), 2e-2, 1e-2});
	Paths.Add({2, EIndoorSourceKind::Crah, FVector(5, 0, 1), 9e-2, 3e-2});
	Paths.Add({3, EIndoorSourceKind::Rack, FVector(9, 0, 1), 1e-3, 1e-2});
	Paths.Add({4, EIndoorSourceKind::Cdu, FVector(2, 2, 1), 0.0, 5e-3});
	const double Total = 4e-2 + 1e-2 + 2e-2 + 1e-2 + 9e-2 + 3e-2 + 1e-3 + 1e-2 + 5e-3;

	const FListenerMix Two = MixListener(Paths, 2);
	double MaxRelative = FMath::Abs(SumVoices(Two) - Total) / Total;
	TestTrue(TEXT("two loudest groups are spatial, loudest first"), Two.Voices.Num() >= 2 && Two.Voices[0].bSpatial && Two.Voices[0].Group == 2
		&& Two.Voices[1].bSpatial && Two.Voices[1].Group == 1);
	const FVector Centre = Two.Voices.Num() >= 2 ? Two.Voices[1].PositionM : FVector::ZeroVector;
	const double CentreErrorM = FVector::Distance(Centre, FVector(0, 0, (4e-2 * 1 + 2e-2 * 2) / 6e-2));
	TestTrue(TEXT("spatial voice sits at the direct-energy centre of its group"), CentreErrorM < 1e-12);
	TestTrue(TEXT("bed holds one voice per kind with energy (rack, crah, cdu)"),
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
	Invalid.Add({1, EIndoorSourceKind::Rack, FVector::ZeroVector, -1.0, 0.0});
	Invalid.Add({2, EIndoorSourceKind::Rack, FVector::ZeroVector, 1.0, std::numeric_limits<double>::quiet_NaN()});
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
	for (const EIndoorSourceKind Kind : {EIndoorSourceKind::Rack, EIndoorSourceKind::Spine, EIndoorSourceKind::Crah, EIndoorSourceKind::Cdu})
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
		// The receiver's near count also holds sources without a level (the unrated CDU 0.97 m from the first probe),
		// which add no energy on either side; only levelled sources are clamped by the listener.
		TestTrue(TEXT("no near clamp at these points, same missing and blocked counts as the receiver"), Mix.ClampedNearSources == 0
			&& Mix.MissingSources == Receiver.Pressure.MissingSources && Mix.BlockedDirectSources == Receiver.BlockedDirectSources);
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
	FListenerMix Outside;
	TestTrue(TEXT("outside the room is not in the indoor field"), Sim->EvaluateNoiseListener(Sim->GetAirDomainBoundsM().Max + FVector(5.0), 8, Outside) && !Outside.bInRoom && Outside.TotalPa2 == 0.0);
	FListenerMix Close;
	Sim->EvaluateNoiseListener(FVector(-.75, 0.0, 1.0), 8, Close);
	TestTrue(TEXT("standing at a rack front clamps the nearest slots instead of dropping them"), Close.ClampedNearSources > 0 && Close.TotalDb.IsSet());
	Sim->SetNoiseListenerActive(false);
	Sim->EnterLayoutMode();

	AddInfo(FString::Printf(TEXT("Listener runtime: worst |LpA listener - N4 receiver| %.3e dB, voice energy relative %.3e"), WorstDb, WorstVoiceRelative));
	TestTrue(TEXT("listener equals the N4 receiver within the measured bound"), WorstDb < 1e-9 && WorstVoiceRelative < 1e-13);
	return true;
}

#endif
