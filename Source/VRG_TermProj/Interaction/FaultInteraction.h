#pragma once

// 2026-12-02 고장 상호작용(사용자: "기기에 가까이 가면 고장 선택지가 나오고 인터랙션으로 고장을 낸다, 배관은 바라보는 곳에
// mm를 정해 구멍"): 조준한 대상의 상태를 받아 선택지 목록을 만드는 일반 C++ 모델(UObject 없음, 화면 없이 시험).
// 고장을 실제로 내는 일은 컨트롤러가 기존 경로(누수 지점 SetLiveLeak, 예약 이벤트 valve·cdupump·plant, CRAH·스파인 전원)로
// 한다. 여기 숫자(구멍 크기 목록 등)는 UI 선택이며 물리 값이 아니다.
#include "CoreMinimal.h"

namespace VrgFault
{
	enum class ETargetKind : uint8 { None, PipeSite, Rack, Cdu, Crah, Spine, PlantUnit };
	// 설비 장비 종류(Visualization의 EPlantEquipmentKind와 같은 순서).
	enum class EPlantKind : uint8 { Pump, DryCooler, Chiller, TrimChiller, Economizer };

	enum class EAction : uint8
	{
		None,
		PipeHole, PipeRepair,                         // 배관 누수 지점(값 = 구멍 크기 목록 번호)
		RackPart, RackLeak, RackRepair, RackValve,    // RackPart는 고르기만(값 = 랙 안 부위 0~4)
		CduPumpFail, CduPumpRepair,
		CrahPower, SpinePower,
		PlantPumpTrip, PlantTripMore, PlantTripLess,
	};

	struct VRG_TERMPROJ_API FOption
	{
		EAction Action = EAction::None;
		FString Label;
		TArray<FString> Values;       // ←→로 고르는 값(없으면 비어 있음)
		int32 Value = 0;
		bool bEnabled = true;
		FString Note;                 // 못 쓰는 이유나 짧은 설명
		bool IsSelectorOnly() const { return Action == EAction::RackPart; }
	};

	// 선택지를 만들 때 필요한 대상 상태(컨트롤러가 채운다). 길이 m, 온도 없음.
	struct VRG_TERMPROJ_API FTargetState
	{
		ETargetKind Kind = ETargetKind::None;
		FString Name;                 // "랙 #3", "CDU 1", "FWS 펌프 2" ...
		FString Detail;               // 부제(지점 이름 등)
		// 배관
		double HoleM = 0.0, RuptureM = 0.0;
		// 랙
		bool bTrayAimed = false;      // 냉각수가 지나는 트레이를 조준했는지
		FString TrayName;             // "트레이 03 · Compute"
		TArray<double> PartHolesM;    // 부위 0~4의 지금 구멍 [m]
		bool bValveClosed = false, bRouted = true;
		// CDU
		int32 CduRows = 0;
		// CRAH·스파인
		bool bPowered = true;
		// 설비
		bool bPlantActive = false;
		EPlantKind PlantKind = EPlantKind::Pump;
		bool bPlantFailed = false;
		int32 PlantTripped = 0, PlantUnits = 0;
	};

	struct VRG_TERMPROJ_API FMenu
	{
		ETargetKind Kind = ETargetKind::None;
		FString Title, Subtitle;
		TArray<FOption> Options;
		int32 Selected = 0;
		bool IsEmpty() const { return Kind == ETargetKind::None || Options.IsEmpty(); }
		// 위아래: 고를 수 있는 선택지 사이를 돈다(끝에서 처음으로).
		void MoveSelection(int32 Delta);
		// 좌우: 지금 선택지의 값을 돈다.
		void ChangeValue(int32 Delta);
		const FOption* Current() const { return Options.IsValidIndex(Selected) ? &Options[Selected] : nullptr; }
		int32 FindOption(EAction Action) const;
	};

	// 배관 구멍 크기 목록 [m]: 1·2·3·5·10·20·30 mm, 마지막은 파단(관 안지름, 대상마다 다름). 기본 3 mm.
	VRG_TERMPROJ_API const TArray<double>& PipeHoleSizesM();
	inline constexpr int32 DefaultPipeHoleIndex = 2;
	// 랙 안 누수 크기 단계(기존 L 도구와 같은 1 mm · 3 mm · 호스 파단). 값 번호 + 1 = 도구 단계.
	inline constexpr int32 NumRackLeakSizes = 3;
	// 랙 안 부위 이름(InternalSite 0~4 순서: 공급 매니폴드, 공급 커넥터, 냉각 플레이트, 회수 커넥터, 회수 매니폴드).
	VRG_TERMPROJ_API const TCHAR* RackPartName(int32 Part);
	inline constexpr int32 NumRackParts = 5;
	inline constexpr int32 DefaultRackPart = 2;   // 냉각 플레이트

	VRG_TERMPROJ_API FMenu BuildMenu(const FTargetState& S);
	// 같은 대상(종류·이름)을 계속 보고 있으면 고른 줄과 값들을 이어 간다(매 프레임 새로 만들 때).
	VRG_TERMPROJ_API void KeepChoices(FMenu& New, const FMenu& Old);
	// 고른 값에 따라 바뀌는 줄(랙: 고른 부위에 구멍이 있으면 "이 부위 수리"를 켜고 누수 줄 이름을 바꾼다). KeepChoices 뒤에 부른다.
	VRG_TERMPROJ_API void RefreshDependent(FMenu& M, const FTargetState& S);
	VRG_TERMPROJ_API FString FormatHoleMm(double HoleM);
}
