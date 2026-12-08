// 2026-12-02 고장 상호작용 메뉴(새 UI): 시뮬레이션 모드에서 조준선이 장비·배관을 가리키면 화면 가운데 오른쪽에
// 선택지 목록을 그린다. 메뉴 내용은 컨트롤러의 FFaultInteractor(FaultInteraction.h 모델)가 만들고, 여기서는 그리기만 한다.
// 크기·위치·색은 UI 선택이며 물리 값이 아니다.
#include "Interaction/DataCenterLayoutHud.h"
#include "Interaction/DataCenterDebugController.h"
#include "Interaction/VrgHudPaint.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/Canvas.h"

using namespace VrgUi::Theme;

namespace
{
	constexpr float MenuW = 340.f, HeadH = 52.f, RowH = 27.f, NoteH = 20.f, FootH = 30.f, MenuGap = 46.f;

	float MenuHeight(const VrgFault::FMenu& M)
	{
		const VrgFault::FOption* Cur = M.Current();
		const bool bNote = Cur && !Cur->Note.IsEmpty();
		return HeadH + 6.f + M.Options.Num() * RowH + (bNote ? NoteH : 0.f) + 6.f + FootH;
	}
}

bool ADataCenterLayoutHud::FaultMenuRect(float S, FBox2D& Out) const
{
	const auto* C = Cast<ADataCenterDebugController>(GetOwningPlayerController());
	if (!Canvas || !C || !C->IsFaultInteractionActive() || C->GetFaultMenu().IsEmpty()) return false;
	const float W = MenuW * S, H = MenuHeight(C->GetFaultMenu()) * S;
	const float X = .5f * Canvas->ClipX + MenuGap * S;
	const float Y = FMath::Clamp(.5f * Canvas->ClipY - .35f * H, VrgUi::BarBottom(S) + 10.f * S, FMath::Max(VrgUi::BarBottom(S) + 10.f * S, Canvas->ClipY - H - 80.f * S));
	Out = FBox2D(FVector2D(X, Y), FVector2D(X + W, Y + H));
	return true;
}

// 2026-12-08 (user: "고장난 설비는 빨갛게"): a red tag over every failed piece of equipment (the controller also draws a
// red box around it in the scene). Tags take no clicks. Farther than 60 m or behind the camera: not drawn.
void ADataCenterLayoutHud::DrawFaultMarksV2()
{
	const auto* Controller = Cast<ADataCenterDebugController>(GetOwningPlayerController());
	if (!Canvas || !Controller || !Controller->PlayerCameraManager || Controller->GetFaultMarks().IsEmpty()) return;
	VrgUi::FHudPaint P;
	P.C = Canvas;
	P.S = VrgUi::HudScale(Canvas->ClipX, Canvas->ClipY);
	const float S = P.S;
	const FVector Eye = Controller->PlayerCameraManager->GetCameraLocation();
	const FVector Fwd = Controller->PlayerCameraManager->GetCameraRotation().Vector();
	const FLinearColor RedCol(.92f, .18f, .18f, 1.f);
	for (const ADataCenterDebugController::FFaultMark& M : Controller->GetFaultMarks())
	{
		const FVector Top = M.CenterCm + FVector(0, 0, FMath::Abs(M.ExtentCm.Z));
		const FVector D = Top - Eye;
		if (FVector::DotProduct(D, Fwd) <= 10.0 || D.Size() > 6000.0) continue;
		const FVector Sp = Canvas->Project(Top);
		if (Sp.X < 0 || Sp.Y < 0 || Sp.X > Canvas->ClipX || Sp.Y > Canvas->ClipY) continue;
		const float Tw = P.Measure(M.Label, 10.f, true).X + 16.f * S, Th = 20.f * S;
		const float X = Sp.X - .5f * Tw, Y = Sp.Y - Th - 8.f * S;
		P.Rect(X, Y, Tw, Th, RedCol);
		P.Frame(X, Y, Tw, Th, FLinearColor(1.f, .6f, .6f, 1.f));
		P.Tri(FVector2D(Sp.X, Sp.Y - 2.f * S), FVector2D(Sp.X - 5.f * S, Y + Th), FVector2D(Sp.X + 5.f * S, Y + Th), RedCol);
		P.TextMid(M.Label, X + 8.f * S, Y + .5f * Th, 10.f, FLinearColor::White, true);
	}
}

