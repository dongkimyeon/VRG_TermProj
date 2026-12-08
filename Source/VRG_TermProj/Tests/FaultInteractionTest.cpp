// 2026-12-02 고장 상호작용: 메뉴 모델(화면 없이)과, 조준 → 메뉴 → 적용이 기존 고장 경로(누수 지점·예약 이벤트·전원)로
// 실제 계산에 들어가는지 확인한다. 물리 값 기준은 기존 테스트(누수 유량 > 0, 수력 수렴, 전역 열수지)를 그대로 쓴다.
#include "Misc/AutomationTest.h"
#include "Interaction/FaultInteraction.h"
#include "Interaction/FaultInteractor.h"
#include "Actors/AirFieldDebugActor.h"
#include "Actors/CoolingDistributionUnitActor.h"
#include "Actors/DataCenterRoomActor.h"
#include "Actors/DataCenterSimulationActor.h"
#include "Actors/RackThermalActor.h"
#include "Actors/SpineCabinetActor.h"
#include "Simulation/Core/SimUnits.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Interaction/DataCenterDebugController.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/PlayerInput.h"
#include "Components/InputComponent.h"
#include "Components/LineBatchComponent.h"
#include "HAL/IConsoleManager.h"
#include "InputKeyEventArgs.h"
#include "Camera/PlayerCameraManager.h"

