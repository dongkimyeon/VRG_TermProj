#pragma once

// 2026-12-02 소음 청취(공간음향 재생). 카메라(플레이어) 위치 한 점의 A 가중 평균제곱 음압을 음원 묶음별 직접음과
// 확산음(잔향)으로 나눠, 방향이 있는 소리 몇 개와 방향 없는 바탕 소리로 배분한다. 배분은 에너지 합을 바꾸지 않는다:
// 모든 소리의 평균제곱 합 = 청취점 LpA. 방 안은 N4 실내 경로(직접음·가려짐·구획 확산음), 방 밖은 N3 실외 경로
// (대기·지면·차폐·반사, 드라이쿨러). 재생 전용이며 계산 장부·리포트에는 쓰지 않는다.
#include "Simulation/Acoustics/NoiseIndoor.h"
#include "Simulation/Acoustics/NoiseSynth.h"

namespace VrgNoise
{
// Fan equipment only (user decision 2026-12-02): unset for a CDU (pumps, no fan).
VRG_TERMPROJ_API TOptional<EListenerSound> ListenerSoundOf(EIndoorSourceKind Kind);

// One source's mean-square contribution at the listener [Pa^2, A-weighted].
struct FListenerPath
{
	int32 Group = INDEX_NONE;          // same group = one cabinet / unit, mixed into one spatial voice
	EListenerSound Sound = EListenerSound::ServerFan;
	FVector PositionM = FVector::ZeroVector;
	double DirectPa2 = 0.0;            // direct field (0 when the line of sight is blocked)
	double DiffusePa2 = 0.0;           // reverberant field of the listener's zone (indoor only)
	double SpeedRatio = 1.0;           // fan / pump speed relative to rated, for the blade-pass tones
};

struct FListenerVoice
{
	EListenerSound Sound = EListenerSound::ServerFan;
	FVector PositionM = FVector::ZeroVector; // direct-energy weighted centre; unused for a bed voice
	double MeanSquarePa2 = 0.0;
	double SpeedRatio = 1.0;           // energy-weighted speed of the sources in the voice
	int32 Group = INDEX_NONE;          // INDEX_NONE for a bed (non-spatial) voice
	bool bSpatial = false;
};

struct FListenerMix
{
	TArray<FListenerVoice> Voices;     // spatial voices first (loudest first), then one bed voice per sound with energy
	double TotalPa2 = 0.0;
	TOptional<double> TotalDb;         // LpA [dB re 20 uPa]
	double SpatialPa2 = 0.0;
	int32 Sources = 0;                 // running sources with a level that reached the listener
	int32 MissingSources = 0;          // running sources without a level (e.g. CDU rating not set)
	int32 BlockedDirectSources = 0;
	int32 ClampedNearSources = 0;      // closer than the source's point-source radius: distance clamped (audio only)
	bool bInRoom = false;
	bool bOutdoor = false;             // listener outside the room's air domain
	bool bPlantRunning = false;        // drycoolers are only modelled while vrg.Plant.Enable runs the plant
	double EnvelopePa2 = 0.0;          // part heard through the walls/roof (indoor fans outside, drycoolers inside)
};

// Top MaxSpatialVoices groups by direct energy become spatial voices. Every other direct contribution and all
// diffuse energy go to one non-spatial bed voice per sound. Energy is preserved exactly up to rounding.
VRG_TERMPROJ_API FListenerMix MixListener(TConstArrayView<FListenerPath> Paths, int32 MaxSpatialVoices);

// Playback level: an LpA of RefDb plays at RefRms (linear full scale 1). Returns the RMS amplitude to give a
// unit-RMS generator; the result is limited to MaxRms (noise peaks reach about 4x RMS) so a loud room does not clip.
// Compression (2026-12-08, user: "방 밖 소리가 안 들린다"): playback dB below the reference is scaled by this factor
// (1 = the computed ratio exactly, 0.5 = a 40 dB drop plays as 20 dB). Order of loudness is kept; listening only.
VRG_TERMPROJ_API double PlaybackRms(double MeanSquarePa2, double RefDb, double RefRms = .25, double MaxRms = .3, double Compression = 1.0);
}
