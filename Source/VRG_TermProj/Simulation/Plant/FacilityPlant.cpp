// Fill out your copyright notice in the Description page of Project Settings.

#include "Simulation/Plant/FacilityPlant.h"
#include "Simulation/Thermal/CduHeatExchanger.h"

void FDryCoolerBank::Control(double DtS, double InK, double TotalKgs, double CpJKgK, double AirK)
{
	const double WaterWK = TotalKgs * CpJKgK;
	auto Outlet = [&](double R) { return WaterWK > 0.0 ? InK - Heat(R, InK, TotalKgs, CpJKgK, AirK) / WaterWK : InK; };
	const double Min = FMath::Clamp(MinFan, 0.0, 1.0);
	double T;
	// Air not colder than the water (2026-10-22 audit, docs/기록/09): the fans could only warm it, so the controller
	// stops them (natural convection neglected, as for a failed fan); the setpoint is not met by the coolers.
	const bool bAirNotColder = InK <= AirK;
	if (bAirNotColder) T = InK > SetpointK ? -1.0 : 0.0;
	else if (Outlet(1.0) > SetpointK) T = 1.0 + 1e-6;       // above full speed: setpoint not met
	else if (Outlet(Min) <= SetpointK) T = Min;
	else
	{
		double Lo = Min, Hi = 1.0;
		for (int32 I = 0; I < 80; ++I) { const double Mid = 0.5 * (Lo + Hi); (Outlet(Mid) > SetpointK ? Lo : Hi) = Mid; }
		T = 0.5 * (Lo + Hi);
	}
	bNotMet = T > 1.0 || T < 0.0;
	Target = FMath::Clamp(T, 0.0, 1.0);
	bOverCooling = !bAirNotColder && Target <= Min && Outlet(Min) < SetpointK - 1e-6;
	const double MaxChange = FMath::Max(RampPerS, 0.0) * DtS;
	Fan = FMath::Clamp(Target, Fan - MaxChange, Fan + MaxChange);
	if (bNotMet) NotMetS += DtS;
}

void FacilityPlantLayout::ApplyEquipmentCounts(const FPlantEquipmentCounts& Counts, FFacilityThermalSpec& Thermal, FFacilityLoopSpec& FwsLoop)
{
	if (Counts.FwsDryCoolers > 0) { Thermal.DryCoolers = Counts.FwsDryCoolers; FwsLoop.ReturnCoils = Counts.FwsDryCoolers; }
	if (Counts.CwDryCoolers > 0) Thermal.CwDryCoolers = Counts.CwDryCoolers;
	if (Counts.Chillers > 0)
	{
		Thermal.DutyChillers = FMath::Max(1, Counts.Chillers - 1);
		Thermal.StandbyChillers = Counts.Chillers - Thermal.DutyChillers;
	}
	if (Counts.TrimChillers > 0)
	{
		Thermal.TrimDutyChillers = FMath::Max(1, Counts.TrimChillers - 1);
		Thermal.TrimStandbyChillers = Counts.TrimChillers - Thermal.TrimDutyChillers;
	}
	if (Counts.FwsPumps > 0)
	{
		FwsLoop.DutyPumps = FMath::Max(1, Counts.FwsPumps - 1);
		FwsLoop.StandbyPumps = Counts.FwsPumps - FwsLoop.DutyPumps;
	}
	if (Counts.ChwPumps > 0) Thermal.ChwPumps = Counts.ChwPumps;
	if (Counts.CwPumps > 0) Thermal.CwPumps = Counts.CwPumps;
	if (Counts.Economizers > 0) Thermal.bEconomizer = true;
}

namespace
{
	// Placed pump count N of a loop: max(1, N - 1) duty + the rest standby (0 = the spec's default).
	void ApplyPumpCount(int32 N, FFacilityLoopSpec& Spec)
	{
		if (N <= 0) return;
		Spec.DutyPumps = FMath::Max(1, N - 1);
		Spec.StandbyPumps = N - Spec.DutyPumps;
	}
}

