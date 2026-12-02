#pragma once

// 2026-12-02 소음 청취용 합성 소리(재생 전용, 추정 음색). 장비 종류마다 백색 잡음을 간단한 필터로 다듬어
// 출력 RMS가 약 1이 되게 정규화한다. 음 높이·대역 모양은 공개 스펙트럼을 맞춘 것이 아니라 들어서 구분되게 고른
// 추정값이다(랙·스파인 = 작은 고속 팬의 쉿 소리, CRAH = 큰 EC 팬의 낮은 바람 소리, CDU = 펌프 모터 웅 소리).
// 크기는 FListenerMix의 계산값이 정하고, 여기서는 모양만 만든다. 오디오 스레드에서 돌며 UObject를 모른다.
#include "Simulation/Acoustics/NoiseIndoor.h"

namespace VrgNoise
{
class VRG_TERMPROJ_API FNoiseVoiceSynth
{
public:
	void Init(EIndoorSourceKind Kind, double SampleRateHz, uint32 Seed);
	// Writes mono samples. TargetRms ramps linearly over RampS so voice reassignment does not click.
	void Generate(float* Out, int32 NumSamples, double TargetRms, double RampS = .08);
	double CurrentRms() const { return Gain; }

private:
	float NextWhite();
	EIndoorSourceKind Kind = EIndoorSourceKind::Rack;
	double SampleRate = 48000.0;
	uint32 State = 1;
	double Gain = 0.0;
	double Norm = 1.0;
	// One-pole states: high-pass and two low-pass stages; tone phase for the motor hum.
	double HpA = 0.0, HpPrevIn = 0.0, HpPrevOut = 0.0;
	double LpA1 = 0.0, Lp1 = 0.0;
	double LpA2 = 0.0, Lp2 = 0.0;
	double ToneHz = 0.0, ToneMix = 0.0, Phase = 0.0, ToneWobble = 0.0;
};
}
