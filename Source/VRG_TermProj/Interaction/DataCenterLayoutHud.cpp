#include "Interaction/DataCenterLayoutHud.h"
#include "Interaction/DataCenterDebugController.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Actors/DataCenterSimulationActor.h"
#include "Visualization/AirFlowView.h"
#include "Visualization/AirFlowView.h"
#include "Actors/RackThermalActor.h"
#include "Actors/SpineCabinetActor.h"
#include "Simulation/Core/SimUnits.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Interaction/VrgUiStyle.h"
#include "Interaction/VrgHudPaint.h"
#include "Interaction/VrgNoiseView.h"

namespace
{
	TAutoConsoleVariable<int32> CVarHudTemps(TEXT("vrg.Hud.Temps"), 1,
		TEXT("Simulation mode temperature labels in the viewport (2026-10-22 user request): over each cabinet its hottest part, at each inlet sensor the sensor reading and the rack coolant in -> out. 0 = off."));
	// UI choice, not a physical range: beyond it only the cabinet temperature shows.
	TAutoConsoleVariable<float> CVarHudTempsRange(TEXT("vrg.Hud.TempsRange"), 15.f,
		TEXT("Camera distance [m] within which the inlet sensor labels (air + coolant) show."));

	// Display colour bands (UI only, not limits the model enforces): parts below 60 / 75 C, inlets below the ASHRAE
	// recommended 27 C / allowable 32 C.
	FLinearColor PartColor(double C) { return C < 60.0 ? FLinearColor(.45f, 1.f, .45f) : C < 75.0 ? FLinearColor(1.f, .85f, .2f) : FLinearColor(1.f, .3f, .25f); }
	FLinearColor InletColor(double C) { return C <= 27.0 ? FLinearColor(.7f, .9f, 1.f) : C <= 32.0 ? FLinearColor(1.f, .65f, .2f) : FLinearColor(1.f, .3f, .25f); }
}