bool FFacilityPlant::Build(const FFacilityLoopSpec& LoopSpec, const FFacilityThermalSpec& InThermal, double InDesignHeatW,
	double WaterDensityKgM3, double WaterCpJKgK, const FHydraulicSolveSettings& Settings, const TArray<FPlantCrahCoil>& Crahs,
	double InChwSetpointK)
{
	bBuilt = false;
	bChw = bCw = bTrim = bEconOn = false;
	TrimCapRefW = DesignTrimW = HxUA = DesignChwW = DesignCondW = 0.0;
	Thermal = InThermal;
	WaterCp = WaterCpJKgK;
	WaterRho = WaterDensityKgM3;
	DesignHeatW = InDesignHeatW;
	ChwSetpointK = InChwSetpointK;
	State = FFacilityPlantState();
	Fws = Chw = Cw = FWaterVolumes();
	FwsBank = CwBank = FDryCoolerBank();
	CrahWaterKgs.Reset(); CrahCfUA.Reset(); CrahEqUA.Reset(); CrahCoils.Reset();
	SolveSettings = Settings;
	LastCrahW = 0.0;
	FaultLog.Reset();
	Loop = FFacilityWaterLoop();
	LoopResult = FFacilityLoopResult();
	BranchKgs.Reset();
	TotalKgs = 0.0;
	if (!DryCooler::FromCatalog(Thermal.DryCooler, FwsBank.Dc)) return false;
	// F6: shared / series put the CDU primaries on the chilled water loop (needs CRAH units and the thermal model).
	Topo = (!Thermal.bFixedSupplyTemp && Thermal.bChilledWater && Crahs.Num() > 0) ? Thermal.Topology : EPlantTopology::Separate;
	if (IsCombined())
	{
		ChillerMaxCop = Chiller::MaxCopInRange(Thermal.Chiller);
		const FChillerCurves& K = Thermal.Chiller;
		CwRiseK = K.RefCapacityW * (1.0 + 1.0 / K.RefCop) / (WaterRho * WaterCp * FMath::Max(K.RefCondenserFlowM3s, 1e-9));
		CwDesignInK = Thermal.DryCooler.RatedAirInK + Thermal.DryCooler.RatedItdK - CwRiseK;
		if (!BuildChilledWater(Crahs, Settings, LoopSpec.BranchDesignFlowM3s) || !BuildCondenser(Settings)) return false;
		const double CMin = FMath::Min(Chw.FlowWK, Cw.FlowWK), CMax = FMath::Max(Chw.FlowWK, Cw.FlowWK);
		const double Eps = Thermal.ChwDesignRiseK / (Thermal.ChwDesignRiseK + FMath::Max(Thermal.EconomizerApproachK, 0.1));
		HxUA = CMin > 0.0 ? CduHeatExchanger::NtuForEffectiveness(Eps, CMin / CMax) * CMin : 0.0;
		LoopResult = ChwResult;
		Chw.MakeupK = Cw.MakeupK = Thermal.MakeupWaterK;
		bBuilt = true;
		SyncFwsState();
		return true;
	}
	if (!Loop.Build(LoopSpec)) return false;
	Loop.GetMutableNetwork().SetFluidDensityKgM3(WaterDensityKgM3);
	LoopResult = Loop.Solve(Settings);
	if (!LoopResult.bControlConverged) return false;
	for (int32 G = 0; G < Loop.GetNumBranches(); ++G)
	{
		BranchKgs.Add(FMath::Max(Loop.GetBranchFlowM3s(G), 0.0) * WaterDensityKgM3);
		TotalKgs += BranchKgs.Last();
	}

	// Catalog selection rule: heat scales with the inlet temperature difference (ITD) at the rated flows.
	const double DesignReturnK = Thermal.SupplySetpointK + (TotalKgs > 0.0 ? DesignHeatW / (TotalKgs * WaterCp) : 0.0);
	const double DesignItdK = DesignReturnK - Thermal.DesignAmbientK;
	if (Thermal.DryCoolers > 0) FwsBank.Units = Thermal.DryCoolers;
	else if (DesignItdK > 0.0) FwsBank.Units = FMath::Max(1, FMath::CeilToInt32(DesignHeatW / (Thermal.DryCooler.RatedHeatW * DesignItdK / Thermal.DryCooler.RatedItdK) - 1e-9));
	else FwsBank.Units = FMath::Max(1, Loop.GetHandles().ReturnCoilPipes.Num());   // return colder than the design air: by flow
	// One coil per unit (2026-10-22, the rule placed units already follow): the automatic loop counted its coils by the
	// rated coil flow, the bank its units by heat, so units without a coil were drawn with no pipe. Rebuild the loop with
	// the bank's count; at design the branch flows stay the design flows (the pumps are sized to them).
	if (FwsBank.Units != Loop.GetHandles().ReturnCoilPipes.Num())
	{
		FFacilityLoopSpec OneCoilPerUnit = LoopSpec;
		OneCoilPerUnit.ReturnCoils = FwsBank.Units;
		if (!Loop.Build(OneCoilPerUnit)) return false;
		Loop.GetMutableNetwork().SetFluidDensityKgM3(WaterDensityKgM3);
		LoopResult = Loop.Solve(Settings);
		if (!LoopResult.bControlConverged) return false;
		BranchKgs.Reset();
		TotalKgs = 0.0;
		for (int32 G = 0; G < Loop.GetNumBranches(); ++G)
		{
			BranchKgs.Add(FMath::Max(Loop.GetBranchFlowM3s(G), 0.0) * WaterDensityKgM3);
			TotalKgs += BranchKgs.Last();
		}
	}
	FwsBank.SetpointK = Thermal.SupplySetpointK;
	FwsBank.MinFan = Thermal.MinFanRatio; FwsBank.RampPerS = Thermal.FanRampPerS;
	FwsBank.Fan = FwsBank.Target = FMath::Clamp(Thermal.MinFanRatio, 0.0, 1.0);

	// Water volumes as transit times at the design flow.
	const double DesignKgs = Loop.GetDesignTotalFlowM3s() * WaterDensityKgM3;
	Fws.SupplyCapJK = DesignKgs * WaterCp * FMath::Max(Thermal.SupplySideTransitS, 1.0);
	Fws.ReturnCapJK = DesignKgs * WaterCp * FMath::Max(Thermal.ReturnSideTransitS, 1.0);
	Fws.FlowWK = TotalKgs * WaterCp;
	Fws.Init(Thermal.SupplySetpointK);
	State.InitialSupplyK = State.InitialReturnK = Thermal.SupplySetpointK;

	if (!Thermal.bFixedSupplyTemp)
	{
		ChillerMaxCop = Chiller::MaxCopInRange(Thermal.Chiller);
		// Condenser water design point (shared by every chiller): the CW dry coolers are rated at EFT = air + ITD
		// (48.9 C at 35 C); the chiller's design condenser rise comes from the dataset reference flows.
		const FChillerCurves& K = Thermal.Chiller;
		const double RefCondW = K.RefCapacityW * (1.0 + 1.0 / K.RefCop);
		CwRiseK = RefCondW / (WaterRho * WaterCp * FMath::Max(K.RefCondenserFlowM3s, 1e-9));
		CwDesignInK = Thermal.DryCooler.RatedAirInK + Thermal.DryCooler.RatedItdK - CwRiseK;
		if (Thermal.bChilledWater && Crahs.Num() > 0 && !BuildChilledWater(Crahs, Settings, TArray<double>())) return false;
		// F4 trim chiller: the gap the dry coolers leave at full fans, design air and design return.
		if (Thermal.bTrimChiller)
		{
			const double ReturnD = DesignReturnK;
			const double SaveAmbient = Thermal.AmbientK;
			Thermal.AmbientK = Thermal.DesignAmbientK;
			const double OutD = Fws.FlowWK > 0.0 ? ReturnD - GetDryCoolerHeatW(1.0, ReturnD) / Fws.FlowWK : ReturnD;
			Thermal.AmbientK = SaveAmbient;
			// The coolers aim below the setpoint by the FWS pumps' rise (F5: the pumps heat the supply after them).
			const double SinkSpK = Thermal.SupplySetpointK - (Fws.FlowWK > 0.0 ? Loop.GetTotalPumpHydraulicW() / Fws.FlowWK : 0.0);
			DesignTrimW = FMath::Max(Fws.FlowWK * (OutD - SinkSpK), 0.0);
			if (DesignTrimW > 0.0)
			{
				const int32 N = FMath::Max(Thermal.TrimDutyChillers, 1);
				TrimCapRefW = DesignTrimW / (N * FMath::Max(Chiller::Biquadratic(K.CapFt, FMath::Clamp(Thermal.SupplySetpointK - 273.15, K.MinX, K.MaxX),
					FMath::Clamp(CwDesignInK - 273.15, K.MinY, K.MaxY)), 1e-6));
				if (Thermal.bRatedChillers) TrimCapRefW = K.RefCapacityW;   // product rating, not the design gap
				bTrim = true;
			}
		}
		if ((bChw || bTrim) && !BuildCondenser(Settings)) return false;
		// Economizer plate exchanger at the design flows: with the CHW as C_min it leaves EconomizerApproachK above the
		// entering CW at the design chilled water rise, eps = rise / (rise + approach).
		if (bChw && bCw)
		{
			const double CMin = FMath::Min(Chw.FlowWK, Cw.FlowWK), CMax = FMath::Max(Chw.FlowWK, Cw.FlowWK);
			const double Eps = Thermal.ChwDesignRiseK / (Thermal.ChwDesignRiseK + FMath::Max(Thermal.EconomizerApproachK, 0.1));
			HxUA = CMin > 0.0 ? CduHeatExchanger::NtuForEffectiveness(Eps, CMin / CMax) * CMin : 0.0;
		}
	}
	Fws.MakeupK = Chw.MakeupK = Cw.MakeupK = Thermal.MakeupWaterK;
	bBuilt = true;
	SyncFwsState();
	return true;
}

bool FFacilityPlant::BuildChilledWater(const TArray<FPlantCrahCoil>& Crahs, const FHydraulicSolveSettings& Settings, const TArray<double>& CduFlowsM3s)
{
	// CRAH coils: design water flow from the catalog rise; counterflow UA that removes the old design heat.
	FFacilityLoopSpec ChwSpec;
	ChwSpec.BranchHxDesignDropPa = Thermal.CrahCoilDesignDropPa;
	DesignChwW = 0.0;
	TArray<double> DesignKgs;
	for (const FPlantCrahCoil& C : Crahs)
	{
		if (!(C.AirWK > 0.0) || !(C.DesignDutyW > 0.0)) return false;
		const double Kgs = C.DesignDutyW / (WaterCp * Thermal.ChwDesignRiseK);
		DesignKgs.Add(Kgs);
		ChwSpec.BranchDesignFlowM3s.Add(Kgs / WaterRho);
		DesignChwW += C.DesignDutyW;
		const double WaterWK = Kgs * WaterCp, CMin = FMath::Min(C.AirWK, WaterWK), CMax = FMath::Max(C.AirWK, WaterWK);
		const double Eps = C.DesignAirEps * C.AirWK / CMin;
		if (!(Eps > 0.0 && Eps < 1.0)) return false;
		CrahCfUA.Add(CduHeatExchanger::NtuForEffectiveness(Eps, CMin / CMax) * CMin);
	}
	// F6: the CDU primaries join the chilled water loop (shared: next to the CRAH coils; series: a second stage after
	// them). Their design flows are the exchangers' sized facility flows; the same branch sizing rule applies.
	if (CduFlowsM3s.Num() > 0)
	{
		if (Topo == EPlantTopology::Series) ChwSpec.SecondStageDesignFlowM3s = CduFlowsM3s;
		else ChwSpec.BranchDesignFlowM3s.Append(CduFlowsM3s);
	}
	// Chillers: identical units in parallel at the evaporators (the CHW loop's return coils).
	const FChillerCurves& K = Thermal.Chiller;
	const int32 NDuty = FMath::Max(Thermal.DutyChillers, 1);
	ChwSpec.ReturnCoils = NDuty;
	ChwSpec.StandbyReturnCoils = FMath::Max(Thermal.StandbyChillers, 0);   // isolated evaporators of the standby units
	ApplyPumpCount(Thermal.ChwPumps, ChwSpec);
	// The economizer's chilled water side in the return main (the CW side is added by BuildCondenser).
	if (Thermal.bEconomizer) ChwSpec.SeriesHxDesignDropPa = Thermal.EconomizerDesignDropPa;
	double ChwTotalM3s = 0.0;
	for (const double Q : ChwSpec.BranchDesignFlowM3s) ChwTotalM3s += Q;
	if (ChwSpec.SecondStageDesignFlowM3s.Num() > 0)
	{
		double Second = 0.0;
		for (const double Q : ChwSpec.SecondStageDesignFlowM3s) Second += Q;
		ChwTotalM3s = FMath::Max(ChwTotalM3s, Second);
	}
	ChwSpec.ReturnCoilRatedFlowM3s = ChwTotalM3s / NDuty;
	ChwSpec.ReturnCoilRatedDropPa = Thermal.EvaporatorDesignDropPa;
	if (!ChwLoop.Build(ChwSpec)) return false;
	ChwLoop.GetMutableNetwork().SetFluidDensityKgM3(WaterRho);
	ChwResult = ChwLoop.Solve(Settings);
	if (!ChwResult.bControlConverged) return false;
	CrahCoils = Crahs;
	RefreshChwFlows();

	// Size the reference capacity so the duty chillers together make exactly the design load at the design point:
	// the CRAH design heat plus the CHW pumps' hydraulic power that ends up in the same water (F5).
	ChillerCapRefW = (DesignChwW + (IsCombined() ? DesignHeatW : 0.0) + ChwLoop.GetTotalPumpHydraulicW()) / (NDuty * FMath::Max(Chiller::Biquadratic(K.CapFt,
		FMath::Clamp(ChwSetpointK - 273.15, K.MinX, K.MaxX), FMath::Clamp(CwDesignInK - 273.15, K.MinY, K.MaxY)), 1e-6));
	if (Thermal.bRatedChillers) ChillerCapRefW = K.RefCapacityW;   // product rating (vrg.Size.Rated), not exact sizing
	const double TransitS = FMath::Max(Thermal.SupplySideTransitS, 1.0), TransitR = FMath::Max(Thermal.ReturnSideTransitS, 1.0);
	Chw.SupplyCapJK = ChwTotalM3s * WaterRho * WaterCp * TransitS;
	Chw.ReturnCapJK = ChwTotalM3s * WaterRho * WaterCp * TransitR;
	Chw.Init(ChwSetpointK);
	bChw = true;
	return true;
}

