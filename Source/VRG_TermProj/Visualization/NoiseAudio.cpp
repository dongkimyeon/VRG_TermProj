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
	TAutoConsoleVariable<float> CVarNoiseAudioRefDb(TEXT("vrg.Noise.Audio.RefDb"), 100.f,
		TEXT("LpA [dBA] that plays at -12 dBFS RMS. Lower it to hear quiet rooms louder; the relative levels stay as computed."));
	TAutoConsoleVariable<float> CVarNoiseAudioGainDb(TEXT("vrg.Noise.Audio.GainDb"), 0.f,
		TEXT("Extra playback gain [dB] on every noise voice (listening volume only)."));
	TAutoConsoleVariable<int32> CVarNoiseAudioVoices(TEXT("vrg.Noise.Audio.Voices"), 8,
		TEXT("Directional noise voices (0..16): the loudest cabinets/units by direct sound; the rest is a non-directional bed."));

	constexpr double UpdateIntervalS = .1;   // listener evaluation rate [s, real time]
	constexpr int32 MaxVoices = 16;

	VrgNoise::EIndoorSourceKind KindOfTimbre(int32 Timbre)
	{
		using VrgNoise::EIndoorSourceKind;
		return Timbre == 1 ? EIndoorSourceKind::Crah : Timbre == 2 ? EIndoorSourceKind::Cdu : EIndoorSourceKind::Rack;
	}
}

namespace VrgNoiseAudio
{
	int32 TimbreOf(VrgNoise::EIndoorSourceKind Kind)
	{
		using VrgNoise::EIndoorSourceKind;
		return Kind == EIndoorSourceKind::Crah ? 1 : Kind == EIndoorSourceKind::Cdu ? 2 : 0;
	}

	struct FShared
	{
		std::atomic<float> Target[NumTimbres] = {};
	};

	// Runs on the audio render thread. Holds no UObject (rule 5): it reads only the shared atomics.
	class FGenerator final : public ISoundGenerator
	{
	public:
		FGenerator(TSharedPtr<FShared, ESPMode::ThreadSafe> InShared, float SampleRate, uint32 Seed) : Shared(MoveTemp(InShared))
		{
			for (int32 T = 0; T < NumTimbres; ++T) Synth[T].Init(KindOfTimbre(T), SampleRate, Seed * 7919u + uint32(T) * 104729u + 1u);
		}
		virtual int32 OnGenerateAudio(float* OutAudio, int32 NumSamples) override
		{
			FMemory::Memzero(OutAudio, NumSamples * sizeof(float));
			if (Scratch.Num() < NumSamples) Scratch.SetNumUninitialized(NumSamples);
			for (int32 T = 0; T < NumTimbres; ++T)
			{
				const double Target = Shared->Target[T].load(std::memory_order_relaxed);
				if (Target <= 0.0 && Synth[T].CurrentRms() <= 0.0) continue;
				Synth[T].Generate(Scratch.GetData(), NumSamples, Target);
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

void UVrgNoiseSynthComponent::SetTargets(const double (&Rms)[VrgNoiseAudio::NumTimbres])
{
	for (int32 T = 0; T < VrgNoiseAudio::NumTimbres; ++T)
		Shared->Target[T].store(float(FMath::IsFinite(Rms[T]) ? FMath::Max(0.0, Rms[T]) : 0.0), std::memory_order_relaxed);
}

void UVrgNoiseSynthComponent::Silence()
{
	const double Zero[VrgNoiseAudio::NumTimbres] = {};
	SetTargets(Zero);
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

	double Bed[VrgNoiseAudio::NumTimbres] = {};
	for (int32 V = 0; V < Mix.Voices.Num(); ++V)
	{
		const VrgNoise::FListenerVoice& Voice = Mix.Voices[V];
		const int32 Timbre = VrgNoiseAudio::TimbreOf(Voice.Kind);
		if (!Voice.bSpatial || SlotOf[V] == INDEX_NONE) { Bed[Timbre] += Voice.MeanSquarePa2; continue; }
		UVrgNoiseSynthComponent* Comp = SpatialVoices[SlotOf[V]];
		VoiceGroup[SlotOf[V]] = Voice.Group;
		Comp->SetWorldLocation(SimUnits::MetersToUnreal(Voice.PositionM));
		double Targets[VrgNoiseAudio::NumTimbres] = {};
		Targets[Timbre] = Gain * VrgNoise::PlaybackRms(Voice.MeanSquarePa2, RefDb);
		Comp->SetTargets(Targets);
	}
	for (int32 Slot = 0; Slot < SpatialVoices.Num(); ++Slot)
		if (!Taken.IsValidIndex(Slot) || !Taken[Slot]) { SpatialVoices[Slot]->Silence(); VoiceGroup[Slot] = INDEX_NONE; }
	double BedRms[VrgNoiseAudio::NumTimbres];
	for (int32 T = 0; T < VrgNoiseAudio::NumTimbres; ++T) BedRms[T] = Gain * VrgNoise::PlaybackRms(Bed[T], RefDb);
	BedVoice->SetTargets(BedRms);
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
				UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] playing=%d in_room=%d LpA=%s sources=%d missing=%d blocked=%d clamped_near=%d voices=%d spatial_share=%.3f"),
					It->IsPlaying() ? 1 : 0, Mix.bInRoom ? 1 : 0,
					Mix.TotalDb.IsSet() ? *FString::Printf(TEXT("%.2f dBA"), *Mix.TotalDb) : TEXT("-"),
					Mix.Sources, Mix.MissingSources, Mix.BlockedDirectSources, Mix.ClampedNearSources, Mix.Voices.Num(),
					Mix.TotalPa2 > 0.0 ? Mix.SpatialPa2 / Mix.TotalPa2 : 0.0);
				for (const VrgNoise::FListenerVoice& Voice : Mix.Voices)
				{
					double Db = 0.0;
					VrgNoise::TryLinearToDb(Voice.MeanSquarePa2, VrgNoise::EQuantity::SoundPressure, Db);
					UE_LOG(LogTemp, Display, TEXT("[NoiseAudio]   %s kind=%d group=%d %.2f dBA at (%.2f, %.2f, %.2f) m"),
						Voice.bSpatial ? TEXT("dir") : TEXT("bed"), int32(Voice.Kind), Voice.Group, Db,
						Voice.PositionM.X, Voice.PositionM.Y, Voice.PositionM.Z);
				}
			}
		}));
}
