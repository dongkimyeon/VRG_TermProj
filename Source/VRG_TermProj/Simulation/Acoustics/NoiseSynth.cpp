#include "Simulation/Acoustics/NoiseSynth.h"
#include "Simulation/Acoustics/NoiseEnvelope.h"

#include <cmath>

namespace VrgNoise
{
namespace
{
	constexpr double SynthOctaveHz[8] = {63, 125, 250, 500, 1000, 2000, 4000, 8000};

	FSoundTimbre MakeServerFan()
	{
		FSoundTimbre T;
		// ESTIMATED broadband shape (no published octave data for the San Ace 40 fans): rising to 2..4 kHz.
		const double Shape[8] = {-32, -26, -19, -12, -6, -1, 0, -3};
		FMemory::Memcpy(T.OctaveDb, Shape, sizeof(Shape));
		// Rated speeds: 9HVA 38,000; 9CRJ inlet 36,200 / outlet 32,000 min^-1. Blade count 5 is an ESTIMATE.
		T.Rotors = {{38000.0, 5, true}, {36200.0, 5, true}, {32000.0, 5, true}};
		T.Harmonics = 2;
		T.Copies = 3;
		T.DetuneSpread = .006;
		T.ToneToBroadbandDb = -3.0;   // ESTIMATE: clearly audible whine (tones can exceed the rest by 10 dB per band)
		return T;
	}
	FSoundTimbre MakeCrah()
	{
		FSoundTimbre T;
		// Liebert PCW PW035 PWL, 10012648MAN_ENG Table 24 (same values as Pcw035IndoorCrah).
		const double Shape[8] = {76.0, 80.7, 85.3, 89.0, 90.2, 86.0, 91.5, 76.1};
		FMemory::Memcpy(T.OctaveDb, Shape, sizeof(Shape));
		T.Rotors = {{1500.0, 5, true}};   // ESTIMATE: EC plug fan speed and blades
		T.Harmonics = 3;
		T.Copies = 2;
		T.DetuneSpread = .01;
		T.ToneToBroadbandDb = -14.0;
		return T;
	}
	FSoundTimbre MakeDryCooler()
	{
		FSoundTimbre T;
		// Airedale DR95 unweighted shape (same values as Liebert940EstimatedOctaves before normalisation).
		const double Shape[8] = {88, 85, 87, 84, 83, 79, 72, 64};
		FMemory::Memcpy(T.OctaveDb, Shape, sizeof(Shape));
		T.Rotors = {{900.0, 5, true}};    // ESTIMATE: large EC axial fan
		T.Harmonics = 3;
		T.Copies = 4;
		T.DetuneSpread = .015;
		T.ToneToBroadbandDb = -10.0;
		return T;
	}
	FSoundTimbre MakeEnvelope()
	{
		// Fan noise through the walls: server-fan + CRAH shapes (each peak-normalised, energy sum) minus the default
		// Rw 50 wall reduction. The wall removes the whine (tones at 3 kHz fall ~55 dB), leaving a low rumble.
		FSoundTimbre T;
		const FSoundTimbre Fan = MakeServerFan(), Crah = MakeCrah();
		double FanMax = -1e9, CrahMax = -1e9;
		for (int32 B = 0; B < 8; ++B) { FanMax = FMath::Max(FanMax, Fan.OctaveDb[B]); CrahMax = FMath::Max(CrahMax, Crah.OctaveDb[B]); }
		double Reduction[EnvelopeOctaves];
		EnvelopeReductionDb(DefaultEnvelopeRw, Reduction);
		for (int32 B = 0; B < 8; ++B)
			T.OctaveDb[B] = 10.0 * std::log10(std::pow(10.0, (Fan.OctaveDb[B] - FanMax) / 10.0) + std::pow(10.0, (Crah.OctaveDb[B] - CrahMax) / 10.0))
				- Reduction[B];
		return T;   // no tones
	}