bool FFacilityPlant::BuildCondenser(const FHydraulicSolveSettings& Settings)
{
	const FChillerCurves& K = Thermal.Chiller;
	bool bOutside = false;
	const int32 NChw = bChw ? FMath::Max(Thermal.DutyChillers, 1) : 0;
	const int32 NTrim = bTrim ? FMath::Max(Thermal.TrimDutyChillers, 1) : 0;
	const double ChwCondW = bChw ? (DesignChwW + (IsCombined() ? DesignHeatW : 0.0) + ChwLoop.GetTotalPumpHydraulicW()) * (1.0 + Chiller::FullLoadEir(K, ChwSetpointK - 273.15, CwDesignInK - 273.15, ChillerMaxCop, bOutside) * Chiller::Quadratic(K.EirFplr, 1.0)) : 0.0;
	const double TrimCondW = bTrim ? DesignTrimW * (1.0 + Chiller::FullLoadEir(K, Thermal.SupplySetpointK - 273.15, CwDesignInK - 273.15, ChillerMaxCop, bOutside) * Chiller::Quadratic(K.EirFplr, 1.0)) : 0.0;
	DesignCondW = ChwCondW + TrimCondW;
	if (DesignCondW <= 0.0) return false;
	FFacilityLoopSpec CwSpec;
	CwSpec.BranchHxDesignDropPa = Thermal.CondenserDesignDropPa;
	for (int32 I = 0; I < NChw; ++I) CwSpec.BranchDesignFlowM3s.Add(ChwCondW / NChw / (WaterRho * WaterCp * CwRiseK));
	for (int32 I = 0; I < NTrim; ++I) CwSpec.BranchDesignFlowM3s.Add(TrimCondW / NTrim / (WaterRho * WaterCp * CwRiseK));
	// Isolated condensers of the standby units (chillers, then trim chillers), after the duty branches.
	for (int32 I = 0; I < (bChw ? FMath::Max(Thermal.StandbyChillers, 0) : 0); ++I) CwSpec.StandbyBranchDesignFlowM3s.Add(CwSpec.BranchDesignFlowM3s[0]);
	for (int32 I = 0; I < (bTrim ? FMath::Max(Thermal.TrimStandbyChillers, 0) : 0); ++I) CwSpec.StandbyBranchDesignFlowM3s.Add(CwSpec.BranchDesignFlowM3s.Last());
	const double CwItdK = CwDesignInK + CwRiseK - Thermal.DesignAmbientK;
	ApplyPumpCount(Thermal.CwPumps, CwSpec);
	if (bChw && Thermal.bEconomizer) { CwSpec.SeriesHxDesignDropPa = Thermal.EconomizerDesignDropPa; CwSpec.bSeriesHxOnSupply = true; }
	CwBank.Units = Thermal.CwDryCoolers > 0 ? Thermal.CwDryCoolers
		: FMath::Max(1, FMath::CeilToInt32(DesignCondW / (Thermal.DryCooler.RatedHeatW * FMath::Max(CwItdK, 0.1) / Thermal.DryCooler.RatedItdK) - 1e-9));
	CwSpec.ReturnCoils = CwBank.Units;
	if (!CwLoop.Build(CwSpec)) return false;
	CwLoop.GetMutableNetwork().SetFluidDensityKgM3(WaterRho);
	CwResult = CwLoop.Solve(Settings);
	if (!CwResult.bControlConverged) return false;
	CwKgs = 0.0;
	for (int32 I = 0; I < CwLoop.GetNumBranches(); ++I) CwKgs += FMath::Max(CwLoop.GetBranchFlowM3s(I), 0.0) * WaterRho;
	CwBank.Dc = FwsBank.Dc;
	CwBank.SetpointK = Thermal.CwSupplySetpointK;
	CwBank.MinFan = Thermal.MinFanRatio; CwBank.RampPerS = Thermal.FanRampPerS;
	CwBank.Fan = CwBank.Target = FMath::Clamp(Thermal.MinFanRatio, 0.0, 1.0);
	const double TransitS = FMath::Max(Thermal.SupplySideTransitS, 1.0), TransitR = FMath::Max(Thermal.ReturnSideTransitS, 1.0);
	const double CwDesignKgs = CwLoop.GetDesignTotalFlowM3s() * WaterRho;
	Cw.SupplyCapJK = CwDesignKgs * WaterCp * TransitS;
	Cw.ReturnCapJK = CwDesignKgs * WaterCp * TransitR;
	Cw.FlowWK = CwKgs * WaterCp;
	Cw.Init(Thermal.CwSupplySetpointK);
	bCw = true;
	return true;
}

double FFacilityPlant::EconomizerHeatW(double ChwInK, double CwInK) const
{
	if (!bChw || !bCw || HxUA <= 0.0 || ChwInK <= CwInK) return 0.0;
	const double Hot = Chw.FlowWK, Cold = Cw.FlowWK;
	const double CMin = FMath::Min(Hot, Cold), CMax = FMath::Max(Hot, Cold);
	if (CMin <= UE_DOUBLE_SMALL_NUMBER) return 0.0;
	return CduHeatExchanger::CounterflowEffectiveness(HxUA / CMin, CMin / CMax) * CMin * (ChwInK - CwInK);
}

double FFacilityPlant::CrahAirEffectiveness(int32 Unit, double WaterKgs) const
{
	if (!CrahCoils.IsValidIndex(Unit) || !CrahCfUA.IsValidIndex(Unit)) return 0.0;
	const double WaterWK = FMath::Max(WaterKgs, 0.0) * WaterCp, AirWK = CrahCoils[Unit].AirWK;
	const double CMin = FMath::Min(AirWK, WaterWK), CMax = FMath::Max(AirWK, WaterWK);
	if (CMin <= UE_DOUBLE_SMALL_NUMBER || AirWK <= 0.0) return 0.0;   // D2: no water, the coil does nothing
	return CduHeatExchanger::CounterflowEffectiveness(CrahCfUA[Unit] / CMin, CMin / CMax) * CMin / AirWK;
}

void FFacilityPlant::RefreshChwFlows()
{
	CrahWaterKgs.Reset(); CrahEqUA.Reset();
	// The loop flow is what the pumps move (one stage: the sum of the branches; series: the second stage incl. bypass).
	// F6b: minus what leaks on the way, so ChwKgs is the flow through the evaporators (exactly the pump flow without leaks).
	const double LeakS = ChwLoop.GetSupplySideLeakM3s() * WaterRho, LeakR = ChwLoop.GetReturnSideLeakM3s() * WaterRho;
	ChwKgs = ChwLoop.GetTotalPumpFlowM3s() * WaterRho - LeakS - LeakR;
	Chw.LeakSupplyWK = LeakS * WaterCp; Chw.LeakReturnWK = LeakR * WaterCp;
	if (IsCombined())
	{
		// CDU primaries are the branches after the CRAH coils (shared: same stage, series: second stage).
		BranchKgs.Reset();
		TotalKgs = 0.0;
		for (int32 B = CrahCoils.Num(); B < ChwLoop.GetNumBranches(); ++B)
		{
			BranchKgs.Add(FMath::Max(ChwLoop.GetBranchFlowM3s(B), 0.0) * WaterRho);
			TotalKgs += BranchKgs.Last();
		}
	}
	for (int32 U = 0; U < CrahCoils.Num(); ++U)
	{
		const double Kgs = FMath::Max(ChwLoop.GetBranchFlowM3s(U), 0.0) * WaterRho;
		CrahWaterKgs.Add(Kgs);
		// Equivalent UA for the solver's eps = 1 - exp(-UA/C_air): the same air-side effectiveness as the real coil.
		const double EpsAir = FMath::Min(CrahAirEffectiveness(U, Kgs), 1.0 - 1e-12);
		CrahEqUA.Add(-CrahCoils[U].AirWK * FMath::Loge(1.0 - EpsAir));
	}
	Chw.FlowWK = ChwKgs * WaterCp;
}