#if WITH_DEV_AUTOMATION_TESTS
using namespace VrgFault;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVrgFaultMenuModel, "VRG.Interaction.FaultMenu",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)
bool FVrgFaultMenuModel::RunTest(const FString&)
{
	// Pipe site: sizes 1..30 mm + rupture, default 3 mm, repair only with a hole.
	FTargetState Pipe; Pipe.Kind = ETargetKind::PipeSite; Pipe.Name = TEXT("배관"); Pipe.Detail = TEXT("줄 1 공급 헤더"); Pipe.RuptureM = .05;
	FMenu M = BuildMenu(Pipe);
	TestEqual(TEXT("pipe rows"), M.Options.Num(), 2);
	TestEqual(TEXT("pipe sizes + rupture"), M.Options[0].Values.Num(), PipeHoleSizesM().Num() + 1);
	TestEqual(TEXT("default 3 mm"), M.Options[0].Values[M.Options[0].Value], FString(TEXT("3.0 mm")));
	TestFalse(TEXT("repair needs a hole"), M.Options[1].bEnabled);
	M.ChangeValue(-3); TestEqual(TEXT("value wraps down"), M.Options[0].Value, PipeHoleSizesM().Num());
	M.ChangeValue(1); TestEqual(TEXT("value wraps up"), M.Options[0].Value, 0);
	M.MoveSelection(-1); TestEqual(TEXT("selection wraps"), M.Selected, 1);
	Pipe.HoleM = .005;
	TestTrue(TEXT("repair with a hole"), BuildMenu(Pipe).Options[1].bEnabled);
	TestTrue(TEXT("hole label"), BuildMenu(Pipe).Options[0].Label.Contains(TEXT("바꾸기")));

	// Rack: without a tray the leak rows are off; with a tray the repair row follows the chosen part's hole.
	FTargetState Rack; Rack.Kind = ETargetKind::Rack; Rack.Name = TEXT("랙 #1");
	FMenu R = BuildMenu(Rack);
	TestFalse(TEXT("no tray: leak off"), R.Options[R.FindOption(EAction::RackLeak)].bEnabled);
	TestTrue(TEXT("valve on"), R.Options[R.FindOption(EAction::RackValve)].bEnabled);
	Rack.bTrayAimed = true; Rack.PartHolesM = { 0, 0, .003, 0, 0 };
	R = BuildMenu(Rack); RefreshDependent(R, Rack);
	TestTrue(TEXT("plate default, its hole -> repair on"), R.Options[R.FindOption(EAction::RackRepair)].bEnabled);
	R.Selected = R.FindOption(EAction::RackPart); R.ChangeValue(1); RefreshDependent(R, Rack);
	TestFalse(TEXT("other part has no hole -> repair off"), R.Options[R.FindOption(EAction::RackRepair)].bEnabled);
	FMenu R2 = BuildMenu(Rack); KeepChoices(R2, R); RefreshDependent(R2, Rack);
	TestTrue(TEXT("same target keeps row and values"), R2.Selected == R.Selected && R2.Options[R2.FindOption(EAction::RackPart)].Value == 3);
	Rack.bRouted = false;
	TestFalse(TEXT("unrouted rack: valve off"), BuildMenu(Rack).Options[BuildMenu(Rack).FindOption(EAction::RackValve)].bEnabled);

	// Plant: off when the plant is not computed; trip counts bound the rows.
	FTargetState Plant; Plant.Kind = ETargetKind::PlantUnit; Plant.Name = TEXT("CHW 냉수 칠러 1"); Plant.PlantKind = EPlantKind::Chiller; Plant.PlantUnits = 2;
	FMenu Pm = BuildMenu(Plant);
	TestTrue(TEXT("plant off -> rows off with a note"), !Pm.Options[0].bEnabled && Pm.Options[0].Note.Contains(TEXT("vrg.Plant.Enable")));
	Plant.bPlantActive = true; Plant.PlantTripped = 1; Pm = BuildMenu(Plant);
	TestTrue(TEXT("aimed unit healthy: fail on, repair off"), Pm.Options[0].bEnabled && !Pm.Options[1].bEnabled);
	Plant.bPlantFailed = true; Pm = BuildMenu(Plant);
	TestTrue(TEXT("aimed unit failed: fail off, repair on"), !Pm.Options[0].bEnabled && Pm.Options[1].bEnabled);
	Plant.bPlantFailed = false;
	Plant.PlantKind = EPlantKind::Economizer;
	TestFalse(TEXT("economizer has no fault"), BuildMenu(Plant).Options[0].bEnabled);
	FTargetState None;
	TestTrue(TEXT("no target -> empty"), BuildMenu(None).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVrgFaultInteractionApply, "VRG.Interaction.FaultApply",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)
bool FVrgFaultInteractionApply::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	auto* Room = World->SpawnActor<ADataCenterRoomActor>(); Room->bUseGjConnections = false;
	auto* Rack = World->SpawnActor<ARackThermalActor>(FVector(200, 150, 0), FRotator::ZeroRotator);
	Rack->ApplyGb200Nvl72Preset(); Rack->bShowReadout = false; Rack->LayoutId = TEXT("fault_rack");
	auto* Spine = World->SpawnActor<ASpineCabinetActor>(FVector(200, -250, 0), FRotator::ZeroRotator);
	auto* Cdu = World->SpawnActor<ACoolingDistributionUnitActor>(FVector(-100, 150, 0), FRotator::ZeroRotator);
	World->SpawnActor<AAirFieldDebugActor>()->bShowSummary = false;
	auto* Sim = World->SpawnActor<ADataCenterSimulationActor>(); Sim->bShowSummary = false; Sim->bFacilityPlant = false; Sim->MaxStepsPerFrame = 16;
	Room->RebuildRoomNow(); Sim->EnterSimulationMode();
	auto Run = [&](int32 Steps) { for (int32 I = 0; I < Steps / 5; ++I) Sim->Tick(.1f); };
	auto Done = [&]() { Sim->EnterLayoutMode(); GEngine->DestroyWorldContext(World); World->DestroyWorld(false); };
	FFaultInteractor F;
	FString Msg;
	auto Pick = [&](EAction A, int32 Value) { F.Menu.Selected = F.Menu.FindOption(A); if (F.Menu.Current() && Value >= 0) F.Menu.Options[F.Menu.Selected].Value = Value; };
	auto ApplyNow = [&]() { const bool b = F.Apply(Sim, Room, F.Target, F.Menu, Msg); AddInfo(FString::Printf(TEXT("apply %d: %s"), b ? 1 : 0, *Msg)); return b; };

	// Rack: aim at the first liquid tray from the front.
	const auto* H = Room->GetInRackHandles(Rack);
	if (!TestNotNull(TEXT("rack internal network"), H) || H->Slots.IsEmpty()) { Done(); return false; }
	const auto& Slot = Rack->Params.Slots[H->Slots[0]];
	const FVector RackEye = SimUnits::UnrealToMeters(Rack->GetActorTransform().TransformPosition(FVector(250, 0, (Slot.BottomZM + .5 * Slot.HeightM) * 100)));
	F.Update(World, Sim, Room, RackEye, -Rack->GetActorForwardVector());
	TestEqual(TEXT("aim at rack front"), int32(F.Target.Kind), int32(ETargetKind::Rack));
	TestEqual(TEXT("rack name like the HUD"), F.Menu.Title, FString(TEXT("랙 #1")));
	TestTrue(TEXT("tray aimed"), Sim->GetLiveLeakSites().IsValidIndex(F.Target.TrayBaseSite));
	const int32 Plate = F.Target.TrayBaseSite + DefaultRackPart;
	TestTrue(TEXT("plate site of the aimed tray"), Sim->GetLiveLeakSites().IsValidIndex(Plate) && Sim->GetLiveLeakSites()[Plate].InternalSite == DefaultRackPart);
	Pick(EAction::RackLeak, 1);
	TestTrue(TEXT("rack leak applied"), ApplyNow());
	Run(25);
	TestTrue(TEXT("3 mm plate leak solved with flow"), Sim->GetLiveLeakHoleDiameterM(Plate) == .003 && Sim->GetLiveLeakFlowM3s(Plate) > 0.0);
	TestTrue(TEXT("fault record has the leak"), Sim->GetFaultMonitor().GetLeaks().Num() >= 1);
	F.Update(World, Sim, Room, RackEye, -Rack->GetActorForwardVector());
	TestTrue(TEXT("repair row on after the hole"), F.Menu.Options[F.Menu.FindOption(EAction::RackRepair)].bEnabled);
	Pick(EAction::RackRepair, -1); ApplyNow(); Run(5);
	TestEqual(TEXT("repaired: zero flow"), Sim->GetLiveLeakFlowM3s(Plate), 0.0);
	Pick(EAction::RackValve, -1); ApplyNow(); Run(5);
	TestTrue(TEXT("valve closed through the event path"), Room->IsRackValveClosed(Rack));
	F.Update(World, Sim, Room, RackEye, -Rack->GetActorForwardVector());
	Pick(EAction::RackValve, -1);
	TestTrue(TEXT("menu offers opening"), F.Menu.Current() && F.Menu.Current()->Label.Contains(TEXT("열기")));
	ApplyNow(); Run(5);
	TestFalse(TEXT("valve reopened"), Room->IsRackValveClosed(Rack));

	// CDU: from its far side, the running pump fails (standby takes over), then repair.
	F.Update(World, Sim, Room, SimUnits::UnrealToMeters(FVector(-450, 150, 100)), FVector(1, 0, 0));
	TestEqual(TEXT("aim at CDU"), int32(F.Target.Kind), int32(ETargetKind::Cdu));
	Pick(EAction::CduPumpFail, -1); ApplyNow(); Run(5);
	TestEqual(TEXT("one CDU pump failed"), Cdu->GetFailedPumps(), 1);
	TestTrue(TEXT("standby left"), Cdu->HasHealthyPump());
	Pick(EAction::CduPumpRepair, -1); ApplyNow();
	TestEqual(TEXT("CDU repaired"), Cdu->GetFailedPumps(), 0);

	// Spine: power off from the side.
	F.Update(World, Sim, Room, SimUnits::UnrealToMeters(FVector(200, -600, 100)), FVector(0, 1, 0));
	TestEqual(TEXT("aim at spine"), int32(F.Target.Kind), int32(ETargetKind::Spine));
	Pick(EAction::SpinePower, -1); ApplyNow();
	TestFalse(TEXT("spine off"), Spine->IsPowered());
	Run(5);

	// Pipe: an external site seen from above or beside, 5 mm.
	int32 PipeSite = INDEX_NONE;
	const auto& Sites = Sim->GetLiveLeakSites();
	for (int32 I = 0; I < Sites.Num() && PipeSite == INDEX_NONE; ++I)
	{
		if (Sites[I].InternalSite != INDEX_NONE) continue;
		for (const FVector& D : { FVector(0, 0, -1), FVector(1, 0, 0), FVector(-1, 0, 0), FVector(0, 1, 0), FVector(0, -1, 0) })
		{
			F.Update(World, Sim, Room, Sites[I].PositionM - 1.5 * D, D);
			if (F.Target.Kind == ETargetKind::PipeSite && F.Target.Site == I) { PipeSite = I; break; }
		}
	}
	if (TestTrue(TEXT("an external pipe site can be aimed"), PipeSite != INDEX_NONE))
	{
		Pick(EAction::PipeHole, 3);
		TestTrue(TEXT("pipe hole applied"), ApplyNow());
		Run(25);
		TestTrue(TEXT("5 mm pipe leak solved with flow"), Sim->GetLiveLeakHoleDiameterM(PipeSite) == .005 && Sim->GetLiveLeakFlowM3s(PipeSite) > 0.0);
	}
	TestTrue(TEXT("hydraulics and air converged, energy bound"), Sim->GetSnapshot().bHydraulicsConverged && Sim->GetSnapshot().bAirPressureConverged
		&& FMath::Abs(Sim->GetSnapshot().NormalizedEnergyResidual) < 1e-9);
	AddInfo(FString::Printf(TEXT("global normalized residual %.6g, leaks recorded %d"), Sim->GetSnapshot().NormalizedEnergyResidual, Sim->GetFaultMonitor().GetLeaks().Num()));

	// Restart (R): interactive events are not replayed.
	int32 Interactive = 0; for (const auto& E : Sim->EvalEvents) Interactive += E.bInteractive ? 1 : 0;
	TestTrue(TEXT("interactive events were scheduled"), Interactive >= 3);
	Sim->EnterLayoutMode(); Sim->EnterSimulationMode();
	Interactive = 0; for (const auto& E : Sim->EvalEvents) Interactive += E.bInteractive ? 1 : 0;
	TestEqual(TEXT("restart drops interactive events"), Interactive, 0);
	Run(10);
	TestEqual(TEXT("no CDU fault replayed"), Cdu->GetFailedPumps(), 0);
	TestFalse(TEXT("no valve replayed"), Room->IsRackValveClosed(Rack));
	Done();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVrgInteractionRuntimeOutlines, "VRG.Interaction.RuntimeOutlines",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)
