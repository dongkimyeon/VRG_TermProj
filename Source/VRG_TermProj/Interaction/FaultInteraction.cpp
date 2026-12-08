#include "Interaction/FaultInteraction.h"

namespace VrgFault
{
	const TArray<double>& PipeHoleSizesM()
	{
		// UI choices [m]; the rupture size is added per target (its pipe's inner diameter).
		static const TArray<double> Sizes = { .001, .002, .003, .005, .010, .020, .030 };
		return Sizes;
	}

	const TCHAR* RackPartName(int32 Part)
	{
		static const TCHAR* Names[NumRackParts] = { TEXT("공급 매니폴드"), TEXT("공급 커넥터"), TEXT("냉각 플레이트"), TEXT("회수 커넥터"), TEXT("회수 매니폴드") };
		return Part >= 0 && Part < NumRackParts ? Names[Part] : TEXT("?");
	}

	FString FormatHoleMm(double HoleM)
	{
		const double Mm = HoleM * 1e3;
		return Mm >= 9.95 ? FString::Printf(TEXT("%.0f mm"), Mm) : FString::Printf(TEXT("%.1f mm"), Mm);
	}

	void FMenu::MoveSelection(int32 Delta)
	{
		if (Options.IsEmpty() || Delta == 0) return;
		const int32 N = Options.Num();
		Selected = ((Selected + Delta) % N + N) % N;
	}

	void FMenu::ChangeValue(int32 Delta)
	{
		if (!Options.IsValidIndex(Selected)) return;
		FOption& O = Options[Selected];
		const int32 N = O.Values.Num();
		if (N <= 1 || Delta == 0) return;
		O.Value = ((O.Value + Delta) % N + N) % N;
	}

	int32 FMenu::FindOption(EAction Action) const
	{
		for (int32 I = 0; I < Options.Num(); ++I) if (Options[I].Action == Action) return I;
		return INDEX_NONE;
	}

	namespace
	{
		FOption Make(EAction A, const FString& Label, TArray<FString> Values = {}, int32 Value = 0, bool bEnabled = true, const FString& Note = FString())
		{
			FOption O; O.Action = A; O.Label = Label; O.Values = MoveTemp(Values); O.Value = Value; O.bEnabled = bEnabled; O.Note = Note;
			return O;
		}
	}