void FFacilityPlant::RefreshFwsFlows()
{
	if (IsCombined() || !Loop.IsBuilt()) return;
	BranchKgs.Reset();
	TotalKgs = 0.0;
	for (int32 G = 0; G < Loop.GetNumBranches(); ++G)
	{
		BranchKgs.Add(FMath::Max(Loop.GetBranchFlowM3s(G), 0.0) * WaterRho);
		TotalKgs += BranchKgs.Last();
	}
	// The dry coolers carry what the CDU branches return minus what leaks on the return side.
	const double LeakS = Loop.GetSupplySideLeakM3s() * WaterRho, LeakR = Loop.GetReturnSideLeakM3s() * WaterRho;
	TotalKgs = FMath::Max(TotalKgs - LeakR, 0.0);
	Fws.FlowWK = TotalKgs * WaterCp;
	Fws.LeakSupplyWK = LeakS * WaterCp; Fws.LeakReturnWK = LeakR * WaterCp;
}

void FFacilityPlant::RefreshCwFlows()
{
	if (!bCw) return;
	CwKgs = 0.0;
	for (int32 I = 0; I < CwLoop.GetNumBranches(); ++I) CwKgs += FMath::Max(CwLoop.GetBranchFlowM3s(I), 0.0) * WaterRho;
	const double LeakS = CwLoop.GetSupplySideLeakM3s() * WaterRho, LeakR = CwLoop.GetReturnSideLeakM3s() * WaterRho;
	CwKgs = FMath::Max(CwKgs - LeakR, 0.0);
	Cw.FlowWK = CwKgs * WaterCp;
	Cw.LeakSupplyWK = LeakS * WaterCp; Cw.LeakReturnWK = LeakR * WaterCp;
}

bool FFacilityPlant::HasLoop(EPlantLoopId Id) const
{
	return GetLoopFor(Id) != nullptr;
}

const FFacilityWaterLoop* FFacilityPlant::GetLoopFor(EPlantLoopId Id) const
{
	if (!bBuilt) return nullptr;
	switch (Id)
	{
	case EPlantLoopId::Fws: return !IsCombined() && Loop.IsBuilt() ? &Loop : nullptr;
	case EPlantLoopId::Chw: return bChw ? &ChwLoop : nullptr;
	case EPlantLoopId::Cw: return bCw ? &CwLoop : nullptr;
	}
	return nullptr;
}

FFacilityWaterLoop* FFacilityPlant::MutableLoopFor(EPlantLoopId Id)
{
	return const_cast<FFacilityWaterLoop*>(GetLoopFor(Id));
}

void FFacilityPlant::ResolveLoop(EPlantLoopId Id)
{
	switch (Id)
	{
	case EPlantLoopId::Fws: LoopResult = Loop.Solve(SolveSettings); RefreshFwsFlows(); break;
	case EPlantLoopId::Chw: ChwResult = ChwLoop.Solve(SolveSettings); RefreshChwFlows(); if (IsCombined()) LoopResult = ChwResult; break;
	case EPlantLoopId::Cw: CwResult = CwLoop.Solve(SolveSettings); RefreshCwFlows(); break;
	}
}

FPlantFaultReport FFacilityPlant::BeginFault(EPlantLoopId Id, const FString& What, double TimeS) const
{
	FPlantFaultReport R;
	R.TimeS = TimeS; R.What = What; R.Loop = Id;
	if (const FFacilityWaterLoop* L = GetLoopFor(Id))
	{
		for (int32 B = 0; B < L->GetNumBranches(); ++B) R.BranchBeforeM3s.Add(L->GetBranchFlowM3s(B));
		const FFacilityLoopResult& Res = Id == EPlantLoopId::Fws ? LoopResult : Id == EPlantLoopId::Chw ? ChwResult : CwResult;
		R.PumpSpeedBefore = Res.PumpSpeedRatio;
		R.PumpsRunningBefore = L->GetNumRunningPumps();
	}
	return R;
}

void FFacilityPlant::EndFault(FPlantFaultReport& R)
{
	const FFacilityWaterLoop* L = GetLoopFor(R.Loop);
	if (L == nullptr) return;
	const FFacilityLoopResult& Res = R.Loop == EPlantLoopId::Fws ? LoopResult : R.Loop == EPlantLoopId::Chw ? ChwResult : CwResult;
	R.PumpSpeedAfter = Res.PumpSpeedRatio;
	R.PumpsRunningAfter = L->GetNumRunningPumps();
	R.bPumpsSaturated = Res.bSpeedSaturatedHigh || Res.bNoPumpRunning;
	R.bControlConverged = Res.bControlConverged;
	R.LeakM3s = L->GetSupplySideLeakM3s() + L->GetReturnSideLeakM3s();
	R.AffectedBranches = 0;
	for (int32 B = 0; B < L->GetNumBranches(); ++B)
	{
		R.BranchAfterM3s.Add(L->GetBranchFlowM3s(B));
		const double Before = R.BranchBeforeM3s.IsValidIndex(B) ? R.BranchBeforeM3s[B] : 0.0;
		const double Ref = FMath::Max(FMath::Abs(Before), L->GetDesignTotalFlowM3s() / FMath::Max(L->GetNumBranches(), 1));
		if (FMath::Abs(R.BranchAfterM3s.Last() - Before) > 1e-6 * Ref) ++R.AffectedBranches;
	}
	FaultLog.Add(R);
}

int32 FFacilityPlant::AddLeak(EPlantLoopId Id, EPlantLeakSite Site, int32 Branch, double HoleDiameterM, double TimeS)
{
	FFacilityWaterLoop* L = MutableLoopFor(Id);
	if (L == nullptr) return INDEX_NONE;
	static const TCHAR* Sites[] = { TEXT("supply header"), TEXT("return header"), TEXT("branch supply"), TEXT("branch return") };
	FPlantFaultReport R = BeginFault(Id, FString::Printf(TEXT("%s leak %s%s %.1f mm"), LoopName(Id), Sites[uint8(Site) & 3],
		(Site == EPlantLeakSite::BranchSupply || Site == EPlantLeakSite::BranchReturn) ? *FString::Printf(TEXT(" %d"), Branch) : TEXT(""), HoleDiameterM * 1e3), TimeS);
	const int32 K = L->AddLeak(Site, Branch, HoleDiameterM);
	if (K == INDEX_NONE) return INDEX_NONE;
	ResolveLoop(Id);
	EndFault(R);
	return K;
}

int32 FFacilityPlant::SetLeakAt(EPlantLoopId Id, EPlantLeakSite Site, int32 Branch, double HoleDiameterM, double TimeS)
{
	FFacilityWaterLoop* L = MutableLoopFor(Id);
	if (L == nullptr || !(HoleDiameterM >= 0.0)) return INDEX_NONE;
	const int32 Existing = L->FindLeak(Site, Branch);
	if (Existing == INDEX_NONE) return HoleDiameterM > 0.0 ? AddLeak(Id, Site, Branch, HoleDiameterM, TimeS) : INDEX_NONE;
	// W1: the same site again changes its hole (repair = 0); the reach is the re-solved network's as for any fault (D4).
	static const TCHAR* Sites[] = { TEXT("supply header"), TEXT("return header"), TEXT("branch supply"), TEXT("branch return") };
	FPlantFaultReport R = BeginFault(Id, FString::Printf(TEXT("%s leak %s%s -> %.1f mm"), LoopName(Id), Sites[uint8(Site) & 3],
		(Site == EPlantLeakSite::BranchSupply || Site == EPlantLeakSite::BranchReturn) ? *FString::Printf(TEXT(" %d"), Branch) : TEXT(""), HoleDiameterM * 1e3), TimeS);
	L->SetLeakDiameterM(Existing, HoleDiameterM);
	ResolveLoop(Id);
	EndFault(R);
	return Existing;
}

void FFacilityPlant::ClearLeaks(double TimeS)
{
	for (const EPlantLoopId Id : { EPlantLoopId::Fws, EPlantLoopId::Chw, EPlantLoopId::Cw })
	{
		FFacilityWaterLoop* L = MutableLoopFor(Id);
		if (L == nullptr || !L->HasOpenLeak()) continue;
		FPlantFaultReport R = BeginFault(Id, FString::Printf(TEXT("%s leaks cleared"), LoopName(Id)), TimeS);
		L->ClearLeaks();
		ResolveLoop(Id);
		EndFault(R);
	}
}

bool FFacilityPlant::TripPump(EPlantLoopId Id, int32 Pump, double TimeS)
{
	FFacilityWaterLoop* L = MutableLoopFor(Id);
	if (L == nullptr || Pump < 0 || Pump >= L->GetHandles().Pumps.Num() || L->IsPumpTripped(Pump)) return false;
	FPlantFaultReport R = BeginFault(Id, FString::Printf(TEXT("%s pump %d trip"), LoopName(Id), Pump), TimeS);
	const int32 Started = L->TripPump(Pump);
	if (Started != INDEX_NONE) R.What += FString::Printf(TEXT(", standby %d started"), Started);
	ResolveLoop(Id);
	EndFault(R);
	return true;
}