// Labels at world points [cm], centred, with a shadow; skipped behind the camera.
void ADataCenterLayoutHud::DrawTemperatureLabels()
{
	if (CVarHudTemps.GetValueOnGameThread() == 0 || !Canvas || !GetWorld()) return;
	ADataCenterSimulationActor* Sim = nullptr;
	for (TActorIterator<ADataCenterSimulationActor> It(GetWorld()); It; ++It) { Sim = *It; break; }
	if (!Sim || Sim->GetSimMode() != ESimMode::Simulation) return;   // layout mode has no computed state to show
	const FVrgDashboardRacks Racks = Sim->BuildDashboardRacks(INDEX_NONE);
	if (Racks.Rows.IsEmpty()) return;
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	APlayerController* PC = GetOwningPlayerController();
	if (!Font || !PC) return;
	FVector EyeCm; FRotator ViewRot;
	PC->GetPlayerViewPoint(EyeCm, ViewRot);
	const FVector ViewDir = ViewRot.Vector();
	TMap<FString, AActor*> Cabinets;
	for (TActorIterator<ARackThermalActor> It(GetWorld()); It; ++It) Cabinets.Add(It->GetName(), *It);
	for (TActorIterator<ASpineCabinetActor> It(GetWorld()); It; ++It) Cabinets.Add(It->GetName(), *It);
	// 2026-11-17 (user report): labels were drawn through other cabinets, so a rack hidden behind a row showed its
	// numbers over an empty spot and the number at one screen place changed with the viewpoint. A label is now hidden
	// when another cabinet's box lies between the eye and the label. Analytic boxes: most display meshes have no
	// collision, so no physics trace. Display only.
	struct FOccluder { const AActor* Actor; FTransform T; FBox LocalCm; };
	TArray<FOccluder> Occluders;
	for (const TPair<FString, AActor*>& C : Cabinets)
	{
		FVector SizeM;
		if (!ADataCenterDebugController::PlaceableBoxM(C.Value, SizeM)) continue;
		Occluders.Add({ C.Value, C.Value->GetActorTransform(),
			FBox(FVector(-SizeM.X * 50.0, -SizeM.Y * 50.0, 0.0), FVector(SizeM.X * 50.0, SizeM.Y * 50.0, SizeM.Z * 100.0)) });
	}
	auto Occluded = [&](const FVector& WorldCm, const AActor* LabelOwner)
	{
		for (const FOccluder& O : Occluders)
		{
			if (O.Actor == LabelOwner) continue;
			const FVector A = O.T.InverseTransformPosition(EyeCm), B = O.T.InverseTransformPosition(WorldCm);
			if (O.LocalCm.IsInside(A)) continue;   // camera inside a cabinet: do not hide everything
			if (FMath::LineBoxIntersection(O.LocalCm, A, B, B - A)) return true;
		}
		return false;
	};
	// Collected first, then drawn nearest first; a label that would overlap one already drawn is skipped, so the
	// overview stays readable and moving closer reveals the rest.
	// Priority first (0 leak alarm, 1 cabinet, 2 inlet sensor / unit, 3 pipe point), then distance.
	struct FLabel { float X, Y, W, H; int32 Priority; double DistCm; FString Text; FLinearColor Color; };
	TArray<FLabel> Labels;
	auto Label = [&](const FVector& WorldCm, const FString& Text, const FLinearColor& Color, int32 Priority = 1, const AActor* LabelOwner = nullptr)
	{
		const double Dist = FVector::DotProduct(WorldCm - EyeCm, ViewDir);
		if (Dist <= 0.0) return;
		if (Priority > 0 && Occluded(WorldCm, LabelOwner)) return;   // leak alarms (priority 0) always show
		const FVector Screen = Canvas->Project(WorldCm);
		float W = 0.f, H = 0.f;
		Canvas->TextSize(Font, Text, W, H);
		const float X = Screen.X - 0.5f * W, Y = Screen.Y - 0.5f * H;
		if (X + W < 0.f || Y + H < 0.f || X > Canvas->ClipX || Y > Canvas->ClipY) return;
		Labels.Add({ X, Y, W, H, Priority, Dist, Text, Color });
	};
	const double SensorLabelRangeCm = SimUnits::MetersToCentimeters(FMath::Max(CVarHudTempsRange.GetValueOnGameThread(), 0.f));
	const FVrgEvaluation& Eval = Sim->GetEvaluation();
	for (const FVrgDashboardRackRow& R : Racks.Rows)
	{
		AActor* const* Found = Cabinets.Find(R.Name);
		FVector SizeM;
		if (!Found || !ADataCenterDebugController::PlaceableBoxM(*Found, SizeM)) continue;
		const FTransform T = (*Found)->GetActorTransform();
		// Rule 2: K -> C only here. The cabinet's "current temperature" is its hottest part (the limit that matters).
		const double PartC = SimUnits::KelvinToCelsius(R.HottestPartK);
		Label(T.TransformPosition(FVector(0, 0, SizeM.Z * 100.0 + 25.0)), FString::Printf(TEXT("%.1f °C"), PartC), PartColor(PartC), 1, *Found);
		// The inlet sensor sits on the front face (+X, the side the cabinet takes its air from), mid height.
		const FVector SensorCm = T.TransformPosition(FVector(SizeM.X * 50.0 + 15.0, 0, SizeM.Z * 50.0));
		if (FVector::Dist(SensorCm, EyeCm) > SensorLabelRangeCm) continue;
		const FVrgEvaluation::FInletStats In = Eval.GetInlet(R.Inlet);
		const double AirC = SimUnits::KelvinToCelsius(In.bSensorHasReading ? In.SensorLastK : R.InletNowK);
		const FString Coolant = R.Kind == TEXT("rack")
			? FString::Printf(TEXT("수냉 %.1f -> %.1f °C"), SimUnits::KelvinToCelsius(R.CoolantInK), SimUnits::KelvinToCelsius(R.CoolantOutK))
			: FString(TEXT("공랭 전용"));
		Label(SensorCm, FString::Printf(TEXT("흡기 %.1f °C | %s"), AirC, *Coolant), InletColor(AirC), 2, *Found);
	}
	// 2026-10-22 instruments: units / CDUs and pipe points within the range (a dot marks every pipe point there), leak
	// alarms everywhere.
	const FInstrumentBank& Instruments = Sim->GetInstruments();
	for (int32 I = 0; I < Instruments.Num(); ++I)
	{
		const FInstrumentPoint& P = Instruments.GetPoint(I);
		const FVector WorldCm = SimUnits::MetersToUnreal(P.PositionM);
		if (Instruments.IsLeakAlarm(I))
		{
			Label(WorldCm, FString::Printf(TEXT("누수 감지 %.0f s | %s"), Instruments.GetLeakAlarmTimeS(I), *P.Label), FLinearColor(1.f, .2f, .2f), 0);
			continue;
		}
		if (P.bWaterContact) continue; // Non-alarm readiness/state is in the aimed-rack panel, not a fabricated temperature channel.
		if (FVector::Dist(WorldCm, EyeCm) > SensorLabelRangeCm || FVector::DotProduct(WorldCm - EyeCm, ViewDir) <= 0.0) continue;
		const bool bPipe = P.Site == EInstrumentSite::PlantPipe || P.Site == EInstrumentSite::RoomPipe;
		if (bPipe)
		{
			const FVector Screen = Canvas->Project(WorldCm);
			DrawRect(FLinearColor(.3f, 1.f, .8f), Screen.X - 2.f, Screen.Y - 2.f, 4.f, 4.f);
		}
		const FString Text = Sim->DescribeInstrument(I);
		if (!Text.IsEmpty()) Label(WorldCm + FVector(0, 0, bPipe ? 12.0 : 0.0), Text, bPipe ? FLinearColor(.75f, .95f, .9f) : FLinearColor(.95f, .9f, .7f), bPipe ? 3 : 2);
	}
	// W6: W4 water states (after the leak alarms in priority, plan L6). Wet = cyan, tripped = orange, damaged = red.
	{
		TArray<ADataCenterSimulationActor::FWaterImpactView> Views;
		Sim->GetWaterImpactViews(Views);
		for (const auto& V : Views)
		{
			const TCHAR* State = V.Phase >= 3 ? TEXT("침수 손상") : V.Phase == 2 ? TEXT("침수 트립") : TEXT("젖음");
			const FLinearColor C = V.Phase >= 3 ? FLinearColor(1.f, .25f, .25f) : V.Phase == 2 ? FLinearColor(1.f, .6f, .1f) : FLinearColor(.3f, .85f, 1.f);
			const FString Text = V.Slot != INDEX_NONE ? FString::Printf(TEXT("%s | %s 슬롯 %d"), State, *V.EquipmentId, V.Slot) : FString::Printf(TEXT("%s | %s"), State, *V.EquipmentId);
			Label(SimUnits::MetersToUnreal(V.CenterM + FVector(0, 0, V.HalfM.Z)), Text, C, V.Phase >= 2 ? 0 : 1);
		}
	}
	if (VrgUi::IsNewStyle())
	{
		// 2026-11-24 UI demo: short rack names in the labels (same numbering as the new HUD's event log). Display only.
		TArray<TPair<FString, FString>> Names;
		int32 RackNo = 0, SpineNo = 0;
		for (const FVrgDashboardRackRow& R : Racks.Rows)
			Names.Add({ R.Name, R.Kind == TEXT("rack") ? FString::Printf(TEXT("랙 #%d"), ++RackNo) : FString::Printf(TEXT("스파인 #%d"), ++SpineNo) });
		for (FLabel& L : Labels)
		{
			const FString Short = VrgUi::ShortenNames(L.Text, Names);
			if (Short == L.Text) continue;
			float W = 0.f, Hh = 0.f;
			Canvas->TextSize(Font, Short, W, Hh);
			L.X += .5f * (L.W - W); L.W = W; L.Text = Short;
		}
	}
	Labels.Sort([](const FLabel& A, const FLabel& B) { return A.Priority != B.Priority ? A.Priority < B.Priority : A.DistCm < B.DistCm; });
	if (VrgUi::IsNewPanels())
	{
		// 2026-11-27 demo (vrg.Ui.Panels 1): callout chips. The chip sits above its world point with a short stem and a
		// dot; the part before the first " | " is the headline (in the value colour), the rest is muted. Same labels,
		// same priority/distance order and the same "skip if it would overlap" rule as below. Display only.
		using namespace VrgUi::Theme;
		VrgUi::FHudPaint P;
		P.C = Canvas;
		P.S = VrgUi::HudScale(Canvas->ClipX, Canvas->ClipY);
		const float S = P.S, Pad = 7.f * S, ChipH = 20.f * S, Lift = 12.f * S;
		TArray<FBox2D> Taken = LabelReserved;   // the noise callout area stays free
		for (const FLabel& L : Labels)
		{
			FString Head = L.Text, Rest;
			L.Text.Split(TEXT(" | "), &Head, &Rest);
			if (Head.IsEmpty()) Head = L.Text;
			Rest.ReplaceInline(TEXT(" | "), TEXT("  ·  "));
			const float Hw = P.Measure(Head, 10.f, true).X, Rw = Rest.IsEmpty() ? 0.f : P.Measure(Rest, 9.5f).X;
			const float W = 3.f * S + Pad + Hw + (Rest.IsEmpty() ? 0.f : 8.f * S + Rw) + Pad;
			const float Ax = L.X + .5f * L.W, Ay = L.Y + .5f * L.H;   // the projected world point
			const float X0 = Ax - .5f * W, Y0 = Ay - Lift - ChipH;
			const FBox2D Box(FVector2D(X0 - 3.f * S, Y0 - 2.f * S), FVector2D(X0 + W + 3.f * S, Ay + 3.f * S));
			bool bOverlap = false;
			for (const FBox2D& D : Taken) bOverlap |= D.Intersect(Box);
			if (bOverlap) continue;
			Taken.Add(Box);
			const bool bAlarm = L.Priority == 0;
			P.Rect(Ax - .5f, Y0 + ChipH, 1.f, Lift - 2.f * S, WithAlpha(L.Color, .7f));
			P.Rect(Ax - 2.f * S, Ay - 2.f * S, 4.f * S, 4.f * S, L.Color);
			P.Rect(X0, Y0, W, ChipH, bAlarm ? WithAlpha(Red(), VrgUi::ActiveTheme().bLight ? .92f : .30f) : WithAlpha(Panel(), FMath::Max(Panel().A, .90f)));
			P.Frame(X0, Y0, W, ChipH, bAlarm ? WithAlpha(Red(), .9f) : Line());
			P.Rect(X0, Y0, 3.f * S, ChipH, L.Color);
			const float Cy = Y0 + .5f * ChipH;
			float Tx = X0 + 3.f * S + Pad;
			// Light theme: the headline in the body colour (the value colour stays on the strip and the dot).
			const FLinearColor HeadCol = bAlarm ? FLinearColor::White : VrgUi::ActiveTheme().bLight ? Text() : L.Color;
			Tx += P.TextMid(Head, Tx, Cy, 10.f, HeadCol, true);
			if (!Rest.IsEmpty()) P.TextMid(Rest, Tx + 8.f * S, Cy, 9.5f, bAlarm ? FLinearColor::White : Text2());
		}
		return;
	}
	TArray<FBox2f> Drawn;
	for (const FLabel& L : Labels)
	{
		const FBox2f Box(FVector2f(L.X - 5.f, L.Y - 3.f), FVector2f(L.X + L.W + 5.f, L.Y + L.H + 3.f));
		bool bOverlap = false;
		for (const FBox2f& D : Drawn) bOverlap |= D.Intersect(Box);
		if (bOverlap) continue;
		Drawn.Add(Box);
		DrawRect(FLinearColor(0, 0, 0, .55f), L.X - 3.f, L.Y - 1.f, L.W + 6.f, L.H + 2.f);
		DrawText(L.Text, L.Color, L.X, L.Y, Font);
	}
}