bool FVrgInteractionRuntimeOutlines::RunTest(const FString&)
{
	IConsoleVariable* DebugDraw = IConsoleManager::Get().FindConsoleVariable(TEXT("r.EnableDrawDebugHelpers"));
	if (!TestNotNull(TEXT("engine debug draw switch"), DebugDraw)) return false;
	const int32 PreviousDebugDraw = DebugDraw->GetInt();
	const auto Priority = static_cast<EConsoleVariableFlags>(DebugDraw->GetFlags() & ECVF_SetByMask);
	DebugDraw->Set(0, Priority);

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	World->UpdateWorldComponents(false, false);
	World->SpawnActor<ARackThermalActor>(FVector(500, 0, 0), FRotator::ZeroRotator);
	auto* Spine = World->SpawnActor<ASpineCabinetActor>(FVector(500, -250, 0), FRotator::ZeroRotator);
	auto* Sim = World->SpawnActor<ADataCenterSimulationActor>();
	Sim->bShowSummary = false;
	auto* Controller = World->SpawnActor<ADataCenterDebugController>();
	Controller->bFrameEquipmentOnStart = false;
	ULineBatchComponent* LineBatch = World->GetLineBatcher(UWorld::ELineBatcherType::World);
	if (TestNotNull(TEXT("world line batch"), LineBatch))
	{
		auto CountLines = [LineBatch](const FColor& Color)
		{
			int32 Count = 0;
			for (const FBatchedLine& Line : LineBatch->BatchedLines)
				if (Line.Color == FLinearColor(Color)) ++Count;
			return Count;
		};
		Sim->EnterLayoutMode();
		TestEqual(TEXT("rack selected in layout"), Controller->DemoSelectRacks(1), 1);
		Controller->Tick(.016f);
		TestEqual(TEXT("selected rack submits 12 green edges with debug drawing off"), CountLines(FColor::Green), 12);

		LineBatch->Flush();
		Sim->EnterSimulationMode();
		Spine->SetPowered(false);
		Controller->Tick(.016f);
		const FColor FaultRed(235, 45, 45);
		TestEqual(TEXT("fault submits 12 red edges with debug drawing off"), CountLines(FaultRed), 12);
		TestEqual(TEXT("fault keeps its HUD tag"), Controller->GetFaultMarks().Num(), 1);

		LineBatch->Flush();
		Spine->SetPowered(true);
		Controller->Tick(.016f);
		TestEqual(TEXT("repaired equipment submits no red edges"), CountLines(FaultRed), 0);
		TestTrue(TEXT("repaired equipment has no fault tag"), Controller->GetFaultMarks().IsEmpty());
	}
	Sim->EnterLayoutMode();
	World->DestroyWorld(false);
	DebugDraw->Set(PreviousDebugDraw, Priority);
	return true;
}