void FFacilityPlant::SetTrippedChillers(int32 Count, bool bTrimChillers, double TimeS)
{
	const int32 Units = bTrimChillers ? Thermal.TrimDutyChillers + Thermal.TrimStandbyChillers : Thermal.DutyChillers + Thermal.StandbyChillers;
	int32& Tripped = bTrimChillers ? State.TrippedTrimChillers : State.TrippedChillers;
	Tripped = FMath::Clamp(Count, 0, Units);
	// Thermal only (the evaporators stay in the network, see F3): no flow change, so the report has no branch rows.
	FPlantFaultReport R;
	R.TimeS = TimeS; R.Loop = bTrimChillers ? EPlantLoopId::Fws : EPlantLoopId::Chw;
	R.What = FString::Printf(TEXT("%s chillers out of service %d / %d"), bTrimChillers ? TEXT("trim") : TEXT("CHW"), Tripped, Units);
	FaultLog.Add(R);
}

bool FFacilityPlant::SetTrippedDryCoolers(EPlantLoopId Id, int32 Count, double TimeS)
{
	if (Id == EPlantLoopId::Chw || !HasLoop(Id)) return false;
	FDryCoolerBank& Bank = Id == EPlantLoopId::Fws ? FwsBank : CwBank;
	Bank.Tripped = FMath::Clamp(Count, 0, Bank.Units);
	FPlantFaultReport R;
	R.TimeS = TimeS; R.Loop = Id;
	R.What = FString::Printf(TEXT("%s dry cooler fans failed %d / %d"), LoopName(Id), Bank.Tripped, Bank.Units);
	FaultLog.Add(R);
	return true;
}

double FFacilityPlant::CrahOpeningFor(int32 Unit, double IntakeK, double TargetK, bool& bSaturated) const
{
	bSaturated = false;
	const double SupplyK = Chw.SupplyK;
	if (IntakeK <= TargetK || IntakeK <= SupplyK) return 0.0;          // already at or below target: no cooling wanted
	const double Need = (IntakeK - TargetK) / (IntakeK - SupplyK);
	// Full-open flow under ideal header differential control: Q = sqrt(dp / R_branch(1)).
	// F6: the differential this branch actually sees at the last solve (the header setpoint for one stage).
	const double Dp = FMath::Max(ChwLoop.GetBranchDeltaPPa(Unit), 1.0);
	const double RFull = ChwLoop.BranchResistancePaS2M6(Unit, 1.0);
	const double MaxKgs = FMath::Sqrt(Dp / RFull) * WaterRho;
	if (CrahAirEffectiveness(Unit, MaxKgs) <= Need) { bSaturated = true; return 1.0; }
	double Lo = 0.0, Hi = MaxKgs;
	for (int32 I = 0; I < 100; ++I) { const double Mid = 0.5 * (Lo + Hi); (CrahAirEffectiveness(Unit, Mid) < Need ? Lo : Hi) = Mid; }
	const double Q = 0.5 * (Lo + Hi) / WaterRho;
	if (Q <= 0.0) return 0.0;
	// R_valve(x) = R_branch - R_rest = dp / Q^2 - R_rest;  R_valve(x) = R_open Rv^(2 (1 - x))  ->  x.
	const double ROpen = ChwLoop.ValveResistancePaS2M6(Unit, 1.0);
	const double RRest = RFull - ROpen;
	const double RValve = Dp / (Q * Q) - RRest;
	if (RValve <= ROpen) return 1.0;
	const double Rv = FMath::Max(ChwLoop.GetSpec().ValveRangeability, 1.0 + 1e-9);
	return FMath::Clamp(1.0 - FMath::Loge(RValve / ROpen) / (2.0 * FMath::Loge(Rv)), 0.0, 1.0);
}

bool FFacilityPlant::ControlCduValves(double DtS, const TArray<double>& TargetM3s, const TArray<bool>& ControlEnabled)
{
	if (!bBuilt || Topo != EPlantTopology::Separate || TargetM3s.Num() > Loop.GetNumBranches() || ControlEnabled.Num() != TargetM3s.Num()) return false;
	const double MaxStep = Thermal.ValveStrokeS > 0.0 ? DtS / Thermal.ValveStrokeS : 1.0;
	const double Rv = FMath::Max(Loop.GetSpec().ValveRangeability, 1.0 + 1e-9);
	bool bChanged = false;
	for (int32 G = 0; G < TargetM3s.Num(); ++G)
	{
		if (!ControlEnabled[G]) continue;
		// Same inverse as the CRAH valves: full-open flow Q = sqrt(dp / R_branch(1)); R_valve(x) = R_open Rv^(2 (1 - x)).
		const double Q = FMath::Max(TargetM3s[G], 0.0);
		const double Dp = FMath::Max(Loop.GetBranchDeltaPPa(G), 1.0);
		const double RFull = Loop.BranchResistancePaS2M6(G, 1.0);
		double Target = 0.0;
		if (Q >= FMath::Sqrt(Dp / RFull)) Target = 1.0;
		else if (Q > 0.0)
		{
			const double ROpen = Loop.ValveResistancePaS2M6(G, 1.0);
			const double RValve = Dp / (Q * Q) - (RFull - ROpen);
			Target = RValve <= ROpen ? 1.0 : FMath::Clamp(1.0 - FMath::Loge(RValve / ROpen) / (2.0 * FMath::Loge(Rv)), 0.0, 1.0);
		}
		const double Now = Loop.GetValveOpening(G);
		const double Next = FMath::Clamp(Target, Now - MaxStep, Now + MaxStep);
		if (Next != Now) { Loop.SetValveOpening(G, Next); bChanged = true; }
	}
	if (bChanged)
	{
		LoopResult = Loop.Solve(SolveSettings);
		RefreshFwsFlows();
	}
	return bChanged;
}

bool FFacilityPlant::ControlCrahValves(double DtS, const TArray<double>& IntakeMixK, const TArray<bool>& ControlEnabled)
{
	State.bCrahReadingsMissing = false;
	if (!IsChilledWaterActive() || !Thermal.bCrahValveControl || IntakeMixK.Num() != CrahCoils.Num()
  || (!ControlEnabled.IsEmpty() && ControlEnabled.Num()!=CrahCoils.Num())) return false;
	const double MaxStep = Thermal.ValveStrokeS > 0.0 ? DtS / Thermal.ValveStrokeS : 1.0;
	bool bChanged = false;
	int32 Full = 0, Shut = 0;
	for (int32 U = 0; U < CrahCoils.Num(); ++U)
	{
		if (CrahCoils[U].CoilLeavingSetpointK <= 0.0) continue;
  // No valid forced-air reading when electrically off. Hold the existing valve;
  // shutdown is not automatic hydraulic isolation. Other units keep normal control.
  if(!ControlEnabled.IsEmpty() && !ControlEnabled[U]) {const double Opening=ChwLoop.GetValveOpening(U);Full+=Opening>=1.0?1:0;Shut+=Opening<=0.0?1:0;continue;}
		bool bSat = false;
		const double Target = CrahOpeningFor(U, IntakeMixK[U], CrahCoils[U].CoilLeavingSetpointK, bSat);
		const double Now = ChwLoop.GetValveOpening(U);
		const double Next = FMath::Clamp(Target, Now - MaxStep, Now + MaxStep);
		if (Next != Now) { ChwLoop.SetValveOpening(U, Next); bChanged = true; }
		Full += Next >= 1.0 ? 1 : 0;
		Shut += Next <= 0.0 ? 1 : 0;
	}
	State.CrahValvesFullOpen = Full; State.CrahValvesShut = Shut;
	if (bChanged)
	{
		ChwResult = ChwLoop.Solve(SolveSettings);
		RefreshChwFlows();
	}
	return bChanged;
}

void FFacilityPlant::SyncFwsState()
{
	State.SupplyK = Fws.SupplyK; State.ReturnK = Fws.ReturnK;
	State.FanRatio = FwsBank.Fan; State.FanTargetRatio = FwsBank.Target;
	State.bSetpointNotMet = FwsBank.bNotMet; State.bOverCooling = FwsBank.bOverCooling; State.SetpointNotMetS = FwsBank.NotMetS;
	State.DryCoolerOutK = Fws.FlowWK > 0.0 ? Fws.ReturnK - GetDryCoolerHeatW(FwsBank.Fan, Fws.ReturnK) / Fws.FlowWK : Fws.ReturnK;
	State.ChwSupplyK = Chw.SupplyK; State.ChwReturnK = Chw.ReturnK; State.CwSupplyK = Cw.SupplyK; State.CwReturnK = Cw.ReturnK;
}

