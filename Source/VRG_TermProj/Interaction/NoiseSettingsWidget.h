#pragma once

// 2026-12-08 (사용자: "명령어로 입력하는 거 직관적이게 UI로"): 소음 소리·벽 재질·열린 부분·재생 크기를 버튼으로 바꾸는 창.
// 시뮬레이션 모드에서 K(또는 콘솔 vrg.Noise.Panel)로 열고 닫는다. 창이 열려 있어도 카메라·다른 키는 그대로 쓴다(커서만 보임).
// 버튼은 기존 경로만 부른다: 벽 = ADataCenterSimulationActor::SetNoiseEnvelopeRw/OpenFraction(vrg.Noise.Wall·WallOpen과 같음),
// 소리·재생 = vrg.Noise.Audio·Audio.Compress·Audio.GainDb 콘솔 변수. 읽는 값은 AVrgNoiseAudioActor의 마지막 계산(표시 전용).
#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/Button.h"
#include "NoiseSettingsWidget.generated.h"

class UBorder;
class UTextBlock;
class UVerticalBox;
class UNoiseSettingsWidget;

// Non-focusable button that carries an action number (keyboard shortcuts stay with the viewport).
UCLASS()
class UNoiseSettingsButton : public UButton
{
	GENERATED_BODY()
public:
	UNoiseSettingsButton() { InitIsFocusable(false); }
	int32 Action = 0;
	TWeakObjectPtr<UNoiseSettingsWidget> Owner;
	UFUNCTION() void HandleClicked();
};

UCLASS()
class VRG_TERMPROJ_API UNoiseSettingsWidget : public UUserWidget
{
	GENERATED_BODY()
public:
	void DoAction(int32 Action);

protected:
	virtual void NativeOnInitialized() override;
	virtual void NativeTick(const FGeometry& Geometry, float DeltaSeconds) override;

private:
	UNoiseSettingsButton* AddButton(class UHorizontalBox* Row, const FString& Label, int32 Action);
	UTextBlock* AddText(UVerticalBox* Body, const FString& Value, int32 Size, const FLinearColor& Color, bool bBold = false);
	void Refresh();

	UPROPERTY() TObjectPtr<UBorder> PanelBorder;
	UPROPERTY() TObjectPtr<UTextBlock> Readout;
	UPROPERTY() TObjectPtr<UTextBlock> WallNote;
	UPROPERTY() TObjectPtr<UTextBlock> PlayNote;
	UPROPERTY() TObjectPtr<UTextBlock> PlantNote;
	UPROPERTY() TArray<TObjectPtr<UNoiseSettingsButton>> Buttons;
	double RefreshAccumS = 1.0;
};