// 2026-12-02 사용자: 메뉴를 고르려고 화살표를 누르면 카메라가 같이 움직였다(DefaultPawn 엔진 축: 위·아래 = 앞뒤, 좌·우 = 회전,
// Space = 위로). 화살표·Space의 몫만 빠지고 W·E는 그대로인지 본다.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVrgFaultMenuKeysKeepCamera, "VRG.Interaction.FaultMenuKeysKeepCamera",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)
bool FVrgFaultMenuKeysKeepCamera::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	auto* Sim = World->SpawnActor<ADataCenterSimulationActor>(); Sim->bShowSummary = false;
	auto* C = World->SpawnActor<ADataCenterDebugController>();
	auto* Pawn = World->SpawnActor<ADefaultPawn>();
	C->Possess(Pawn);
	C->PlayerInput = NewObject<UPlayerInput>(C);
	C->PlayerCameraManager = World->SpawnActor<APlayerCameraManager>();
	C->PlayerCameraManager->InitializeFor(C);
	C->bFrameEquipmentOnStart = false;
	Sim->EnterSimulationMode();
	C->RefreshInteractionInputMode();
	if (!Pawn->InputComponent) { Pawn->InputComponent = NewObject<UInputComponent>(Pawn); Pawn->SetupPlayerInputComponent(Pawn->InputComponent); }
	C->FilterPawnMenuKeys();   // what PlayerTick does first (the full tick needs a registered input stack)
	TestFalse(TEXT("simulation lets the pawn move"), C->IsMoveInputIgnored());
	auto Axis = [&](const TCHAR* Name, float V)
	{
		for (FInputAxisBinding& B : Pawn->InputComponent->AxisBindings) if (B.AxisName == Name) B.AxisDelegate.Execute(V);
	};
	auto Key = [&](FKey K, EInputEvent E)
	{
		C->PlayerInput->InputKey(FInputKeyEventArgs(nullptr, INPUTDEVICEID_NONE, K, E, FPlatformTime::Cycles64()));
		C->PlayerInput->ProcessInputStack(TArray<UInputComponent*>(), .016f, false);
	};
	auto Pending = [&]() { const FVector V = Pawn->GetPendingMovementInputVector(); Pawn->ConsumeMovementInputVector(); return V; };
	Pending();
	Key(EKeys::Up, IE_Pressed); Axis(TEXT("DefaultPawn_MoveForward"), 1.f);
	TestTrue(TEXT("Up arrow alone: no forward move"), Pending().IsNearlyZero());
	Key(EKeys::W, IE_Pressed); Axis(TEXT("DefaultPawn_MoveForward"), 2.f);
	TestTrue(TEXT("W still moves while Up is held"), Pending().Size() > .5);
	Key(EKeys::W, IE_Released); Key(EKeys::Up, IE_Released);
	Key(EKeys::Down, IE_Pressed); Axis(TEXT("DefaultPawn_MoveForward"), -1.f);
	TestTrue(TEXT("Down arrow alone: no backward move"), Pending().IsNearlyZero());
	Key(EKeys::Down, IE_Released);
	Key(EKeys::SpaceBar, IE_Pressed); Axis(TEXT("DefaultPawn_MoveUp"), 1.f);
	TestTrue(TEXT("Space alone: no rise"), Pending().IsNearlyZero());
	Key(EKeys::SpaceBar, IE_Released);
	Axis(TEXT("DefaultPawn_MoveUp"), 1.f);
	TestTrue(TEXT("E (same axis) still rises"), Pending().Z > .5);
	Key(EKeys::Left, IE_Pressed);
	const FRotator Before = C->RotationInput;
	Axis(TEXT("DefaultPawn_TurnRate"), -1.f);
	TestTrue(TEXT("Left arrow alone: no turn"), C->RotationInput.Equals(Before, 0));
	Key(EKeys::Left, IE_Released);
	Sim->EnterLayoutMode(); World->DestroyWorld(false);
	return true;
}
#endif