double FFacilityPlant::GetDryCoolerHeatW(double FanRatio, double ReturnK) const
{
	return FwsBank.Heat(FanRatio, ReturnK, TotalKgs, WaterCp, Thermal.AmbientK);
}

double FFacilityPlant::DryCoolerOutletK(double FanRatio) const
{
	return Fws.FlowWK > 0.0 ? Fws.ReturnK - GetDryCoolerHeatW(FanRatio, Fws.ReturnK) / Fws.FlowWK : Fws.ReturnK;
}

void FFacilityPlant::Step(double DtS, const TArray<double>& BranchDutyW, double CrahDutyW)
{
	if (!IsThermalActive() || DtS <= 0.0) return;
	double DutyW = 0.0;
	for (int32 G = 0; G < BranchDutyW.Num() && G < BranchKgs.Num(); ++G) DutyW += BranchDutyW[G];
	const double CrahW = bChw ? CrahDutyW : 0.0;

	// F5: plant pumps (operating points fixed between control changes): hydraulic power into each loop's supply volume.
	const double FwsPumpE = Loop.GetTotalPumpElectricW(), FwsPumpH = Loop.GetTotalPumpHydraulicW();
	const double ChwPumpE = bChw ? ChwLoop.GetTotalPumpElectricW() : 0.0, ChwPumpH = bChw ? ChwLoop.GetTotalPumpHydraulicW() : 0.0;
	const double CwPumpE = bCw ? CwLoop.GetTotalPumpElectricW() : 0.0, CwPumpH = bCw ? CwLoop.GetTotalPumpHydraulicW() : 0.0;
	const double PumpE = FwsPumpE + ChwPumpE + CwPumpE, PumpH = FwsPumpH + ChwPumpH + CwPumpH;
	State.PumpHydraulicW = PumpH;
	State.FwsPumpHydraulicW = FwsPumpH; State.ChwPumpHydraulicW = ChwPumpH; State.CwPumpHydraulicW = CwPumpH;
	// The setpoints are for the supply AFTER the pumps (where a plant measures it): the coolers aim below by the pumps' rise.
	const double FwsSinkSpK = Thermal.SupplySetpointK - (Fws.FlowWK > 0.0 ? FwsPumpH / Fws.FlowWK : 0.0);
	const double ChwSinkSpK = ChwSetpointK - (bChw && Chw.FlowWK > 0.0 ? ChwPumpH / Chw.FlowWK : 0.0);
	const double CwPumpRiseK = bCw && Cw.FlowWK > 0.0 ? CwPumpH / Cw.FlowWK : 0.0;

	// Controls from the state at the start of the step.
	if (!IsCombined())
	{
		FwsBank.SetpointK = FwsSinkSpK;
		FwsBank.Control(DtS, Fws.ReturnK, TotalKgs, WaterCp, Thermal.AmbientK);
	}
	// F6 shared / series: the CDU duties enter the chilled water return with the CRAH heat.
	const double ChwInW = CrahW + (IsCombined() ? DutyW : 0.0);
	// Economizer switch with hysteresis; while on, the CW fans aim below the CHW setpoint (as cold as is useful).
	if (bChw && bCw && Thermal.bEconomizer)
	{
		// Both ways on what the CW dry coolers could make at full fans (not the present CW, which the fans hold at their
		// own setpoint while the economizer is off): on when that is clearly below the CHW return, off when it no
		// longer is by the smaller margin. The decision follows the outdoor air, not the loop's own transient.
		const double CwBestK = Cw.FlowWK > 0.0 ? Cw.ReturnK - CwBank.Heat(1.0, Cw.ReturnK, CwKgs, WaterCp, Thermal.AmbientK) / Cw.FlowWK : Cw.ReturnK;
		const bool bWas = bEconOn;
		if (!bEconOn && Chw.ReturnK - CwBestK > Thermal.EconomizerOnMarginK) bEconOn = true;
		else if (bEconOn && Chw.ReturnK - CwBestK < Thermal.EconomizerOffMarginK) bEconOn = false;
		if (bEconOn != bWas) ++State.EconomizerSwitches;
	}
	else bEconOn = false;
	if (bCw)
	{
		// Economizer on: CW aimed below the CHW target by the approach plus the switch-on margin (room for the exchanger to
		// carry the whole load when the air allows it; the chillers trim only what the air cannot give).
		CwBank.SetpointK = (bEconOn ? ChwSinkSpK - Thermal.EconomizerApproachK - Thermal.EconomizerOnMarginK : Thermal.CwSupplySetpointK) - CwPumpRiseK;
		CwBank.Control(DtS, Cw.ReturnK, CwKgs, WaterCp, Thermal.AmbientK);
	}
	// A chiller starts for a request above 0.1 % of one unit's capacity (deadband against numerical crumbs; ESTIMATE).
	auto Stage = [](double Request, double UnitCap, int32 Max) { return Max > 0 && Request > 1e-3 * UnitCap && UnitCap > 0.0 ? FMath::Clamp(FMath::CeilToInt32(Request / UnitCap - 1e-9), 1, Max) : 0; };
	// F6b: at most the duty count runs, out of the healthy units (a standby replaces a failed duty chiller).
	const int32 MaxChw = FMath::Min(FMath::Max(Thermal.DutyChillers, 1), Thermal.DutyChillers + Thermal.StandbyChillers - State.TrippedChillers);
	const int32 MaxTrim = FMath::Min(FMath::Max(Thermal.TrimDutyChillers, 1), Thermal.TrimDutyChillers + Thermal.TrimStandbyChillers - State.TrippedTrimChillers);
	int32 Running = 0, Trim = 0;
	if (bChw)
	{
		const double After = Chw.ReturnK - (bEconOn ? EconomizerHeatW(Chw.ReturnK, Cw.SupplyK) / FMath::Max(Chw.FlowWK, 1e-30) : 0.0);
		Running = Stage(FMath::Max(Chw.FlowWK * (After - ChwSinkSpK), 0.0),
			Chiller::CapacityW(Thermal.Chiller, ChillerCapRefW, ChwSinkSpK - 273.15, Cw.SupplyK - 273.15), MaxChw);
	}
	if (bTrim)
	{
		const double After = Fws.FlowWK > 0.0 ? Fws.ReturnK - GetDryCoolerHeatW(FwsBank.Fan, Fws.ReturnK) / Fws.FlowWK : Fws.ReturnK;
		Trim = Stage(FMath::Max(Fws.FlowWK * (After - FwsSinkSpK), 0.0),
			Chiller::CapacityW(Thermal.Chiller, TrimCapRefW, FwsSinkSpK - 273.15, Cw.SupplyK - 273.15), MaxTrim);
	}

	// Explicit Euler for all volumes, sub-stepped below a fifth of the shortest time constant.
	double Tau = Fws.TauS();
	if (bChw) Tau = FMath::Min(Tau, Chw.TauS());
	if (bCw) Tau = FMath::Min(Tau, Cw.TauS());
	const int32 Sub = FMath::Clamp(FMath::CeilToInt32(DtS / (0.2 * Tau)), 1, 1000);
	const double H = DtS / Sub;
	double FwsW = 0.0, CwW = 0.0, LoadW = 0.0, PowerW = 0.0, TrimW = 0.0, TrimPW = 0.0, EconW = 0.0, LeakW = 0.0;
	bool bLimited = false, bOutside = false, bTrimLimited = false, bFwsNotMet = false;
	for (int32 K = 0; K < Sub; ++K)
	{
		// Order along the water: economizer, then chillers (CHW); dry coolers, then trim chiller (FWS); the CW supply
		// passes the economizer first, then the condensers (all condensers see the same entering CW).
		const double Qhx = bEconOn ? EconomizerHeatW(Chw.ReturnK, Cw.SupplyK) : 0.0;
		const double CwInK = bCw ? Cw.SupplyK + (Cw.FlowWK > 0.0 ? Qhx / Cw.FlowWK : 0.0) : 0.0;
		const double Qf = IsCombined() ? 0.0 : GetDryCoolerHeatW(FwsBank.Fan, Fws.ReturnK);
		double Qe = 0.0, W = 0.0, Qt = 0.0, Wt = 0.0, Qw = 0.0;
		if (bChw && Running > 0)
		{
			const double InK = Chw.ReturnK - Qhx / FMath::Max(Chw.FlowWK, 1e-30);
			const FChillerOperatingPoint Op = Chiller::Evaluate(Thermal.Chiller, ChillerCapRefW, ChillerMaxCop, InK, Chw.FlowWK / Running, ChwSinkSpK, CwInK);
			Qe = Running * Op.LoadW; W = Running * Op.PowerW;
			bLimited |= Op.bCapacityLimited; bOutside |= Op.bOutsideCurves;
		}
		if (bTrim && Trim > 0)
		{
			const double InK = Fws.FlowWK > 0.0 ? Fws.ReturnK - Qf / Fws.FlowWK : Fws.ReturnK;
			const FChillerOperatingPoint Op = Chiller::Evaluate(Thermal.Chiller, TrimCapRefW, ChillerMaxCop, InK, Fws.FlowWK / Trim, FwsSinkSpK, CwInK);
			Qt = Trim * Op.LoadW; Wt = Trim * Op.PowerW;
			bTrimLimited |= Op.bCapacityLimited; bOutside |= Op.bOutsideCurves;
		}
		if (bCw) Qw = CwBank.Heat(CwBank.Fan, Cw.ReturnK, CwKgs, WaterCp, Thermal.AmbientK);
		// F6b: leaking water out (relative to its make-up) at the same start-of-substep temperatures the volumes use.
		const double Ql = (!IsCombined() ? Fws.LeakHeatW() : 0.0) + (bChw ? Chw.LeakHeatW() : 0.0) + (bCw ? Cw.LeakHeatW() : 0.0);
		State.LeakOutJ += Ql * H;
		LeakW += Ql / Sub;
		if (bChw) Chw.Advance(H, ChwInW, Qhx + Qe, ChwPumpH);
		if (bCw) Cw.Advance(H, Qhx + Qe + W + Qt + Wt, Qw, CwPumpH);   // condenser heat = Q_evap + W, computed once (rule 6)
		if (!IsCombined())
		{
			const double FwsOutK = Fws.FlowWK > 0.0 ? Fws.ReturnK - (Qf + Qt) / Fws.FlowWK : Fws.ReturnK;
			bFwsNotMet |= FwsOutK > FwsSinkSpK + 1e-6;
			Fws.Advance(H, DutyW, Qf + Qt, FwsPumpH);
		}
		State.PumpInJ += PumpE * H; State.PumpLossOutJ += (PumpE - PumpH) * H;
		State.DutyInJ += DutyW * H; State.DryCoolerOutJ += Qf * H;
		State.CrahInJ += CrahW * H; State.CompressorInJ += (W + Wt) * H; State.CwDryCoolerOutJ += Qw * H;
		FwsW += Qf / Sub; CwW += Qw / Sub; LoadW += Qe / Sub; PowerW += W / Sub; TrimW += Qt / Sub; TrimPW += Wt / Sub; EconW += Qhx / Sub;
	}
	FwsBank.HeatW = FwsW; CwBank.HeatW = CwW;
	State.LeakHeatW = LeakW;
	State.LeakKgs = ((!IsCombined() ? Loop.GetSupplySideLeakM3s() + Loop.GetReturnSideLeakM3s() : 0.0)
		+ (bChw ? ChwLoop.GetSupplySideLeakM3s() + ChwLoop.GetReturnSideLeakM3s() : 0.0)
		+ (bCw ? CwLoop.GetSupplySideLeakM3s() + CwLoop.GetReturnSideLeakM3s() : 0.0)) * WaterRho;
	State.LeakMassKg += State.LeakKgs * DtS;
	State.DryCoolerHeatW = FwsW; State.DutyW = DutyW;
	LastCrahW = CrahW;
	State.CrahDutyW = CrahW; State.ChillerLoadW = LoadW; State.ChillerPowerW = PowerW; State.ChillerCondenserW = LoadW + PowerW;
	State.CwDryCoolerHeatW = CwW; State.ChillersRunning = Running;
	State.TrimRunning = Trim; State.TrimLoadW = TrimW; State.TrimPowerW = TrimPW; State.bTrimLimited = bTrimLimited;
	State.EconomizerW = EconW; State.bEconomizerOn = bEconOn;
	if (bEconOn) State.EconomizerOnS += DtS;
	State.bFwsSupplyNotMet = bFwsNotMet;
	if (bFwsNotMet) State.FwsSupplyNotMetS += DtS;
	State.bChillerCapacityLimited = bLimited; State.bChillerOutsideCurves = bOutside;
	if (bLimited) State.ChillerLimitedS += DtS;
	if (bOutside) State.ChillerOutsideCurvesS += DtS;
	SyncFwsState();
}

