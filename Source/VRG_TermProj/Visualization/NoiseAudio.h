#pragma once

// 2026-12-02 소음 청취(공간음향 재생). 시뮬레이션 모드에서 카메라 위치의 N4 실내 음압을 실제 소리로 낸다.
// 크기는 계산값(ADataCenterSimulationActor::EvaluateNoiseListener → VrgNoise::MixListener)이 정하고, 엔진 거리 감쇠는
// 끈다(두 번 감쇠하지 않게). 엔진은 방향(좌우 위치)만 맡는다. 음색은 추정(VrgNoise::FNoiseVoiceSynth).
// 콘솔: vrg.Noise.Audio 0|1(키 M), vrg.Noise.Audio.RefDb, vrg.Noise.Audio.GainDb, vrg.Noise.Audio.Voices, vrg.Noise.Audio.Status.
#include "CoreMinimal.h"
#include "Components/SynthComponent.h"
#include "GameFramework/Actor.h"
#include "Simulation/Acoustics/NoiseListener.h"
#include "NoiseAudio.generated.h"

class ADataCenterSimulationActor;

namespace VrgNoiseAudio
{
	// One generator per sound (server fan, CRAH, CDU, drycooler); rack and spine share the server-fan sound.
	inline constexpr int32 NumTimbres = int32(VrgNoise::EListenerSound::Count);
	struct FShared;   // game thread -> audio thread targets (atomics)
}

UCLASS()
class VRG_TERMPROJ_API UVrgNoiseSynthComponent : public USynthComponent
{
	GENERATED_BODY()
public:
	UVrgNoiseSynthComponent(const FObjectInitializer& ObjectInitializer);
	void Configure(bool bSpatial, uint32 Seed);
	// Target RMS (linear full scale 1) and speed ratio per sound; the generator ramps to them, so changes do not click.
	void SetTargets(const double (&Rms)[VrgNoiseAudio::NumTimbres], const double (&Speed)[VrgNoiseAudio::NumTimbres]);
	void Silence();

protected:
	virtual ISoundGeneratorPtr CreateSoundGenerator(const FSoundGeneratorInitParams& InParams) override;

private:
	TSharedPtr<VrgNoiseAudio::FShared, ESPMode::ThreadSafe> Shared;
	uint32 Seed = 1;
};

UCLASS()
class VRG_TERMPROJ_API AVrgNoiseAudioActor : public AActor
{
	GENERATED_BODY()
public:
	AVrgNoiseAudioActor();
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

	const VrgNoise::FListenerMix& GetLastMix() const { return LastMix; }
	bool IsPlaying() const { return bPlaying; }

private:
	void EnsureVoices(int32 Spatial);
	void Stop(ADataCenterSimulationActor* Sim);
	ADataCenterSimulationActor* FindSim();

	TWeakObjectPtr<ADataCenterSimulationActor> Sim;
	UPROPERTY(Transient) TArray<TObjectPtr<UVrgNoiseSynthComponent>> SpatialVoices;
	UPROPERTY(Transient) TObjectPtr<UVrgNoiseSynthComponent> BedVoice;
	TArray<int32> VoiceGroup;   // group each spatial voice plays (INDEX_NONE = free)
	VrgNoise::FListenerMix LastMix;
	double UpdateAccumS = 0.0;
	double NextLogS = 0.0;
	bool bPlaying = false;
	bool bListenerClaimed = false;
};
