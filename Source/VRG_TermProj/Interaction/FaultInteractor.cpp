#include "Interaction/FaultInteractor.h"
#include "Interaction/DataCenterDebugController.h"
#include "Actors/DataCenterSimulationActor.h"
#include "Actors/DataCenterRoomActor.h"
#include "Actors/RackThermalActor.h"
#include "Actors/SpineCabinetActor.h"
#include "Actors/CoolingDistributionUnitActor.h"
#include "Actors/CrahUnitActor.h"
#include "Actors/FacilityPlantDisplayActor.h"
#include "Visualization/PlantDisplay.h"
#include "Simulation/Core/SimUnits.h"
#include "EngineUtils.h"

using namespace VrgFault;

namespace
{
	// Ray against a box [Min, Max] in the box's local frame; entry distance (same units as the inputs), or -1.
	double RayBoxEntry(const FVector& Eye, const FVector& Dir, const FVector& Min, const FVector& Max)
	{
		double T0 = 0.0, T1 = TNumericLimits<double>::Max();
		for (int32 A = 0; A < 3; ++A)
		{
			if (FMath::Abs(Dir[A]) < 1e-12)
			{
				if (Eye[A] < Min[A] || Eye[A] > Max[A]) return -1.0;
				continue;
			}
			double Ta = (Min[A] - Eye[A]) / Dir[A], Tb = (Max[A] - Eye[A]) / Dir[A];
			if (Ta > Tb) Swap(Ta, Tb);
			T0 = FMath::Max(T0, Ta); T1 = FMath::Min(T1, Tb);
			if (T0 > T1) return -1.0;
		}
		return T0;
	}

	// Distance [m] from the eye to an actor's placement box along the ray (the box the air grid blocks), or -1.
	double ActorHitM(const AActor* A, const FVector& EyeM, const FVector& Dir)
	{
		FVector SizeM;
		if (!A || !ADataCenterDebugController::PlaceableBoxM(A, SizeM)) return -1.0;
		const FTransform T = A->GetActorTransform();
		const FVector EyeL = T.InverseTransformPosition(SimUnits::MetersToUnreal(EyeM));
		const FVector DirL = T.InverseTransformVector(Dir);   // local cm per world cm (scale included)
		const FVector Half(SizeM.X * 50.0, SizeM.Y * 50.0, 0.0);
		const double Tl = RayBoxEntry(EyeL, DirL, FVector(-Half.X, -Half.Y, 0.0), FVector(Half.X, Half.Y, SizeM.Z * 100.0));
		return Tl < 0.0 ? -1.0 : Tl / 100.0;   // the parameter runs along the world direction in cm
	}

	const AFacilityPlantDisplayActor* PlantDisplayOf(const ADataCenterSimulationActor* Sim) { return Sim ? Sim->GetPlantDisplay() : nullptr; }

	const TCHAR* LoopKey(EPlantLoopId L) { return L == EPlantLoopId::Chw ? TEXT("chw") : L == EPlantLoopId::Cw ? TEXT("cw") : TEXT("fws"); }

	TArray<int32> CduRows(const ADataCenterRoomActor* Room, const AActor* Cdu)
	{
		TArray<int32> Rows;
		if (Room && Cdu) for (int32 R = 0; R < Room->GetNumRows(); ++R) if (Room->GetRowCdu(R) == Cdu) Rows.Add(R);
		return Rows;
	}
}

FString FFaultInteractor::CabinetName(const ADataCenterSimulationActor* Sim, const AActor* Cabinet)
{
	if (!Sim || !Cabinet) return FString();
	// Same numbering as BuildDashboardRacks (the run's rack list, then its spines), without building the rows each frame.
	const int32 R = Sim->GetRunRacks().IndexOfByPredicate([Cabinet](const auto& A) { return static_cast<const AActor*>(A.Get()) == Cabinet; });
	const int32 Sp = Sim->GetRunSpines().IndexOfByPredicate([Cabinet](const auto& A) { return static_cast<const AActor*>(A.Get()) == Cabinet; });
	if (R != INDEX_NONE) return FString::Printf(TEXT("랙 #%d"), R + 1);
	if (Sp != INDEX_NONE) return FString::Printf(TEXT("스파인 #%d"), Sp + 1);
	return Cabinet->IsA<ASpineCabinetActor>() ? FString(TEXT("스파인")) : FString(TEXT("랙"));
}