// The air view's colour bar (bottom right): mode, average window, gradient with five values.
void ADataCenterLayoutHud::DrawAirLegend(float BottomMargin)
{
	if (!Canvas || !GetWorld()) return;
	ADataCenterSimulationActor* Sim = nullptr;
	for (TActorIterator<ADataCenterSimulationActor> It(GetWorld()); It; ++It) { Sim = *It; break; }
	if (!Sim) return;
	TArray<FAirFlowLegend> Legends;
	FString Note;
	Sim->GetAirFlowLegends(Legends, Note);
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (Legends.IsEmpty() || !Font) return;
	const float BarW = 320.f, BarH = 14.f, Pad = 10.f, LineH = Font->GetMaxCharHeight() + 4.f;
	// As wide as the longest text (the note can be longer than the bar).
	float TextW = 0.f, TextH = 0.f;
	Canvas->TextSize(Font, Note, TextW, TextH);
	for (const FAirFlowLegend& L : Legends) { float W = 0.f; Canvas->TextSize(Font, FString::Printf(TEXT("%s [%s]"), *L.Title, *L.Unit), W, TextH); TextW = FMath::Max(TextW, W); }
	const float BoxW = FMath::Max(BarW, TextW) + 2.f * Pad, BoxH = Pad + LineH + Legends.Num() * (LineH + BarH + LineH + 4.f) + Pad;
	const float X0 = Canvas->ClipX - BoxW - 20.f, Y0 = Canvas->ClipY - BoxH - BottomMargin;
	DrawRect(FLinearColor(0, 0, 0, .6f), X0, Y0, BoxW, BoxH);
	float Y = Y0 + Pad;
	DrawText(Note, FLinearColor(.85f, .9f, 1.f), X0 + Pad, Y, Font);
	Y += LineH;
	for (const FAirFlowLegend& L : Legends)
	{
		DrawText(FString::Printf(TEXT("%s [%s]"), *L.Title, *L.Unit), FLinearColor::White, X0 + Pad, Y, Font);
		Y += LineH;
		constexpr int32 Steps = 64;
		for (int32 S = 0; S < Steps; ++S)
			DrawRect(AirFlowView::Colormap((S + .5) / Steps), X0 + Pad + BarW * S / Steps, Y, BarW / Steps + 1.f, BarH);
		Y += BarH + 2.f;
		for (int32 K = 0; K <= 4; ++K)
		{
			const FString V = FString::Printf(TEXT("%g"), FMath::RoundToDouble((L.Min + (L.Max - L.Min) * K / 4.0) * 10.0) / 10.0);
			float W = 0.f, Hh = 0.f;
			Canvas->TextSize(Font, V, W, Hh);
			DrawText(V, FLinearColor(.9f, .9f, .9f), FMath::Clamp(X0 + Pad + BarW * K / 4.f - .5f * W, X0 + Pad, X0 + Pad + BarW - W), Y, Font);
		}
		Y += LineH + 4.f;
	}
}