	FMenu BuildMenu(const FTargetState& S)
	{
		FMenu M;
		M.Kind = S.Kind;
		M.Subtitle = S.Detail;
		switch (S.Kind)
		{
		case ETargetKind::PipeSite:
		{
			M.Title = S.Name.IsEmpty() ? FString(TEXT("배관 누수 지점")) : S.Name;
			TArray<FString> Sizes;
			for (double H : PipeHoleSizesM()) Sizes.Add(FormatHoleMm(H));
			if (S.RuptureM > 0.0) Sizes.Add(FString::Printf(TEXT("파단 (%s)"), *FormatHoleMm(S.RuptureM)));
			M.Options.Add(Make(EAction::PipeHole, S.HoleM > 0.0 ? TEXT("구멍 크기 바꾸기") : TEXT("구멍 뚫기"), Sizes, DefaultPipeHoleIndex));
			M.Options.Add(Make(EAction::PipeRepair, TEXT("구멍 막기(수리)"), {}, 0, S.HoleM > 0.0, S.HoleM > 0.0 ? FString() : FString(TEXT("열린 구멍 없음"))));
			if (S.HoleM > 0.0) M.Subtitle = FString::Printf(TEXT("%s · 지금 구멍 %s"), *S.Detail, *FormatHoleMm(S.HoleM));
			break;
		}
		case ETargetKind::Rack:
		{
			M.Title = S.Name;
			TArray<FString> Parts;
			for (int32 P = 0; P < NumRackParts; ++P) Parts.Add(RackPartName(P));
			const FString NoTray = TEXT("냉각수가 지나는 트레이(컴퓨트·스위치)를 조준하세요");
			M.Options.Add(Make(EAction::RackPart, TEXT("누수 부위"), Parts, DefaultRackPart, S.bTrayAimed, S.bTrayAimed ? FString() : NoTray));
			M.Options.Add(Make(EAction::RackLeak, TEXT("랙 안 누수 만들기"), { TEXT("1 mm"), TEXT("3 mm"), TEXT("호스 파단") }, 1, S.bTrayAimed, S.bTrayAimed ? FString() : NoTray));
			M.Options.Add(Make(EAction::RackRepair, TEXT("이 부위 수리"), {}, 0, false, S.bTrayAimed ? FString(TEXT("열린 구멍 없음")) : NoTray));
			M.Options.Add(Make(EAction::RackValve, S.bValveClosed ? TEXT("분기 밸브 열기") : TEXT("분기 밸브 닫기(랙 격리)"), {}, 0, S.bRouted,
				S.bRouted ? FString() : FString(TEXT("냉각수 분기가 없는 랙"))));
			M.Subtitle = S.bTrayAimed ? S.TrayName : FString(TEXT("트레이를 조준하면 랙 안 누수를 고를 수 있습니다"));
			if (S.bValveClosed) M.Subtitle += TEXT(" · 밸브 닫힘");
			break;
		}
		case ETargetKind::Cdu:
		{
			M.Title = S.Name;
			const bool bRows = S.CduRows > 0;
			const FString NoRow = TEXT("맡은 줄이 없는 CDU");
			M.Options.Add(Make(EAction::CduPumpFail, TEXT("운전 펌프 고장(대기 펌프로 전환)"), {}, 0, bRows, bRows ? FString() : NoRow));
			M.Options.Add(Make(EAction::CduPumpRepair, TEXT("펌프 수리"), {}, 0, bRows, bRows ? FString() : NoRow));
			M.Subtitle = bRows ? FString::Printf(TEXT("%s · 맡은 줄 %d개"), *S.Detail, S.CduRows) : S.Detail;
			break;
		}
		case ETargetKind::Crah:
			M.Title = S.Name;
			M.Options.Add(Make(EAction::CrahPower, S.bPowered ? TEXT("정지(전원 차단)") : TEXT("다시 가동")));
			M.Subtitle = S.bPowered ? S.Detail : S.Detail + TEXT(" · 정지됨");
			break;
		case ETargetKind::Spine:
			M.Title = S.Name;
			M.Options.Add(Make(EAction::SpinePower, S.bPowered ? TEXT("전원 끄기") : TEXT("전원 켜기")));
			M.Subtitle = S.bPowered ? S.Detail : S.Detail + TEXT(" · 꺼짐");
			break;
		case ETargetKind::PlantUnit:
		{
			M.Title = S.Name;
			const FString Off = TEXT("설비 계산이 꺼져 있음(vrg.Plant.Enable 1 뒤 R)");
			const bool bOn = S.bPlantActive;
			if (S.PlantKind == EPlantKind::Pump)
				M.Options.Add(Make(EAction::PlantPumpTrip, TEXT("펌프 고장(대기 펌프 기동)"), {}, 0, bOn && !S.bPlantFailed,
					!bOn ? Off : S.bPlantFailed ? FString(TEXT("이미 고장")) : FString()));
			else if (S.PlantKind == EPlantKind::Economizer)
				M.Options.Add(Make(EAction::None, TEXT("고장 선택지 없음"), {}, 0, false, TEXT("이코노마이저는 고장 모델이 없음")));
			else
			{
				const bool bFan = S.PlantKind == EPlantKind::DryCooler;
				// 2026-12-08: the aimed unit itself fails or is repaired (FFacilityPlant::PickFaultUnit).
				M.Options.Add(Make(EAction::PlantTripMore, bFan ? TEXT("이 장비 팬 고장") : TEXT("이 장비 고장"), {}, 0, bOn && !S.bPlantFailed,
					!bOn ? Off : S.bPlantFailed ? FString(TEXT("이미 고장")) : FString()));
				M.Options.Add(Make(EAction::PlantTripLess, TEXT("이 장비 복구"), {}, 0, bOn && S.bPlantFailed,
					!bOn ? Off : !S.bPlantFailed ? FString(TEXT("고장 아님")) : FString()));
			}
			M.Subtitle = FString::Printf(TEXT("%s%s"), *S.Detail,
				S.PlantKind == EPlantKind::Pump || S.PlantKind == EPlantKind::Economizer ? (S.bPlantFailed ? TEXT(" · 고장") : TEXT(""))
				: *FString::Printf(TEXT(" · 같은 종류 %d대 중 고장 %d"), S.PlantUnits, S.PlantTripped));
			break;
		}
		default:
			M.Kind = ETargetKind::None;
			break;
		}
		return M;
	}

	void RefreshDependent(FMenu& M, const FTargetState& S)
	{
		if (M.Kind != ETargetKind::Rack || !S.bTrayAimed) return;
		const int32 PartIdx = M.FindOption(EAction::RackPart), LeakIdx = M.FindOption(EAction::RackLeak), RepIdx = M.FindOption(EAction::RackRepair);
		if (PartIdx == INDEX_NONE || LeakIdx == INDEX_NONE || RepIdx == INDEX_NONE) return;
		const int32 Part = M.Options[PartIdx].Value;
		const double Hole = S.PartHolesM.IsValidIndex(Part) ? S.PartHolesM[Part] : 0.0;
		M.Options[LeakIdx].Label = Hole > 0.0 ? TEXT("구멍 크기 바꾸기") : TEXT("랙 안 누수 만들기");
		M.Options[RepIdx].bEnabled = Hole > 0.0;
		M.Options[RepIdx].Label = Hole > 0.0 ? FString::Printf(TEXT("이 부위 수리 (지금 %s)"), *FormatHoleMm(Hole)) : FString(TEXT("이 부위 수리"));
		M.Options[RepIdx].Note = Hole > 0.0 ? FString() : FString(TEXT("이 부위에 열린 구멍 없음"));
	}

	void KeepChoices(FMenu& New, const FMenu& Old)
	{
		if (New.Kind != Old.Kind || New.Title != Old.Title || New.Options.Num() != Old.Options.Num()) return;
		New.Selected = FMath::Clamp(Old.Selected, 0, New.Options.Num() - 1);
		for (int32 I = 0; I < New.Options.Num(); ++I)
			if (New.Options[I].Action == Old.Options[I].Action && New.Options[I].Values.Num() == Old.Options[I].Values.Num())
				New.Options[I].Value = Old.Options[I].Value;
	}
}