FFaultTargetRef FFaultInteractor::FindTarget(UWorld* World, const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FVector& EyeM, const FVector& DirIn) const
{
	FFaultTargetRef Best;
	if (!World || !Sim || Sim->GetSimMode() != ESimMode::Simulation || DirIn.IsNearlyZero()) return Best;
	const FVector Dir = DirIn.GetSafeNormal();
	double BestM = TNumericLimits<double>::Max();
	auto Consider = [&](AActor* A, ETargetKind K)
	{
		const double D = ActorHitM(A, EyeM, Dir);
		if (D >= 0.0 && D <= RoomRangeM && D < BestM) { BestM = D; Best = FFaultTargetRef(); Best.Kind = K; Best.Actor = A; Best.DistanceM = D; }
	};
	for (TActorIterator<ARackThermalActor> It(World); It; ++It) Consider(*It, ETargetKind::Rack);
	for (TActorIterator<ASpineCabinetActor> It(World); It; ++It) Consider(*It, ETargetKind::Spine);
	for (TActorIterator<ACoolingDistributionUnitActor> It(World); It; ++It) Consider(*It, ETargetKind::Cdu);
	for (TActorIterator<ACrahUnitActor> It(World); It; ++It) Consider(*It, ETargetKind::Crah);
	// Plant yard units (schematic or placed, as drawn).
	if (const AFacilityPlantDisplayActor* PD = PlantDisplayOf(Sim))
	{
		const TArray<FPlantDisplayEquipment>& Eq = PD->GetSnapshot().Equipment;
		for (int32 I = 0; I < Eq.Num(); ++I)
		{
			const FVector Half = .5 * Eq[I].SizeM;
			const FVector EyeL = Eq[I].Rotation.UnrotateVector(EyeM - Eq[I].CenterM), DirL = Eq[I].Rotation.UnrotateVector(Dir);
			const double D = RayBoxEntry(EyeL, DirL, -Half, Half);
			if (D >= 0.0 && D <= YardRangeM && D < BestM) { BestM = D; Best = FFaultTargetRef(); Best.Kind = ETargetKind::PlantUnit; Best.PlantEquip = I; Best.DistanceM = D; }
		}
	}
	// Pipe leak sites (room and plant, not the in-rack ones): the one nearest the aim line wins over a box behind it.
	const auto& Sites = Sim->GetLiveLeakSites();
	double BestPerp = PipeAimToleranceM; int32 Pipe = INDEX_NONE; double PipeAlong = 0.0;
	for (int32 I = 0; I < Sites.Num(); ++I)
	{
		if (Sites[I].InternalSite != INDEX_NONE) continue;
		const FVector P = Sites[I].PositionM;
		const double Along = FVector::DotProduct(P - EyeM, Dir);
		if (Along <= 0.0 || Along > (Sites[I].bPlant ? YardRangeM : RoomRangeM)) continue;
		const double Perp = FVector::Dist(P, EyeM + Dir * Along);
		if (Perp < BestPerp) { BestPerp = Perp; Pipe = I; PipeAlong = Along; }
	}
	if (Pipe != INDEX_NONE && PipeAlong <= BestM + .5)
	{
		Best = FFaultTargetRef(); Best.Kind = ETargetKind::PipeSite; Best.Site = Pipe; Best.DistanceM = PipeAlong;
	}
	// A rack: the liquid tray under the aim (same search as the L tool's in-rack mode).
	if (Best.Kind == ETargetKind::Rack)
	{
		const int32 S = Sim->FindInternalLeakOnRay(EyeM, Dir, 0);
		if (Sites.IsValidIndex(S) && Sites[S].InternalSite != INDEX_NONE)
		{
			const int32 Base = S - Sites[S].InternalSite;
			if (Sites.IsValidIndex(Base + NumRackParts - 1) && Sites[Base].RackIndex == Sites[S].RackIndex && Sites[Base].Tray == Sites[S].Tray
				&& Sites[Base].InternalSite == 0)
				Best.TrayBaseSite = Base;
		}
	}
	return Best;
}