void ADataCenterLayoutHud::DrawFaultMenuV2()
{
	auto* Controller = Cast<ADataCenterDebugController>(GetOwningPlayerController());
	if (!Canvas || !Controller || !Controller->IsFaultInteractionActive()) return;
	VrgUi::FHudPaint P;
	P.C = Canvas;
	P.Hits = &PanelRects;
	P.S = VrgUi::HudScale(Canvas->ClipX, Canvas->ClipY);
	const float S = P.S;
	const float Cx = .5f * Canvas->ClipX, Cy = .5f * Canvas->ClipY;
	const VrgFault::FMenu& M = Controller->GetFaultMenu();
	const bool bAim = !M.IsEmpty();

	// Crosshair: a small open cross; it turns to the accent colour when something can be broken.
	{
		const FLinearColor Col = bAim ? Accent() : WithAlpha(Text(), .55f);
		const float In = 4.f * S, Out = 11.f * S, T = bAim ? 2.f : 1.5f;
		P.Line2(Cx - Out, Cy, Cx - In, Cy, Col, T); P.Line2(Cx + In, Cy, Cx + Out, Cy, Col, T);
		P.Line2(Cx, Cy - Out, Cx, Cy - In, Col, T); P.Line2(Cx, Cy + In, Cx, Cy + Out, Col, T);
		if (bAim) P.Rect(Cx - 1.f, Cy - 1.f, 2.f, 2.f, Col);
	}

	FBox2D Box;
	float ToastY = Cy + 40.f * S;
	if (bAim && FaultMenuRect(S, Box))
	{
		const float X = Box.Min.X, Y = Box.Min.Y, W = Box.GetSize().X, H = Box.GetSize().Y;
		// Leader from the crosshair to the panel.
		P.Line2(Cx + 12.f * S, Cy, X, FMath::Clamp(Cy, Y + 14.f * S, Y + H - 14.f * S), WithAlpha(Accent(), .6f), 1.f);
		P.Panel(X, Y, W, H);
		P.Rect(X, Y, 3.f * S, H, Accent());
		const FFaultTargetRef& T = Controller->GetFaultTarget();
		const float Px = X + 16.f * S, Right = X + W - 14.f * S;
		P.Text(TEXT("고장 내기"), Px, Y + 9.f * S, 8.5f, Accent(), true);
		P.TextRight(FString::Printf(TEXT("%.1f m"), T.DistanceM), Right, Y + 9.f * S, 8.5f, Text3());
		P.Text(P.Fit(M.Title, W - 40.f * S, 12.5f), Px, Y + 21.f * S, 12.5f, Text(), true);
		P.Text(P.Fit(M.Subtitle, W - 32.f * S, 9.f), Px, Y + 38.f * S, 9.f, Text2());
		P.Rect(X + 1.f, Y + HeadH * S, W - 2.f, 1.f, LineSoft());
		float Ry = Y + (HeadH + 6.f) * S;
		for (int32 I = 0; I < M.Options.Num(); ++I)
		{
			const VrgFault::FOption& O = M.Options[I];
			const bool bSel = I == M.Selected;
			const float Rc = Ry + .5f * RowH * S;
			if (bSel)
			{
				P.Rect(X + 6.f * S, Ry + 1.f * S, W - 12.f * S, RowH * S - 2.f * S, WithAlpha(Accent(), O.bEnabled ? .20f : .08f));
				P.Rect(X + 6.f * S, Ry + 1.f * S, 2.f * S, RowH * S - 2.f * S, Accent());
			}
			const FLinearColor LabelCol = !O.bEnabled ? Text3() : O.IsSelectorOnly() ? Text2() : Text();
			P.TextMid(P.Fit(O.Label, W * .52f, 10.5f), Px + 4.f * S, Rc, 10.5f, LabelCol, bSel && O.bEnabled);
			if (O.Values.IsValidIndex(O.Value))
			{
				const FString V = O.Values[O.Value];
				const float Vw = P.Measure(V, 10.5f, true).X;
				const FLinearColor ArrowCol = bSel && O.Values.Num() > 1 && O.bEnabled ? Accent() : Text3();
				// Value between two small drawn triangles (the font has no arrow glyphs).
				const float A = 4.f * S;
				P.Tri(FVector2D(Right, Rc), FVector2D(Right - A * 1.4f, Rc - A), FVector2D(Right - A * 1.4f, Rc + A), ArrowCol);
				const float Vx = Right - 12.f * S - Vw;
				P.TextMid(V, Vx, Rc, 10.5f, O.bEnabled ? Text() : Text3(), true);
				const float Lx = Vx - 8.f * S;
				P.Tri(FVector2D(Lx - A * 1.4f, Rc), FVector2D(Lx, Rc - A), FVector2D(Lx, Rc + A), ArrowCol);
			}
			else if (bSel && O.bEnabled && !O.IsSelectorOnly())
				P.TextMid(TEXT("Space"), Right - P.Measure(TEXT("Space"), 9.f, true).X, Rc, 9.f, Accent(), true);
			Ry += RowH * S;
			if (bSel && !O.Note.IsEmpty())
			{
				P.TextMid(P.Fit(O.Note, W - 44.f * S, 9.f), Px + 12.f * S, Ry + .5f * NoteH * S - 2.f * S, 9.f, O.bEnabled ? Text2() : Amber());
				Ry += NoteH * S;
			}
		}
		const float Fy = Y + H - FootH * S;
		P.Rect(X + 1.f, Fy, W - 2.f, 1.f, LineSoft());
		float Kx = Px;
		const float Fc = Fy + .5f * FootH * S;
		Kx += P.KeyHint(TEXT("위·아래"), TEXT("고르기"), Kx, Fc) + 12.f * S;
		Kx += P.KeyHint(TEXT("좌·우"), TEXT("값"), Kx, Fc) + 12.f * S;
		P.KeyHint(TEXT("Space"), TEXT("실행"), Kx, Fc);
		ToastY = Box.Max.Y + 8.f * S;
	}

	const FString Toast = Controller->GetFaultToast();
	if (!Toast.IsEmpty())
	{
		const bool bOk = Toast.StartsWith(TEXT("적용"));
		const float Tw = FMath::Min(P.Measure(Toast, 10.5f, true).X + 28.f * S, Canvas->ClipX - 40.f * S);
		const float Tx = bAim ? Cx + MenuGap * S : Cx - .5f * Tw, Th = 28.f * S;
		P.Rect(Tx, ToastY, Tw, Th, VrgUi::Theme::Panel());
		P.Frame(Tx, ToastY, Tw, Th, WithAlpha(bOk ? Teal() : Amber(), .8f));
		P.Rect(Tx, ToastY, 3.f * S, Th, bOk ? Teal() : Amber());
		P.TextMid(P.Fit(Toast, Tw - 24.f * S, 10.5f), Tx + 14.f * S, ToastY + .5f * Th, 10.5f, Text(), true);
	}
}