double FFacilityPlant::GetSupplyTempK() const
{
	switch (Topo)
	{
	case EPlantTopology::SharedChw: return Chw.SupplyK;
	case EPlantTopology::Series: return Chw.SupplyK + (Chw.LoadWK() > 0.0 ? LastCrahW / Chw.LoadWK() : 0.0);
	default: return Fws.SupplyK;
	}
}

double FFacilityPlant::GetFanElectricW() const
{
	return IsThermalActive() ? FwsBank.FanElectricW() : 0.0;
}

double FFacilityPlant::GetCwFanElectricW() const
{
	return IsCondenserActive() ? CwBank.FanElectricW() : 0.0;
}

double FFacilityPlant::GetPumpElectricW() const
{
	if (!bBuilt) return 0.0;
	return Loop.GetTotalPumpElectricW() + (bChw ? ChwLoop.GetTotalPumpElectricW() : 0.0) + (bCw ? CwLoop.GetTotalPumpElectricW() : 0.0);
}

double FFacilityPlant::GetStorageJ() const
{
	return Fws.StorageJ() + (bChw ? Chw.StorageJ() : 0.0) + (bCw ? Cw.StorageJ() : 0.0);
}

double FFacilityPlant::GetLedgerResidualJ() const
{
	const double In = State.DutyInJ + State.CrahInJ + State.CompressorInJ + State.PumpInJ;
	const double Out = State.DryCoolerOutJ + State.CwDryCoolerOutJ + State.PumpLossOutJ + State.LeakOutJ;
	return In - Out - GetStorageJ();
}

double FFacilityPlant::GetLedgerResidual() const
{
	const double In = State.DutyInJ + State.CrahInJ + State.CompressorInJ + State.PumpInJ;
	const double Out = State.DryCoolerOutJ + State.CwDryCoolerOutJ + State.PumpLossOutJ + State.LeakOutJ;
	const double Scale = FMath::Max3(FMath::Abs(In), FMath::Abs(Out), 1.0);
	return GetLedgerResidualJ() / Scale;
}

double FFacilityPlant::GetPlantElectricW() const
{
	if (!IsThermalActive()) return 0.0;
	return GetPumpElectricW() + GetFanElectricW() + GetCwFanElectricW() + State.ChillerPowerW + State.TrimPowerW;
}

int32 FFacilityPlant::BankUnits(EUnitBank Bank) const
{
	switch (Bank)
	{
	case EUnitBank::FwsDryCooler: return FwsBank.Units;
	case EUnitBank::CwDryCooler: return CwBank.Units;
	case EUnitBank::Chiller: return bChw ? FMath::Max(Thermal.DutyChillers, 1) + FMath::Max(Thermal.StandbyChillers, 0) : 0;
	case EUnitBank::TrimChiller: return bTrim ? FMath::Max(Thermal.TrimDutyChillers, 1) + FMath::Max(Thermal.TrimStandbyChillers, 0) : 0;
	default: return 0;
	}
}

int32 FFacilityPlant::BankTripped(EUnitBank Bank) const
{
	switch (Bank)
	{
	case EUnitBank::FwsDryCooler: return FwsBank.Tripped;
	case EUnitBank::CwDryCooler: return CwBank.Tripped;
	case EUnitBank::Chiller: return State.TrippedChillers;
	case EUnitBank::TrimChiller: return State.TrippedTrimChillers;
	default: return 0;
	}
}

void FFacilityPlant::PickFaultUnit(EUnitBank Bank, int32 Unit, bool bFail)
{
	const int32 Units = BankUnits(Bank);
	if (Bank >= EUnitBank::Count || Unit < 0 || Unit >= Units) return;
	TArray<int32>& Order = FailOrder[uint8(Bank)];
	if (Order.Num() != Units)
	{
		Order.Reset(Units);
		for (int32 K = Units - 1; K >= 0; --K) Order.Add(K);   // the default: the last units fail first
	}
	const int32 Tripped = FMath::Clamp(BankTripped(Bank), 0, Units);
	Order.Remove(Unit);
	// A trip takes the first Tripped + 1 entries, a repair keeps the first Tripped - 1: put the unit right at that edge.
	Order.Insert(Unit, FMath::Clamp(bFail ? Tripped : Tripped - 1, 0, Order.Num()));
}

bool FFacilityPlant::IsUnitFailed(EUnitBank Bank, int32 Unit) const
{
	const int32 Units = BankUnits(Bank), Tripped = BankTripped(Bank);
	if (Unit < 0 || Unit >= Units) return false;
	const TArray<int32>& Order = FailOrder[uint8(Bank)];
	if (Order.Num() != Units) return Unit >= Units - Tripped;
	return Order.Find(Unit) < Tripped;
}