FTargetState FFaultInteractor::Describe(const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FFaultTargetRef& T) const
{
	FTargetState S;
	S.Kind = T.Kind;
	if (!Sim) { S.Kind = ETargetKind::None; return S; }
	const auto& Sites = Sim->GetLiveLeakSites();
	switch (T.Kind)
	{
	case ETargetKind::PipeSite:
		if (!Sites.IsValidIndex(T.Site)) { S.Kind = ETargetKind::None; break; }
		S.Name = Sites[T.Site].bPlant ? TEXT("설비 배관 누수 지점") : TEXT("배관 누수 지점");
		S.Detail = Sites[T.Site].Label;
		// The site label counts racks from 0 in the room's routed order ("랙 0 공급 분기"); show the HUD name ("랙 #1").
		if (!Sites[T.Site].bPlant && Room && S.Detail.StartsWith(TEXT("랙 ")))
		{
			int32 End = 2;
			while (End < S.Detail.Len() && FChar::IsDigit(S.Detail[End])) ++End;
			const TArray<ARackThermalActor*> Routed = Room->GetRoutedRacks();
			const int32 N = End > 2 ? FCString::Atoi(*S.Detail.Mid(2, End - 2)) : INDEX_NONE;
			if (Routed.IsValidIndex(N)) S.Detail = CabinetName(Sim, Routed[N]) + S.Detail.Mid(End);
		}
		S.HoleM = Sim->GetLiveLeakHoleDiameterM(T.Site);
		S.RuptureM = Sim->GetLiveLeakRuptureDiameterM(T.Site);
		break;
	case ETargetKind::Rack:
	{
		const auto* Rack = Cast<ARackThermalActor>(T.Actor.Get());
		if (!Rack) { S.Kind = ETargetKind::None; break; }
		S.Name = CabinetName(Sim, Rack);
		const TArray<ARackThermalActor*> Routed = Room ? Room->GetRoutedRacks() : TArray<ARackThermalActor*>();
		S.bRouted = Routed.Contains(Rack);
		S.bValveClosed = Room && S.bRouted && Room->IsRackValveClosed(Rack);
		S.bTrayAimed = Sites.IsValidIndex(T.TrayBaseSite);
		if (S.bTrayAimed)
		{
			const auto& B = Sites[T.TrayBaseSite];
			const auto& Slot = Rack->Params.Slots.IsValidIndex(B.Slot) ? Rack->Params.Slots[B.Slot] : Rack->Params.Slots[0];
			S.TrayName = FString::Printf(TEXT("트레이 %02d · 슬롯 %d · %s"), B.Tray, B.Slot, *Rack->Params.DeviceTypes[Slot.DeviceType].Name.ToString());
			for (int32 P = 0; P < NumRackParts; ++P) S.PartHolesM.Add(Sim->GetLiveLeakHoleDiameterM(T.TrayBaseSite + P));
		}
		break;
	}
	case ETargetKind::Spine:
	{
		const auto* Spine = Cast<ASpineCabinetActor>(T.Actor.Get());
		if (!Spine) { S.Kind = ETargetKind::None; break; }
		S.Name = CabinetName(Sim, Spine); S.Detail = TEXT("Quantum 스위치 · 공랭"); S.bPowered = Spine->IsPowered();
		break;
	}
	case ETargetKind::Cdu:
	{
		const AActor* Cdu = T.Actor.Get();
		if (!Cdu) { S.Kind = ETargetKind::None; break; }
		const TArray<int32> Rows = CduRows(Room, Cdu);
		S.Name = TEXT("CDU"); S.CduRows = Rows.Num();
		FString R; for (int32 Row : Rows) R += (R.IsEmpty() ? TEXT("") : TEXT("·")) + FString::FromInt(Row + 1);
		S.Detail = Rows.IsEmpty() ? FString(TEXT("열교환기·펌프 1+1")) : FString::Printf(TEXT("줄 %s 냉각수 · 펌프 1+1"), *R);
		break;
	}
	case ETargetKind::Crah:
	{
		const auto* Crah = Cast<ACrahUnitActor>(T.Actor.Get());
		if (!Crah) { S.Kind = ETargetKind::None; break; }
		S.Name = Crah->Kind == ECrahUnitKind::Perimeter ? TEXT("벽면 CRAH") : TEXT("인로우 쿨러");
		S.Detail = TEXT("공기 냉각 코일·팬"); S.bPowered = Crah->IsPowered();
		break;
	}
	case ETargetKind::PlantUnit:
	{
		const AFacilityPlantDisplayActor* PD = PlantDisplayOf(Sim);
		if (!PD || !PD->GetSnapshot().Equipment.IsValidIndex(T.PlantEquip)) { S.Kind = ETargetKind::None; break; }
		const TArray<FPlantDisplayEquipment>& Eq = PD->GetSnapshot().Equipment;
		const FPlantDisplayEquipment& E = Eq[T.PlantEquip];
		S.PlantKind = static_cast<EPlantKind>(E.Kind);
		S.bPlantActive = Sim->IsFacilityPlantActive();
		S.bPlantFailed = E.bFailed;
		for (const FPlantDisplayEquipment& O : Eq)
			if (O.Kind == E.Kind && O.Loop == E.Loop) { ++S.PlantUnits; S.PlantTripped += O.bFailed ? 1 : 0; }
		static const TCHAR* KindNames[] = { TEXT("펌프"), TEXT("드라이쿨러"), TEXT("냉수 칠러"), TEXT("트림 칠러"), TEXT("이코노마이저") };
		S.Name = FString::Printf(TEXT("%s %s %d"), FFacilityPlant::LoopName(E.Loop), KindNames[FMath::Clamp(int32(E.Kind), 0, 4)], E.Index + 1);
		S.Detail = E.bPlaced ? TEXT("배치한 설비") : TEXT("자동 배치 설비");
		break;
	}
	default:
		break;
	}
	return S;
}

