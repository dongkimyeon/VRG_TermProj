#include "Visualization/NoiseAudio.h"

#include "Actors/DataCenterSimulationActor.h"
#include "Camera/PlayerCameraManager.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Simulation/Acoustics/NoiseSynth.h"
#include "Simulation/Core/SimUnits.h"
#include "Sound/SoundGenerator.h"

#include <atomic>

namespace
{
	TAutoConsoleVariable<int32> CVarNoiseAudio(TEXT("vrg.Noise.Audio"), 1,
		TEXT("Play the indoor noise at the camera position in simulation mode (key M): 0 off, 1 on. Levels come from the N4 model."));
	TAutoConsoleVariable<float> CVarNoiseAudioRefDb(TEXT("vrg.Noise.Audio.RefDb"), 92.f,
		TEXT("LpA [dBA] that plays at -12 dBFS RMS. Lower it to hear quiet rooms louder; the relative levels stay as computed."));
	TAutoConsoleVariable<float> CVarNoiseAudioGainDb(TEXT("vrg.Noise.Audio.GainDb"), 0.f,
		TEXT("Extra playback gain [dB] on every noise voice (listening volume only)."));
	// 2026-12-08: quiet places (outside the building, through a wall) played at the computed ratio were 50~80 dB below
	// the room and inaudible. 0.5 halves the dB drop below RefDb (listening only; the dBA shown stays computed).
	// 2026-12-08 game check: outside the room the walls leave 21~33 dBA, which played at -41~-48 dBFS with 0.5 and was not
	// heard; 0.35 plays it at about -32~-36 dBFS while the room (about 90 dBA) stays near -13 dBFS.
	TAutoConsoleVariable<float> CVarNoiseAudioCompress(TEXT("vrg.Noise.Audio.Compress"), .35f,
		TEXT("Playback compression below RefDb: 1 = computed ratio, 0.5 = half the dB drop, 0.35 (default), 0.1..1."));
	TAutoConsoleVariable<float> CVarNoiseAudioLog(TEXT("vrg.Noise.Audio.Log"), 0.f,
		TEXT("Log the played noise every N seconds of real time (0 = off)."));
	TAutoConsoleVariable<int32> CVarNoiseAudioVoices(TEXT("vrg.Noise.Audio.Voices"), 8,
		TEXT("Directional noise voices (0..16): the loudest cabinets/units by direct sound; the rest is a non-directional bed."));

	constexpr double UpdateIntervalS = .1;   // listener evaluation rate [s, real time]
	constexpr int32 MaxVoices = 16;
}

namespace VrgNoiseAudio
{
	struct FShared
	{
		std::atomic<float> Target[NumTimbres] = {};
		std::atomic<float> Speed[NumTimbres] = {};
	};

	// Runs on the audio render thread. Holds no UObject (rule 5): it reads only the shared atomics.
	class FGenerator final : public ISoundGenerator
	{
	public:
		FGenerator(TSharedPtr<FShared, ESPMode::ThreadSafe> InShared, float SampleRate, uint32 Seed) : Shared(MoveTemp(InShared))
		{
			for (int32 T = 0; T < NumTimbres; ++T) Synth[T].Init(VrgNoise::EListenerSound(T), SampleRate, Seed * 7919u + uint32(T) * 104729u + 1u);
		}
		virtual int32 OnGenerateAudio(float* OutAudio, int32 NumSamples) override
		{
			FMemory::Memzero(OutAudio, NumSamples * sizeof(float));
			if (Scratch.Num() < NumSamples) Scratch.SetNumUninitialized(NumSamples);
			for (int32 T = 0; T < NumTimbres; ++T)
			{
				const double Target = Shared->Target[T].load(std::memory_order_relaxed);
				if (Target <= 0.0 && Synth[T].CurrentRms() <= 0.0) continue;
				Synth[T].Generate(Scratch.GetData(), NumSamples, Target, Shared->Speed[T].load(std::memory_order_relaxed));
				for (int32 I = 0; I < NumSamples; ++I) OutAudio[I] += Scratch[I];
			}
			return NumSamples;
		}
	private:
		TSharedPtr<FShared, ESPMode::ThreadSafe> Shared;
		VrgNoise::FNoiseVoiceSynth Synth[NumTimbres];
		TArray<float> Scratch;
	};
}

