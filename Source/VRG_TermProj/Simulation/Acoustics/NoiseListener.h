#pragma once

// 2026-12-02 소음 청취(공간음향 재생). 카메라(플레이어) 위치 한 점에서 N4 실내 모델이 주는 A 가중 평균제곱 음압을
// 음원 묶음(랙·스파인 캐비닛, CRAH, CDU)별 직접음과 확산음(잔향)으로 나눠, 방향이 있는 소리 몇 개와 방향 없는
// 바탕 소리로 배분한다. 배분은 에너지 합을 바꾸지 않는다: 모든 소리의 평균제곱 합 = 청취점 LpA(같은 경로 이득).
// 재생 전용이며 계산 장부·리포트에는 쓰지 않는다.
#include "Simulation/Acoustics/NoiseIndoor.h"

namespace VrgNoise
{
// One source's mean-square contribution at the listener [Pa^2, A-weighted].
struct FListenerPath
{
	int32 Group = INDEX_NONE;          // same group = one cabinet / unit, mixed into one spatial voice
	EIndoorSourceKind Kind = EIndoorSourceKind::Rack;
	FVector PositionM = FVector::ZeroVector;
	double DirectPa2 = 0.0;            // spherical direct field (0 when the line of sight is blocked)
	double DiffusePa2 = 0.0;           // reverberant field of the listener's zone
};

struct FListenerVoice
{
	EIndoorSourceKind Kind = EIndoorSourceKind::Rack;
	FVector PositionM = FVector::ZeroVector; // direct-energy weighted centre; unused for a bed voice
	double MeanSquarePa2 = 0.0;
	int32 Group = INDEX_NONE;          // INDEX_NONE for a bed (non-spatial) voice
	bool bSpatial = false;
};

struct FListenerMix
{
	TArray<FListenerVoice> Voices;     // spatial voices first (loudest first), then one bed voice per kind with energy
	double TotalPa2 = 0.0;
	TOptional<double> TotalDb;         // LpA [dB re 20 uPa]
	double SpatialPa2 = 0.0;
	int32 Sources = 0;                 // running sources with a level that reached the listener
	int32 MissingSources = 0;          // running sources without a level (e.g. CDU rating not set)
	int32 BlockedDirectSources = 0;
	int32 ClampedNearSources = 0;      // closer than the source's point-source radius: distance clamped (audio only)
	bool bInRoom = false;
};

// Top MaxSpatialVoices groups by direct energy become spatial voices. Every other direct contribution and all
// diffuse energy go to one non-spatial bed voice per source kind. Energy is preserved exactly up to rounding.
VRG_TERMPROJ_API FListenerMix MixListener(TConstArrayView<FListenerPath> Paths, int32 MaxSpatialVoices);

// Playback level: an LpA of RefDb plays at RefRms (linear full scale 1). Returns the RMS amplitude to give a
// unit-RMS generator; the result is limited to MaxRms (noise peaks reach about 4x RMS) so a loud room does not clip.
VRG_TERMPROJ_API double PlaybackRms(double MeanSquarePa2, double RefDb, double RefRms = .25, double MaxRms = .3);
}
