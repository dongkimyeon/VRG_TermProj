#pragma once
#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "DataCenterLayoutHud.generated.h"

struct FVrgHudV2State;
struct FVrgNoiseView;

// Passive viewport-pixel outline only; input stays with the controller.
// 2026-11-24 UI demo: vrg.Ui.Style 1 draws the new HUD (DataCenterHudV2.cpp) instead of the key-hint text and W4 box.
UCLASS()
class VRG_TERMPROJ_API ADataCenterLayoutHud : public AHUD
{
	GENERATED_BODY()
public:
	virtual void DrawHUD() override;
	// New HUD: true when Screen (viewport pixels) is over a panel drawn last frame; the controller then keeps the click
	// out of the scene (2026-11-25). Always false in the previous style.
	bool IsPointerOverPanel(const FVector2D& Screen) const;
private:
	void DrawTemperatureLabels();
	void DrawAirLegend(float BottomMargin = 20.f);
	void DrawRackLeakTool(float Left = 10.f, float Top = 90.f, float MaxWidth = 1100.f);
	void DrawHudV2();
	float DrawAirLegendV2(float BottomMargin);   // returns the legend height (0 when none)
	void DrawNoiseOverlay();
	// 2026-11-28 noise in the new UI (DataCenterNoiseHudV2.cpp): receiver dots, picked-point callout, colour bar.
	bool GatherNoiseView(FVrgNoiseView& Out) const;
	void DrawNoiseV2(float LegendBottomMargin);
	// The picked receiver's callout: chip rectangle and texts (shared by the drawing and the label layout).
	bool NoiseCallout(const FVrgNoiseView& V, float S, FBox2D& OutChip, FString& OutHead, FString& OutRest) const;
	// 2026-12-01: screen areas the 3D labels must leave free (the noise callout), filled before the labels are laid out.
	TArray<FBox2D> LabelReserved;
	void DrawMarquee();
	// 2026-12-02 fault interaction menu next to the crosshair (DataCenterFaultHudV2.cpp, new UI, simulation mode).
	void DrawFaultMenuV2();
	void DrawFaultMarksV2();
	bool FaultMenuRect(float S, FBox2D& Out) const;
	TSharedPtr<FVrgHudV2State> V2;
	TArray<FBox2D> PanelRects;   // panels drawn this frame, viewport pixels (display only)
};
