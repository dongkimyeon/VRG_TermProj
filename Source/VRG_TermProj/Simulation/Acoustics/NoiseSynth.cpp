#include "Simulation/Acoustics/NoiseSynth.h"

#include <cmath>

namespace VrgNoise
{
namespace
{
	double LowPassCoeff(double CutoffHz, double SampleRateHz)
	{
		return 1.0 - std::exp(-2.0 * UE_DOUBLE_PI * CutoffHz / SampleRateHz);
	}
	double HighPassCoeff(double CutoffHz, double SampleRateHz)
	{
		const double Rc = 1.0 / (2.0 * UE_DOUBLE_PI * CutoffHz);
		return Rc / (Rc + 1.0 / SampleRateHz);
	}
}

void FNoiseVoiceSynth::Init(EIndoorSourceKind InKind, double SampleRateHz, uint32 Seed)
{
	*this = FNoiseVoiceSynth();
	Kind = InKind;
	SampleRate = SampleRateHz > 1000.0 && FMath::IsFinite(SampleRateHz) ? SampleRateHz : 48000.0;
	State = Seed ? Seed : 0x9E3779B9u;
	// ESTIMATED timbres (playback only, not fitted to the N4 spectra).
	double HpHz = 40.0, Lp1Hz = 8000.0, Lp2Hz = 12000.0;
	switch (Kind)
	{
	case EIndoorSourceKind::Rack:
	case EIndoorSourceKind::Spine: HpHz = 400.0; Lp1Hz = 6000.0; Lp2Hz = 9000.0; ToneHz = 1750.0; ToneMix = .08; break;   // 80 mm fans
	case EIndoorSourceKind::Crah:  HpHz = 40.0;  Lp1Hz = 900.0;  Lp2Hz = 2500.0; ToneHz = 180.0;  ToneMix = .05; break;   // large EC fans
	case EIndoorSourceKind::Cdu:   HpHz = 30.0;  Lp1Hz = 350.0;  Lp2Hz = 1200.0; ToneHz = 120.0;  ToneMix = .35; break;   // pump motor hum
	}
	HpA = HighPassCoeff(HpHz, SampleRate);
	LpA1 = LowPassCoeff(Lp1Hz, SampleRate);
	LpA2 = LowPassCoeff(Lp2Hz, SampleRate);
	ToneWobble = double(Seed % 997) / 997.0 * 2.0 * UE_DOUBLE_PI;   // voices of one kind do not phase-lock

	// Normalise the noise branch to unit RMS by running the same filters on a private generator (deterministic).
	FNoiseVoiceSynth Probe = *this;
	Probe.ToneMix = 0.0;
	Probe.Norm = 1.0;
	Probe.Gain = 1.0;
	const int32 Count = int32(SampleRate * .5);
	TArray<float> Buffer;
	Buffer.SetNumUninitialized(Count);
	Probe.Generate(Buffer.GetData(), Count, 1.0, 0.0);
	double Sum = 0.0;
	for (int32 I = Count / 5; I < Count; ++I) Sum += double(Buffer[I]) * Buffer[I];   // skip the filter start-up
	const double Rms = std::sqrt(Sum / (Count - Count / 5));
	Norm = Rms > 0.0 ? 1.0 / Rms : 1.0;
}

float FNoiseVoiceSynth::NextWhite()
{
	// xorshift32: deterministic, allocation-free, audio-thread safe.
	State ^= State << 13; State ^= State >> 17; State ^= State << 5;
	return float(double(State) / 4294967295.0 * 2.0 - 1.0);
}

void FNoiseVoiceSynth::Generate(float* Out, int32 NumSamples, double TargetRms, double RampS)
{
	if (!Out || NumSamples <= 0) return;
	if (!(TargetRms >= 0.0) || !FMath::IsFinite(TargetRms)) TargetRms = 0.0;
	// Exponential approach with time constant RampS / 3 (95% after RampS); RampS <= 0 jumps.
	const double Smooth = RampS > 0.0 ? 1.0 - std::exp(-3.0 / (RampS * SampleRate)) : 1.0;
	// Noise and tone are mixed by energy so the sum keeps unit RMS: noise sqrt(1-m), tone sqrt(2m)·sin.
	const double NoiseAmp = std::sqrt(FMath::Max(0.0, 1.0 - ToneMix)) * Norm;
	const double ToneAmp = std::sqrt(2.0 * ToneMix);
	const double PhaseStep = 2.0 * UE_DOUBLE_PI * ToneHz / SampleRate;
	for (int32 I = 0; I < NumSamples; ++I)
	{
		Gain += Smooth * (TargetRms - Gain);
		if (FMath::Abs(TargetRms - Gain) < 1e-9) Gain = TargetRms;
		const double In = NextWhite();
		const double Hp = HpA * (HpPrevOut + In - HpPrevIn);
		HpPrevIn = In;
		HpPrevOut = Hp;
		Lp1 += LpA1 * (Hp - Lp1);
		Lp2 += LpA2 * (Lp1 - Lp2);
		Phase += PhaseStep;
		if (Phase > 2.0 * UE_DOUBLE_PI) Phase -= 2.0 * UE_DOUBLE_PI;
		const double Tone = ToneAmp * std::sin(Phase + .3 * std::sin(.5 * Phase + ToneWobble));
		Out[I] = float(Gain * (NoiseAmp * Lp2 + Tone));
	}
}
}