UVrgNoiseSynthComponent::UVrgNoiseSynthComponent(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{
	NumChannels = 1;
	Shared = MakeShared<VrgNoiseAudio::FShared, ESPMode::ThreadSafe>();
}

void UVrgNoiseSynthComponent::Configure(bool bSpatial, uint32 InSeed)
{
	Seed = InSeed;
	bAllowSpatialization = bSpatial;
	bOverrideAttenuation = true;
	// The level is already the computed LpA at the listener: no engine distance attenuation, direction only.
	AttenuationOverrides.bAttenuate = false;
	AttenuationOverrides.bSpatialize = bSpatial;
}

void UVrgNoiseSynthComponent::SetTargets(const double (&Rms)[VrgNoiseAudio::NumTimbres], const double (&Speed)[VrgNoiseAudio::NumTimbres])
{
	for (int32 T = 0; T < VrgNoiseAudio::NumTimbres; ++T)
	{
		Shared->Target[T].store(float(FMath::IsFinite(Rms[T]) ? FMath::Max(0.0, Rms[T]) : 0.0), std::memory_order_relaxed);
		// Keep the last speed while fading out so a released voice does not slide in pitch.
		if (Rms[T] > 0.0 && FMath::IsFinite(Speed[T])) Shared->Speed[T].store(float(FMath::Max(0.0, Speed[T])), std::memory_order_relaxed);
	}
}

void UVrgNoiseSynthComponent::Silence()
{
	const double Zero[VrgNoiseAudio::NumTimbres] = {};
	SetTargets(Zero, Zero);
}

ISoundGeneratorPtr UVrgNoiseSynthComponent::CreateSoundGenerator(const FSoundGeneratorInitParams& InParams)
{
	return ISoundGeneratorPtr(new VrgNoiseAudio::FGenerator(Shared, InParams.SampleRate, Seed));
}

AVrgNoiseAudioActor::AVrgNoiseAudioActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;   // after the camera moved this frame
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

ADataCenterSimulationActor* AVrgNoiseAudioActor::FindSim()
{
	if (!Sim.IsValid())
		for (TActorIterator<ADataCenterSimulationActor> It(GetWorld()); It; ++It) { Sim = *It; break; }
	return Sim.Get();
}

void AVrgNoiseAudioActor::EnsureVoices(int32 Spatial)
{
	auto Make = [this](bool bSpatial, uint32 InSeed)
	{
		auto* Voice = NewObject<UVrgNoiseSynthComponent>(this);
		Voice->Configure(bSpatial, InSeed);
		Voice->SetUsingAbsoluteLocation(true);
		Voice->SetupAttachment(RootComponent);
		Voice->RegisterComponent();
		Voice->Start();
		return Voice;
	};
	if (!BedVoice) BedVoice = Make(false, 1);
	while (SpatialVoices.Num() < Spatial)
	{
		SpatialVoices.Add(Make(true, uint32(SpatialVoices.Num()) + 2u));
		VoiceGroup.Add(INDEX_NONE);
	}
}

void AVrgNoiseAudioActor::Stop(ADataCenterSimulationActor* InSim)
{
	if (bListenerClaimed && InSim) InSim->SetNoiseListenerActive(false);
	bListenerClaimed = false;
	if (!bPlaying) return;
	bPlaying = false;
	LastMix = VrgNoise::FListenerMix();
	if (BedVoice) BedVoice->Silence();
	for (int32 I = 0; I < SpatialVoices.Num(); ++I)
	{
		SpatialVoices[I]->Silence();
		VoiceGroup[I] = INDEX_NONE;
	}
}

void AVrgNoiseAudioActor::EndPlay(const EEndPlayReason::Type Reason)
{
	Stop(Sim.Get());
	Super::EndPlay(Reason);
}

void AVrgNoiseAudioActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	ADataCenterSimulationActor* S = FindSim();
	if (CVarNoiseAudio.GetValueOnGameThread() == 0 || !S || S->GetSimMode() != ESimMode::Simulation)
	{
		Stop(S);
		return;
	}
	if (!bListenerClaimed) { S->SetNoiseListenerActive(true); bListenerClaimed = true; }
	UpdateAccumS += DeltaSeconds;
	if (bPlaying && UpdateAccumS < UpdateIntervalS) return;
	UpdateAccumS = 0.0;

	const APlayerController* Pc = GetWorld()->GetFirstPlayerController();
	if (!Pc || !Pc->PlayerCameraManager) return;
	const int32 Voices = FMath::Clamp(CVarNoiseAudioVoices.GetValueOnGameThread(), 0, MaxVoices);
	VrgNoise::FListenerMix Mix;
	if (!S->EvaluateNoiseListener(SimUnits::UnrealToMeters(Pc->PlayerCameraManager->GetCameraLocation()), Voices, Mix)) return;   // model not built yet
	EnsureVoices(Voices);
	bPlaying = true;

	const double RefDb = CVarNoiseAudioRefDb.GetValueOnGameThread();
	const double Gain = FMath::Pow(10.0, FMath::Clamp(double(CVarNoiseAudioGainDb.GetValueOnGameThread()), -60.0, 30.0) / 20.0);
	const double Compress = CVarNoiseAudioCompress.GetValueOnGameThread();

	// Keep a group on the voice that already plays it, so its direction does not jump between voices.
	TArray<int32> SlotOf;
	SlotOf.Init(INDEX_NONE, Mix.Voices.Num());
	TArray<bool> Taken;
	Taken.Init(false, SpatialVoices.Num());
	for (int32 V = 0; V < Mix.Voices.Num(); ++V)
		if (Mix.Voices[V].bSpatial)
			for (int32 Slot = 0; Slot < Voices; ++Slot)
				if (VoiceGroup[Slot] == Mix.Voices[V].Group) { SlotOf[V] = Slot; Taken[Slot] = true; break; }
	for (int32 V = 0; V < Mix.Voices.Num(); ++V)
		if (Mix.Voices[V].bSpatial && SlotOf[V] == INDEX_NONE)
			for (int32 Slot = 0; Slot < Voices; ++Slot)
				if (!Taken[Slot]) { SlotOf[V] = Slot; Taken[Slot] = true; break; }

	double Bed[VrgNoiseAudio::NumTimbres] = {}, BedSpeed[VrgNoiseAudio::NumTimbres] = {};
	for (int32 V = 0; V < Mix.Voices.Num(); ++V)
	{
		const VrgNoise::FListenerVoice& Voice = Mix.Voices[V];
		const int32 Timbre = int32(Voice.Sound);
		if (!Voice.bSpatial || SlotOf[V] == INDEX_NONE)
		{
			Bed[Timbre] += Voice.MeanSquarePa2;
			BedSpeed[Timbre] += Voice.MeanSquarePa2 * Voice.SpeedRatio;
			continue;
		}
		UVrgNoiseSynthComponent* Comp = SpatialVoices[SlotOf[V]];
		VoiceGroup[SlotOf[V]] = Voice.Group;
		Comp->SetWorldLocation(SimUnits::MetersToUnreal(Voice.PositionM));
		double Targets[VrgNoiseAudio::NumTimbres] = {}, Speeds[VrgNoiseAudio::NumTimbres] = {};
		Targets[Timbre] = Gain * VrgNoise::PlaybackRms(Voice.MeanSquarePa2, RefDb, .25, .3, Compress);
		Speeds[Timbre] = Voice.SpeedRatio;
		Comp->SetTargets(Targets, Speeds);
	}
	for (int32 Slot = 0; Slot < SpatialVoices.Num(); ++Slot)
		if (!Taken.IsValidIndex(Slot) || !Taken[Slot]) { SpatialVoices[Slot]->Silence(); VoiceGroup[Slot] = INDEX_NONE; }
	double BedRms[VrgNoiseAudio::NumTimbres];
	for (int32 T = 0; T < VrgNoiseAudio::NumTimbres; ++T)
	{
		BedRms[T] = Gain * VrgNoise::PlaybackRms(Bed[T], RefDb, .25, .3, Compress);
		BedSpeed[T] = Bed[T] > 0.0 ? BedSpeed[T] / Bed[T] : 0.0;
	}
	BedVoice->SetTargets(BedRms, BedSpeed);
	// vrg.Noise.Audio.Log <s>: what plays, every few seconds of real time (checking the sound without the console).
	const float LogEvery = CVarNoiseAudioLog.GetValueOnGameThread();
	const double Now = GetWorld()->GetRealTimeSeconds();
	if (LogEvery > 0.f && Now >= NextLogS)
	{
		NextLogS = Now + LogEvery;
		const double TotalRms = Gain * VrgNoise::PlaybackRms(Mix.TotalPa2, RefDb, .25, .3, Compress);
		UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] cam (%.1f, %.1f, %.1f) m in_room=%d outdoor=%d plant=%d LpA=%s through_wall=%.1f%% voices=%d play=%.1f dBFS"),
			SimUnits::UnrealToMeters(Pc->PlayerCameraManager->GetCameraLocation()).X, SimUnits::UnrealToMeters(Pc->PlayerCameraManager->GetCameraLocation()).Y,
			SimUnits::UnrealToMeters(Pc->PlayerCameraManager->GetCameraLocation()).Z, Mix.bInRoom ? 1 : 0, Mix.bOutdoor ? 1 : 0, Mix.bPlantRunning ? 1 : 0,
			Mix.TotalDb.IsSet() ? *FString::Printf(TEXT("%.1f dBA"), *Mix.TotalDb) : TEXT("-"),
			Mix.TotalPa2 > 0.0 ? 100.0 * Mix.EnvelopePa2 / Mix.TotalPa2 : 0.0, Mix.Voices.Num(), TotalRms > 0.0 ? 20.0 * FMath::LogX(10.0, TotalRms) : -999.0);
	}
	LastMix = MoveTemp(Mix);
}