int32 FFacilityPlant::HealthyRank(EUnitBank Bank, int32 Unit) const
{
	if (IsUnitFailed(Bank, Unit)) return INDEX_NONE;
	int32 Rank = 0;
	for (int32 K = 0; K < Unit; ++K) Rank += IsUnitFailed(Bank, K) ? 0 : 1;
	return Rank;
}

FPlantUnitTruth FFacilityPlant::GetDryCoolerTruth(EPlantLoopId Id, int32 Unit) const
{
	FPlantUnitTruth T;
	const bool bFws = Id == EPlantLoopId::Fws;
	if ((bFws && IsCombined()) || (!bFws && (Id != EPlantLoopId::Cw || !bCw))) return T;
	const FDryCoolerBank& B = bFws ? FwsBank : CwBank;
	const FFacilityWaterLoop* L = GetLoopFor(Id);
	if (B.Units <= 0 || Unit < 0 || Unit >= B.Units || L == nullptr) return T;
	const int32 Working = FMath::Max(B.Units - B.Tripped, 0);
	T.bFailed = IsUnitFailed(bFws ? EUnitBank::FwsDryCooler : EUnitBank::CwDryCooler, Unit);
	const double UnitKgs = (bFws ? TotalKgs : CwKgs) / B.Units;
	T.WaterInK = bFws ? Fws.ReturnK : Cw.ReturnK;
	T.HeatW = !T.bFailed && Working > 0 ? B.HeatW / Working : 0.0;
	T.WaterOutK = UnitKgs > 0.0 ? T.WaterInK - T.HeatW / (UnitKgs * WaterCp) : T.WaterInK;
	const TArray<int32>& Coils = L->GetHandles().ReturnCoilPipes;
	T.FlowM3s = Coils.IsValidIndex(Unit) ? L->GetNetwork().GetPipeFlowM3s(Coils[Unit]) : UnitKgs / WaterRho;
	T.FanRatio = T.bFailed ? 0.0 : B.Fan;
	T.PowerW = DryCooler::FanElectricW(B.Dc, T.FanRatio);
	T.bRunning = T.FanRatio > 0.0;
	return T;
}

FPlantUnitTruth FFacilityPlant::GetChillerTruth(int32 Unit, bool bTrimChiller) const
{
	FPlantUnitTruth T;
	if (bTrimChiller ? !bTrim : !bChw) return T;
	const int32 Duty = bTrimChiller ? FMath::Max(Thermal.TrimDutyChillers, 1) : FMath::Max(Thermal.DutyChillers, 1);
	const int32 Units = Duty + FMath::Max(bTrimChiller ? Thermal.TrimStandbyChillers : Thermal.StandbyChillers, 0);
	if (Unit < 0 || Unit >= Units) return T;
	const int32 Running = bTrimChiller ? State.TrimRunning : State.ChillersRunning;
	const EUnitBank Bank = bTrimChiller ? EUnitBank::TrimChiller : EUnitBank::Chiller;
	T.bFailed = IsUnitFailed(Bank, Unit);
	T.bRunning = !T.bFailed && HealthyRank(Bank, Unit) < Running;
	// Evaporator: after the economizer (CHW) or after the dry coolers (FWS trim), the flow shared among running units.
	const double EvapWK = bTrimChiller ? Fws.FlowWK : Chw.FlowWK;
	T.WaterInK = bTrimChiller ? (Fws.FlowWK > 0.0 ? Fws.ReturnK - FwsBank.HeatW / Fws.FlowWK : Fws.ReturnK)
		: (Chw.FlowWK > 0.0 ? Chw.ReturnK - State.EconomizerW / Chw.FlowWK : Chw.ReturnK);
	const double LoadW = Running > 0 ? (bTrimChiller ? State.TrimLoadW : State.ChillerLoadW) / Running : 0.0;
	const double PowerW = Running > 0 ? (bTrimChiller ? State.TrimPowerW : State.ChillerPowerW) / Running : 0.0;
	T.HeatW = T.bRunning ? LoadW : 0.0;
	T.PowerW = T.bRunning ? PowerW : 0.0;
	T.Cop = T.bRunning && PowerW > 0.0 ? LoadW / PowerW : NAN;
	T.WaterOutK = T.bRunning && Running > 0 && EvapWK > 0.0 ? T.WaterInK - LoadW / (EvapWK / Running) : T.WaterInK;
	if (bTrimChiller) T.FlowM3s = T.bRunning && Running > 0 ? TotalKgs / WaterRho / Running : 0.0;
	else
	{
		const TArray<int32>& Coils = ChwLoop.GetHandles().ReturnCoilPipes;
		T.FlowM3s = Coils.IsValidIndex(Unit) ? ChwLoop.GetNetwork().GetPipeFlowM3s(Coils[Unit]) : 0.0;
	}
	// Condenser branch: duty chillers, duty trims, then the isolated standby chillers and standby trims (BuildCondenser).
	if (bCw)
	{
		const int32 NChw = bChw ? FMath::Max(Thermal.DutyChillers, 1) : 0, NTrim = bTrim ? FMath::Max(Thermal.TrimDutyChillers, 1) : 0;
		const int32 NChwStandby = bChw ? FMath::Max(Thermal.StandbyChillers, 0) : 0;
		const int32 FirstStandby = CwLoop.GetNumBranches() - CwLoop.GetHandles().NumStandbyBranches;
		const int32 Branch = bTrimChiller ? (Unit < NTrim ? NChw + Unit : FirstStandby + NChwStandby + (Unit - NTrim))
			: (Unit < NChw ? Unit : FirstStandby + (Unit - NChw));
		T.CondFlowM3s = Branch >= 0 && Branch < CwLoop.GetNumBranches() ? CwLoop.GetBranchFlowM3s(Branch) : 0.0;
		T.CondInK = Cw.FlowWK > 0.0 ? Cw.SupplyK + State.EconomizerW / Cw.FlowWK : Cw.SupplyK;
		const double CondKgs = FMath::Max(T.CondFlowM3s, 0.0) * WaterRho;
		T.CondOutK = T.bRunning && CondKgs > 0.0 ? T.CondInK + (LoadW + PowerW) / (CondKgs * WaterCp) : T.CondInK;
	}
	return T;
}

FPlantUnitTruth FFacilityPlant::GetPumpTruth(EPlantLoopId Id, int32 Pump) const
{
	FPlantUnitTruth T;
	const FFacilityWaterLoop* L = GetLoopFor(Id);
	if (L == nullptr || !L->GetHandles().Pumps.IsValidIndex(Pump)) return T;
	const FHydraulicNetwork& N = L->GetNetwork();
	const int32 P = L->GetHandles().Pumps[Pump];
	T.bRunning = L->IsPumpRunning(Pump);
	T.bFailed = L->IsPumpTripped(Pump);
	const FFacilityLoopResult& R = Id == EPlantLoopId::Fws ? LoopResult : Id == EPlantLoopId::Chw ? ChwResult : CwResult;
	T.SpeedRatio = T.bRunning ? R.PumpSpeedRatio : 0.0;
	T.FlowM3s = T.bRunning ? N.GetPumpFlowM3s(P) : 0.0;
	T.HeadPa = T.bRunning ? N.GetNodePressurePa(N.GetPumpToNodeIndex(P)) - N.GetNodePressurePa(N.GetPumpFromNodeIndex(P)) : 0.0;
	T.PowerW = T.bRunning ? N.GetPumpElectricalInputPowerW(P) : 0.0;
	// The pumps take the water after the sinks (dry coolers / chillers): the loop supply temperature.
	T.WaterInK = Id == EPlantLoopId::Fws ? Fws.SupplyK : Id == EPlantLoopId::Chw ? Chw.SupplyK : Cw.SupplyK;
	return T;
}

FPlantUnitTruth FFacilityPlant::GetEconomizerTruth() const
{
	FPlantUnitTruth T;
	if (!HasEconomizer()) return T;
	T.bRunning = bEconOn;
	T.HeatW = State.EconomizerW;
	T.WaterInK = Chw.ReturnK;
	T.WaterOutK = Chw.FlowWK > 0.0 ? Chw.ReturnK - State.EconomizerW / Chw.FlowWK : Chw.ReturnK;
	T.CondInK = Cw.SupplyK;
	T.CondOutK = Cw.FlowWK > 0.0 ? Cw.SupplyK + State.EconomizerW / Cw.FlowWK : Cw.SupplyK;
	const int32 ChwHx = ChwLoop.GetHandles().SeriesHxPipe, CwHx = CwLoop.GetHandles().SeriesHxPipe;
	T.FlowM3s = ChwHx != INDEX_NONE ? ChwLoop.GetNetwork().GetPipeFlowM3s(ChwHx) : Chw.FlowWK / (WaterCp * WaterRho);
	T.CondFlowM3s = CwHx != INDEX_NONE ? CwLoop.GetNetwork().GetPipeFlowM3s(CwHx) : Cw.FlowWK / (WaterCp * WaterRho);
	return T;
}