void FFaultInteractor::Update(UWorld* World, const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FVector& EyeM, const FVector& Dir)
{
	const FFaultTargetRef NewTarget = FindTarget(World, Sim, Room, EyeM, Dir);
	const FTargetState S = Describe(Sim, Room, NewTarget);
	FMenu NewMenu = BuildMenu(S);
	if (NewTarget.SameTarget(Target)) KeepChoices(NewMenu, Menu);
	RefreshDependent(NewMenu, S);
	Target = S.Kind == ETargetKind::None ? FFaultTargetRef() : NewTarget;
	Menu = MoveTemp(NewMenu);
}

bool FFaultInteractor::Apply(ADataCenterSimulationActor* Sim, ADataCenterRoomActor* Room, const FFaultTargetRef& T, const FMenu& M, FString& OutMessage) const
{
	OutMessage.Reset();
	const FOption* O = M.Current();
	if (!Sim || !O) return false;
	if (!O->bEnabled) { OutMessage = O->Note.IsEmpty() ? FString(TEXT("지금은 할 수 없음")) : O->Note; return false; }
	const FString Who = M.Title;
	switch (O->Action)
	{
	case EAction::PipeHole:
	{
		const TArray<double>& Sizes = PipeHoleSizesM();
		const double Hole = Sizes.IsValidIndex(O->Value) ? Sizes[O->Value] : Sim->GetLiveLeakRuptureDiameterM(T.Site);
		if (!Sim->SetLiveLeak(T.Site, Hole, TEXT("상호작용"))) { OutMessage = TEXT("구멍을 내지 못함"); return false; }
		OutMessage = FString::Printf(TEXT("%s에 %s 구멍"), *M.Subtitle, *FormatHoleMm(Hole));
		return true;
	}
	case EAction::PipeRepair:
		if (!Sim->SetLiveLeak(T.Site, 0.0, TEXT("상호작용 수리"))) return false;
		OutMessage = TEXT("배관 구멍을 막음"); return true;
	case EAction::RackLeak: case EAction::RackRepair:
	{
		const int32 PartIdx = M.FindOption(EAction::RackPart);
		const int32 Part = PartIdx == INDEX_NONE ? DefaultRackPart : M.Options[PartIdx].Value;
		const int32 Site = T.TrayBaseSite + Part;
		if (!Sim->GetLiveLeakSites().IsValidIndex(T.TrayBaseSite) || !Sim->GetLiveLeakSites().IsValidIndex(Site)) { OutMessage = TEXT("트레이를 조준하세요"); return false; }
		const double Hole = O->Action == EAction::RackRepair ? 0.0 : Sim->GetLiveLeakToolHoleM(Site, O->Value + 1);
		if (!Sim->SetLiveLeak(Site, Hole, Hole > 0.0 ? TEXT("상호작용") : TEXT("상호작용 수리"))) { OutMessage = TEXT("적용하지 못함"); return false; }
		OutMessage = Hole > 0.0 ? FString::Printf(TEXT("%s %s %s 누수 %s"), *Who, *M.Subtitle.Left(M.Subtitle.Find(TEXT(" · 슬롯"))), RackPartName(Part), *FormatHoleMm(Hole))
			: FString::Printf(TEXT("%s %s 수리"), *Who, RackPartName(Part));
		return true;
	}
	case EAction::RackValve:
	{
		const auto* Rack = Cast<ARackThermalActor>(T.Actor.Get());
		const int32 Routed = Room && Rack ? Room->GetRoutedRacks().IndexOfByKey(const_cast<ARackThermalActor*>(Rack)) : INDEX_NONE;
		if (Routed == INDEX_NONE) return false;
		const bool bClose = !Room->IsRackValveClosed(Rack);
		Sim->ScheduleInteractionEvent(TEXT("valve"), Routed, bClose ? 1.0 : 0.0);
		OutMessage = FString::Printf(TEXT("%s 분기 밸브 %s"), *Who, bClose ? TEXT("닫음(격리)") : TEXT("엶"));
		return true;
	}
	case EAction::CduPumpFail:
	{
		const TArray<int32> Rows = CduRows(Room, T.Actor.Get());
		for (int32 R : Rows) Sim->ScheduleInteractionEvent(TEXT("cdupump"), R, 0.0);
		OutMessage = FString::Printf(TEXT("CDU 운전 펌프 고장(줄 %d개) - 대기 펌프로 전환"), Rows.Num());
		return Rows.Num() > 0;
	}
	case EAction::CduPumpRepair:
	{
		int32 N = 0;
		for (int32 R : CduRows(Room, T.Actor.Get())) N += Room->RepairRowCduPumps(R) ? 1 : 0;
		OutMessage = N > 0 ? FString::Printf(TEXT("CDU 펌프 수리(줄 %d개)"), N) : FString(TEXT("고장 난 펌프 없음"));
		return N > 0;
	}
	case EAction::CrahPower:
		if (auto* Crah = Cast<ACrahUnitActor>(T.Actor.Get()))
		{
			Crah->SetPowered(!Crah->IsPowered());
			OutMessage = FString::Printf(TEXT("%s %s"), *Who, Crah->IsPowered() ? TEXT("다시 가동") : TEXT("정지"));
			return true;
		}
		return false;
	case EAction::SpinePower:
		if (auto* Spine = Cast<ASpineCabinetActor>(T.Actor.Get()))
		{
			Spine->SetPowered(!Spine->IsPowered());
			OutMessage = FString::Printf(TEXT("%s 전원 %s"), *Who, Spine->IsPowered() ? TEXT("켬") : TEXT("끔"));
			return true;
		}
		return false;
	case EAction::PlantPumpTrip: case EAction::PlantTripMore: case EAction::PlantTripLess:
	{
		const AFacilityPlantDisplayActor* PD = PlantDisplayOf(Sim);
		if (!PD || !PD->GetSnapshot().Equipment.IsValidIndex(T.PlantEquip)) return false;
		const TArray<FPlantDisplayEquipment>& Eq = PD->GetSnapshot().Equipment;
		const FPlantDisplayEquipment& E = Eq[T.PlantEquip];
		int32 Tripped = 0;
		for (const FPlantDisplayEquipment& Other : Eq) Tripped += Other.Kind == E.Kind && Other.Loop == E.Loop && Other.bFailed ? 1 : 0;
		const int32 N = O->Action == EAction::PlantTripMore ? Tripped + 1 : Tripped - 1;
		TArray<FString> Args;
		if (O->Action == EAction::PlantPumpTrip) Args = { TEXT("pump"), LoopKey(E.Loop), FString::FromInt(E.Index) };
		else if (E.Kind == EPlantEquipmentKind::DryCooler) Args = { TEXT("drycooler"), LoopKey(E.Loop), FString::FromInt(N) };
		else if (E.Kind == EPlantEquipmentKind::Chiller) Args = { TEXT("chiller"), FString::FromInt(N) };
		else if (E.Kind == EPlantEquipmentKind::TrimChiller) Args = { TEXT("trim"), FString::FromInt(N) };
		else return false;
		// 2026-12-08: the aimed unit is the one this trip / repair stands for (identical units: same physics, the right
		// unit shows red and goes quiet).
		if (O->Action != EAction::PlantPumpTrip)
		{
			using EBank = FFacilityPlant::EUnitBank;
			const EBank Bank = E.Kind == EPlantEquipmentKind::DryCooler ? (E.Loop == EPlantLoopId::Cw ? EBank::CwDryCooler : EBank::FwsDryCooler)
				: E.Kind == EPlantEquipmentKind::Chiller ? EBank::Chiller : EBank::TrimChiller;
			Sim->GetMutableFacilityPlant().PickFaultUnit(Bank, E.Index, O->Action == EAction::PlantTripMore);
		}
		Sim->ScheduleInteractionEvent(TEXT("plant"), INDEX_NONE, 0.0, Args);
		OutMessage = FString::Printf(TEXT("%s: %s"), *Who, O->Action == EAction::PlantPumpTrip ? TEXT("펌프 고장")
			: *FString::Printf(TEXT("고장 %d대로"), N));
		return true;
	}
	default:
		return false;
	}
}
