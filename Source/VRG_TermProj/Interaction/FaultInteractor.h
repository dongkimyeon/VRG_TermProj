#pragma once

// 2026-12-02 고장 상호작용: 조준선(화면 가운데)으로 대상을 찾고, 대상 상태를 메뉴 모델(FaultInteraction.h)에 넘기고,
// 고른 선택지를 기존 경로로 적용한다. 게임 스레드 전용(액터를 읽고 시뮬레이션 액터의 공개 함수만 부른다, 규약 5).
//   배관·랙 안 누수: ADataCenterSimulationActor::SetLiveLeak(기존 L 도구·vrg.Leak.At과 같은 함수, 장애 기록에 남는다)
//   분기 밸브·CDU 펌프 고장·설비 장애: 지금 시각의 예약 이벤트(valve·cdupump·plant, vrg.Demo와 같은 경로, 다음 스텝 시작에 적용)
//   CDU 펌프 수리: 방 액터 RepairRowCduPumps(vrg.Cdu.PumpRepair와 같은 함수)
//   CRAH·스파인: 런타임 전원 명령(기존 SetPowered)
// 배관 구멍은 실행 중 배관 위상을 바꾸지 않으려고 방을 지을 때 만든 누수 지점 가운데 조준선에 가장 가까운 곳에 낸다(W1 규칙).
#include "CoreMinimal.h"
#include "Interaction/FaultInteraction.h"

class ADataCenterSimulationActor;
class ADataCenterRoomActor;
class AActor;
class UWorld;

struct VRG_TERMPROJ_API FFaultTargetRef
{
	VrgFault::ETargetKind Kind = VrgFault::ETargetKind::None;
	TWeakObjectPtr<AActor> Actor;          // 랙·스파인·CDU·CRAH
	int32 Site = INDEX_NONE;               // 배관 누수 지점 번호
	int32 TrayBaseSite = INDEX_NONE;       // 랙: 조준한 트레이의 부위 0 지점 번호(부위 p = 이 값 + p)
	int32 PlantEquip = INDEX_NONE;         // 설비 표시 스냅샷의 장비 번호
	double DistanceM = 0.0;
	bool SameTarget(const FFaultTargetRef& O) const { return Kind == O.Kind && Actor == O.Actor && Site == O.Site && PlantEquip == O.PlantEquip; }
};

class VRG_TERMPROJ_API FFaultInteractor
{
public:
	// UI 거리 한계 [m](물리 값 아님): 방 안 장비·배관, 설비 마당 장비.
	double RoomRangeM = 6.0, YardRangeM = 15.0;
	// 배관 지점은 조준선에서 이 거리 [m] 안이어야 한다.
	double PipeAimToleranceM = .35;

	// 눈 위치와 방향(세계 m)에서 가장 가까운 대상. 시뮬레이션 모드가 아니면 None.
	FFaultTargetRef FindTarget(UWorld* World, const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FVector& EyeM, const FVector& Dir) const;
	VrgFault::FTargetState Describe(const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FFaultTargetRef& T) const;
	// 고른 선택지를 적용한다. 메시지는 화면 알림·로그용.
	bool Apply(ADataCenterSimulationActor* Sim, ADataCenterRoomActor* Room, const FFaultTargetRef& T, const VrgFault::FMenu& Menu, FString& OutMessage) const;
	// 대상을 다시 찾아 메뉴를 만든다(같은 대상이면 고른 줄과 값을 잇는다).
	void Update(UWorld* World, const ADataCenterSimulationActor* Sim, const ADataCenterRoomActor* Room, const FVector& EyeM, const FVector& Dir);
	void Clear() { Target = FFaultTargetRef(); Menu = VrgFault::FMenu(); }

	FFaultTargetRef Target;
	VrgFault::FMenu Menu;

	// 대상 이름("랙 #3"): 대시보드 랙 행 순서로 랙·스파인을 따로 센다(게임 HUD·웹과 같은 규칙).
	static FString CabinetName(const ADataCenterSimulationActor* Sim, const AActor* Cabinet);
};