void ADataCenterLayoutHud::DrawHUD()
{
	Super::DrawHUD();
	const auto* Controller = Cast<ADataCenterDebugController>(GetOwningPlayerController());
	if (!Canvas || !Controller) return;
	if (VrgUi::IsNewStyle())
	{
		// 2026-11-24 UI demo: same world labels and tools, new panels (DataCenterHudV2.cpp). One scale for every panel
		// (UMG DPI curve, VrgUi::HudScale); the leak tool panel sits right of the KPI column, under the status bar.
		PanelRects.Reset();
		const float S = VrgUi::HudScale(Canvas->ClipX, Canvas->ClipY);
		// 2026-12-01: the noise callout keeps its place; 3D labels that would overlap it are skipped (same rule as two
		// labels overlapping each other).
		LabelReserved.Reset();
		{
			FVrgNoiseView NV; FBox2D Chip; FString Head, Rest;
			if (GatherNoiseView(NV) && NoiseCallout(NV, S, Chip, Head, Rest))
			{
				LabelReserved.Add(Chip.ExpandBy(FVector2D(4.f * S, 4.f * S)));
				LabelReserved.Add(FBox2D(NV.SelectedScreen - FVector2D(10.f * S, 10.f * S), NV.SelectedScreen + FVector2D(10.f * S, 10.f * S)));
				LabelReserved.Add(FBox2D(FVector2D(NV.SelectedScreen.X - 2.f * S, Chip.Max.Y), FVector2D(NV.SelectedScreen.X + 2.f * S, NV.SelectedScreen.Y)));
			}
			FBox2D FaultBox;   // 2026-12-02: the fault menu keeps its place too
			if (FaultMenuRect(S, FaultBox)) LabelReserved.Add(FaultBox.ExpandBy(FVector2D(4.f * S, 4.f * S)));
		}
		DrawTemperatureLabels();
		const float LeakLeft = 16.f * S + 288.f * S + 12.f * S;
		DrawRackLeakTool(LeakLeft, VrgUi::BarBottom(S) + 14.f * S + 5.f, FMath::Max(Canvas->ClipX - LeakLeft - 380.f * S - 28.f * S, 200.f));
		const float LegendMargin = 16.f * S + 48.f * S + 14.f * S;
		const float AirH = DrawAirLegendV2(LegendMargin);
		DrawNoiseV2(LegendMargin + (AirH > 0.f ? AirH + 10.f * S : 0.f));   // 2026-11-28: noise in the new look
		DrawFaultMarksV2();   // 2026-12-08 red tags on failed equipment, under the panels
		DrawHudV2();
		DrawFaultMenuV2();
		DrawMarquee();
		return;
	}
	DrawTemperatureLabels();   // under the key hint
	DrawRackLeakTool();
	DrawAirLegend();
	// W6: the latest W4 state changes, top right (the full record is in the report's faults).
	if (UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr)
	{
		ADataCenterSimulationActor* Sim = nullptr;
		for (TActorIterator<ADataCenterSimulationActor> It(GetWorld()); It; ++It) { Sim = *It; break; }
		TArray<FString> Events;
		if (Sim && Sim->GetSimMode() == ESimMode::Simulation) Sim->GetWaterImpactEventLines(6, Events);
		if (!Events.IsEmpty())
		{
			Events.Insert(TEXT("침수 사건 (W4, 문턱 추정)"), 0);
			float W = 0.f, H = 0.f, MaxW = 0.f;
			for (const FString& L : Events) { Canvas->TextSize(Font, L, W, H); MaxW = FMath::Max(MaxW, W); }
			const float LineH = Font->GetMaxCharHeight() + 4.f, X0 = Canvas->ClipX - MaxW - 30.f, Y0 = 20.f;
			DrawRect(FLinearColor(0, 0, 0, .6f), X0 - 8.f, Y0 - 4.f, MaxW + 16.f, Events.Num() * LineH + 8.f);
			for (int32 I = 0; I < Events.Num(); ++I)
				DrawText(Events[I], I == 0 ? FLinearColor(.8f, .9f, 1.f) : FLinearColor(1.f, .75f, .5f), X0, Y0 + I * LineH, Font);
		}
	}

	// Key hint on the canvas: the engine's on-screen message list would also print its "DisableAllScreenMessages" hint.
	TArray<FString> Lines;
	Controller->GetHelpLines(Lines);
	if (UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr)
	{
		const float LineHeight = Font->GetMaxCharHeight() + 4.f;
		float Y = 40.f;
		for (const FString& Line : Lines)
		{
			DrawText(Line, FLinearColor(0, 0, 0, .8f), 51.f, Y + 1.f, Font);  // shadow for light backgrounds
			DrawText(Line, FLinearColor(.71f, .86f, 1.f), 50.f, Y, Font);
			Y += LineHeight;
		}
		TArray<FString> RoomLines;
		Controller->GetRoomBoundsMessage().ParseIntoArrayLines(RoomLines);
		FRoomAirDomainSettings Preview; bool bValid = false;
		Controller->GetRoomBoundsPreview(Preview, bValid);
		for (const auto& Line : RoomLines)
		{
			DrawText(Line, FLinearColor(0, 0, 0, .8f), 51.f, Y + 1.f, Font);
			DrawText(Line, bValid ? FLinearColor(1, .65f, 0) : FLinearColor::Red, 50.f, Y, Font);
			Y += LineHeight;
		}
		RoomLines.Reset(); Controller->GetRoomCeilingEditMessage().ParseIntoArrayLines(RoomLines);
		FRoomCeilingPlate CeilingPreview; bValid=false;
		Controller->GetRoomCeilingPreview(CeilingPreview,bValid);
		for(const auto& Line:RoomLines)
		{
			DrawText(Line,FLinearColor(0,0,0,.8f),51.f,Y+1.f,Font);
			DrawText(Line,bValid ? FLinearColor(1,.65f,0) : FLinearColor::Red,50.f,Y,Font);
			Y+=LineHeight;
		}
	}

	DrawMarquee();
	DrawNoiseOverlay();
}