namespace
{
	FAutoConsoleCommandWithWorld GNoiseAudioStatus(TEXT("vrg.Noise.Audio.Status"),
		TEXT("Print the noise heard at the camera: LpA, directional voices and the bed."),
		FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
		{
			if (!World) return;
			for (TActorIterator<AVrgNoiseAudioActor> It(World); It; ++It)
			{
				const VrgNoise::FListenerMix& Mix = It->GetLastMix();
				UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] playing=%d in_room=%d outdoor=%d plant=%d LpA=%s sources=%d missing=%d blocked=%d clamped_near=%d voices=%d spatial_share=%.3f through_wall_share=%.3f"),
					It->IsPlaying() ? 1 : 0, Mix.bInRoom ? 1 : 0, Mix.bOutdoor ? 1 : 0, Mix.bPlantRunning ? 1 : 0,
					Mix.TotalDb.IsSet() ? *FString::Printf(TEXT("%.2f dBA"), *Mix.TotalDb) : TEXT("-"),
					Mix.Sources, Mix.MissingSources, Mix.BlockedDirectSources, Mix.ClampedNearSources, Mix.Voices.Num(),
					Mix.TotalPa2 > 0.0 ? Mix.SpatialPa2 / Mix.TotalPa2 : 0.0, Mix.TotalPa2 > 0.0 ? Mix.EnvelopePa2 / Mix.TotalPa2 : 0.0);
				for (const VrgNoise::FListenerVoice& Voice : Mix.Voices)
				{
					double Db = 0.0;
					VrgNoise::TryLinearToDb(Voice.MeanSquarePa2, VrgNoise::EQuantity::SoundPressure, Db);
					static const TCHAR* Names[] = {TEXT("server-fan"), TEXT("crah"), TEXT("drycooler"), TEXT("through-wall")};
					VrgNoise::FNoiseVoiceSynth Probe;
					Probe.Init(Voice.Sound, 48000.0, 1);
					UE_LOG(LogTemp, Display, TEXT("[NoiseAudio]   %s %s group=%d %.2f dBA speed=%.2f tone=%.0f Hz at (%.2f, %.2f, %.2f) m"),
						Voice.bSpatial ? TEXT("dir") : TEXT("bed"), Names[FMath::Clamp(int32(Voice.Sound), 0, 3)], Voice.Group, Db,
						Voice.SpeedRatio, Probe.ToneHz(0, Voice.SpeedRatio), Voice.PositionM.X, Voice.PositionM.Y, Voice.PositionM.Z);
				}
			}
		}));
}