	// RBJ band-pass (0 dB peak), one-octave bandwidth.
	void DesignBandPass(double CentreHz, double SampleRateHz, double& B0, double& B2, double& A1, double& A2)
	{
		const double W0 = 2.0 * UE_DOUBLE_PI * FMath::Min(CentreHz, .45 * SampleRateHz) / SampleRateHz;
		const double Alpha = std::sin(W0) * std::sinh(std::log(2.0) / 2.0 * 1.0 * W0 / std::sin(W0));
		const double A0 = 1.0 + Alpha;
		B0 = Alpha / A0; B2 = -Alpha / A0; A1 = -2.0 * std::cos(W0) / A0; A2 = (1.0 - Alpha) / A0;
	}
}

const FSoundTimbre& TimbreFor(EListenerSound Sound)
{
	static const FSoundTimbre Timbres[] = {MakeServerFan(), MakeCrah(), MakeDryCooler(), MakeEnvelope()};
	static_assert(UE_ARRAY_COUNT(Timbres) == int32(EListenerSound::Count), "one timbre per listener sound");
	return Timbres[FMath::Clamp(int32(Sound), 0, int32(EListenerSound::Count) - 1)];
}

void FNoiseVoiceSynth::Init(EListenerSound InSound, double SampleRateHz, uint32 Seed)
{
	*this = FNoiseVoiceSynth();
	Sound = InSound;
	SampleRate = SampleRateHz > 8000.0 && FMath::IsFinite(SampleRateHz) ? SampleRateHz : 48000.0;
	State = Seed ? Seed : 0x9E3779B9u;
	const FSoundTimbre& T = TimbreFor(Sound);

	double MaxDb = -1e9;
	for (double Db : T.OctaveDb) MaxDb = FMath::Max(MaxDb, Db);
	for (int32 B = 0; B < 8; ++B)
	{
		DesignBandPass(SynthOctaveHz[B], SampleRate, Bands[B].B0, Bands[B].B2, Bands[B].A1, Bands[B].A2);
		BandAmp[B] = SynthOctaveHz[B] < .45 * SampleRate ? std::pow(10.0, (T.OctaveDb[B] - MaxDb) / 20.0) : 0.0;
	}

	// Tone energy share m of the unit-RMS mix; each tone sin has RMS amp/sqrt(2).
	const double Ratio = std::pow(10.0, T.ToneToBroadbandDb / 10.0);
	const double ToneShare = T.Rotors.IsEmpty() ? 0.0 : Ratio / (1.0 + Ratio);
	BroadAmp = std::sqrt(1.0 - ToneShare);
	double WeightSum = 0.0;
	uint32 Detune = State;
	for (const FSoundTimbre::FRotor& Rotor : T.Rotors)
		for (int32 H = 1; H <= T.Harmonics; ++H)
			for (int32 C = 0; C < T.Copies; ++C)
			{
				Detune = Detune * 1664525u + 1013904223u;
				const double Spread = T.Copies > 1 ? T.DetuneSpread * (double(Detune >> 8) / 16777216.0 - .5) * 2.0 : 0.0;
				FTone& Tone = Tones.AddDefaulted_GetRef();
				Tone.BaseHz = Rotor.RatedRpm / 60.0 * Rotor.Blades * H * (1.0 + Spread);
				Tone.bScales = Rotor.bScalesWithSpeed;
				Tone.Amp = std::pow(10.0, -6.0 * (H - 1) / 20.0);   // -6 dB per harmonic
				Tone.Phase = double(Detune % 6283) / 1000.0;
				WeightSum += Tone.Amp * Tone.Amp;
			}
	const double ToneScale = WeightSum > 0.0 ? std::sqrt(2.0 * ToneShare / WeightSum) : 0.0;
	for (FTone& Tone : Tones) Tone.Amp *= ToneScale;

	// Normalise the broadband branch to unit RMS on a private copy (deterministic, same filters).
	FNoiseVoiceSynth Probe = *this;
	Probe.Norm = 1.0;
	Probe.BroadAmp = 1.0;
	const int32 Count = int32(SampleRate * .5);
	double Sum = 0.0;
	for (int32 I = 0; I < Count; ++I)
	{
		const double V = Probe.Broadband();
		if (I >= Count / 5) Sum += V * V;
	}
	const double Rms = std::sqrt(Sum / (Count - Count / 5));
	Norm = Rms > 0.0 ? 1.0 / Rms : 1.0;
}

float FNoiseVoiceSynth::NextWhite()
{
	State ^= State << 13; State ^= State >> 17; State ^= State << 5;   // xorshift32
	return float(double(State) / 4294967295.0 * 2.0 - 1.0);
}

double FNoiseVoiceSynth::Broadband()
{
	const double In = NextWhite();
	double Sum = 0.0;
	for (int32 B = 0; B < 8; ++B)
	{
		if (BandAmp[B] <= 0.0) continue;
		FBiquad& F = Bands[B];
		const double Y = F.B0 * In + F.B2 * F.X2 - F.A1 * F.Y1 - F.A2 * F.Y2;
		F.X2 = F.X1; F.X1 = In; F.Y2 = F.Y1; F.Y1 = Y;
		Sum += BandAmp[B] * Y;
	}
	return Sum;
}

double FNoiseVoiceSynth::ToneHz(int32 Rotor, double SpeedRatio) const
{
	const FSoundTimbre& T = TimbreFor(Sound);
	if (!T.Rotors.IsValidIndex(Rotor)) return 0.0;
	const auto& R = T.Rotors[Rotor];
	return R.RatedRpm / 60.0 * R.Blades * (R.bScalesWithSpeed ? SpeedRatio : 1.0);
}

void FNoiseVoiceSynth::Generate(float* Out, int32 NumSamples, double TargetRms, double SpeedRatio, double RampS)
{
	Render(Out, NumSamples, TargetRms, SpeedRatio, RampS, true);
}

void FNoiseVoiceSynth::Render(float* Out, int32 NumSamples, double TargetRms, double SpeedRatio, double RampS, bool bTones)
{
	if (!Out || NumSamples <= 0) return;
	if (!(TargetRms >= 0.0) || !FMath::IsFinite(TargetRms)) TargetRms = 0.0;
	if (!(SpeedRatio > 0.0) || !FMath::IsFinite(SpeedRatio)) SpeedRatio = 0.0;
	const double Smooth = RampS > 0.0 ? 1.0 - std::exp(-3.0 / (RampS * SampleRate)) : 1.0;
	const double SpeedSmooth = 1.0 - std::exp(-1.0 / (.5 * SampleRate));   // fans spin up over ~0.5 s
	const double Nyquist = .48 * SampleRate;
	for (int32 I = 0; I < NumSamples; ++I)
	{
		Gain += Smooth * (TargetRms - Gain);
		if (FMath::Abs(TargetRms - Gain) < 1e-9) Gain = TargetRms;
		Speed += SpeedSmooth * (SpeedRatio - Speed);
		double V = BroadAmp * Norm * Broadband();
		if (bTones && !Tones.IsEmpty())
		{
			// Slow +-0.2% speed wander so the whine is alive rather than a test tone.
			WobblePhase += 2.0 * UE_DOUBLE_PI * .23 / SampleRate;
			if (WobblePhase > 2.0 * UE_DOUBLE_PI) WobblePhase -= 2.0 * UE_DOUBLE_PI;
			const double Wander = 1.0 + .002 * std::sin(WobblePhase);
			for (FTone& Tone : Tones)
			{
				const double Hz = Tone.BaseHz * (Tone.bScales ? Speed * Wander : 1.0);
				if (Hz <= 0.0 || Hz >= Nyquist) continue;
				Tone.Phase += 2.0 * UE_DOUBLE_PI * Hz / SampleRate;
				if (Tone.Phase > 2.0 * UE_DOUBLE_PI) Tone.Phase -= 2.0 * UE_DOUBLE_PI;
				V += Tone.Amp * std::sin(Tone.Phase);
			}
		}
		Out[I] = float(Gain * V);
	}
}
}
