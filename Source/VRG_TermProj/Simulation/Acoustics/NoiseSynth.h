#pragma once

// 2026-12-02 소음 청취용 합성 소리(재생 전용). 소리 종류마다 (1) 옥타브 대역(63 Hz~8 kHz) 띠 잡음과
// (2) 회전수에 따라 움직이는 날개 통과음(BPF = rpm/60 × 날개 수)과 그 배음을 섞고, 출력 RMS를 1로 정규화한다.
// 크기는 FListenerMix의 계산값이 정하고 여기서는 모양만 만든다. 오디오 스레드에서 돌며 UObject를 모른다.
//
// 근거(2026-12-02 조사, docs/기록/10_소음.md):
//  - 서버 팬 = 모델의 San Ace 40 mm 팬. 9HVA0412P3J001 정격 38,000 min^-1(Sanyo Denki 기술 보고 No.50),
//    9CRJ0412P5J001 반전 2단 흡입 36,200 / 토출 32,000 min^-1(유통사 사양표). 날개 수는 공개 자료가 없어 5매(추정).
//    → 정격에서 BPF 약 2.7~3.2 kHz, 2배음 5~6 kHz: 서버실 특유의 높은 "삐-" 소리. 대역 모양은 공개 옥타브 자료가
//    없어 1~4 kHz 중심의 추정값. 팬 소음은 BPF와 배음의 순음 + 광대역이 일반적이고(Wikibooks Noise from Cooling Fans),
//    BPF 순음이 다른 성분보다 10 dB 이상 클 수 있다(US 8,292,593).
//  - CRAH = Liebert PCW PW035 PWL 옥타브(모델 프로필과 같은 표), 드라이쿨러 = Airedale DR95 모양(모델 N3 프로필).
//  - 벽 너머 = 서버 팬 + CRAH 모양에서 Rw 50 벽 투과손실(NoiseEnvelope)을 뺀 모양(고음이 더 많이 막힘).
#include "CoreMinimal.h"

namespace VrgNoise
{
// 2026-12-02 user decision: fan noise only (server fans, CRAH, drycooler); Envelope = fan noise heard through the
// building walls/roof (muffled: the wall stops the highs more than the lows).
enum class EListenerSound : uint8 { ServerFan, Crah, DryCooler, Envelope, Count };

struct FSoundTimbre
{
	double OctaveDb[8] = {};          // unweighted band shape 63 Hz..8 kHz (relative dB)
	struct FRotor { double RatedRpm = 0.0; int32 Blades = 0; bool bScalesWithSpeed = true; };
	TArray<FRotor> Rotors;            // one tone family per rotor (BPF and harmonics)
	int32 Harmonics = 1;              // BPF, 2xBPF, ... each -6 dB
	int32 Copies = 1;                 // slightly detuned copies: many fans of one cabinet never run at exactly one speed
	double DetuneSpread = 0.0;        // relative frequency spread of the copies
	double ToneToBroadbandDb = -100.0; // total tone energy relative to the broadband energy
};

VRG_TERMPROJ_API const FSoundTimbre& TimbreFor(EListenerSound Sound);

class VRG_TERMPROJ_API FNoiseVoiceSynth
{
public:
	void Init(EListenerSound Sound, double SampleRateHz, uint32 Seed);
	// Writes mono samples. TargetRms ramps over RampS so voice reassignment does not click. SpeedRatio scales the
	// blade-pass tones of rotors that follow the fan speed (1 = rated).
	void Generate(float* Out, int32 NumSamples, double TargetRms, double SpeedRatio = 1.0, double RampS = .08);
	double CurrentRms() const { return Gain; }
	// Frequency of the first tone of rotor R at a speed ratio [Hz] (0 when there is no such rotor).
	double ToneHz(int32 Rotor, double SpeedRatio) const;

private:
	struct FBiquad { double B0 = 0, B2 = 0, A1 = 0, A2 = 0, X1 = 0, X2 = 0, Y1 = 0, Y2 = 0; };
	struct FTone { double BaseHz = 0, Amp = 0, Phase = 0; bool bScales = true; };
	float NextWhite();
	double Broadband();
	void Render(float* Out, int32 NumSamples, double TargetRms, double SpeedRatio, double RampS, bool bTones);

	EListenerSound Sound = EListenerSound::ServerFan;
	double SampleRate = 48000.0;
	uint32 State = 1;
	double Gain = 0.0;
	double Speed = 1.0;               // smoothed speed ratio
	double Norm = 1.0;                // broadband normaliser to unit RMS
	double BroadAmp = 1.0;            // broadband share of the unit-RMS mix
	FBiquad Bands[8];
	double BandAmp[8] = {};
	TArray<FTone> Tones;
	double WobblePhase = 0.0;
};
}
