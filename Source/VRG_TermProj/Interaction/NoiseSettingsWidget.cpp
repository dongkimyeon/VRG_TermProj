#include "Interaction/NoiseSettingsWidget.h"
#include "Interaction/DataCenterDebugController.h"
#include "Interaction/VrgUiStyle.h"
#include "Actors/DataCenterSimulationActor.h"
#include "Visualization/NoiseAudio.h"
#include "Simulation/Acoustics/NoiseEnvelope.h"
#include "Simulation/Acoustics/NoiseListener.h"
#include "Blueprint/WidgetTree.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Components/Border.h"
#include "Components/ButtonSlot.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/TextBlock.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Styling/CoreStyle.h"

namespace
{
	using namespace VrgUi::Theme;

	// Actions (button numbers).
	constexpr int32 ActSound = 0;
	constexpr int32 ActWall0 = 10;                 // + preset index
	constexpr int32 ActOpen0 = 20;                 // + index into OpenPercents
	constexpr int32 ActExact = 30, ActCompressed = 31, ActStrong = 32;
	constexpr double DefaultCompress = .35;        // vrg.Noise.Audio.Compress default
	constexpr int32 ActAmbient0 = 50;              // + index into AmbientC
	constexpr double AmbientC[] = {35.0, 25.0, 15.0};
	constexpr int32 ActQuieter = 40, ActLouder = 41, ActGainReset = 42;
	constexpr int32 ActClose = 99;
	constexpr double OpenPercents[] = {0.0, 0.1, 1.0, 5.0};

	IConsoleVariable* Var(const TCHAR* Name) { return IConsoleManager::Get().FindConsoleVariable(Name); }

	ADataCenterSimulationActor* FindSim(UWorld* World)
	{
		if (!World) return nullptr;
		for (TActorIterator<ADataCenterSimulationActor> It(World); It; ++It) return *It;
		return nullptr;
	}

	AVrgNoiseAudioActor* FindAudio(UWorld* World)
	{
		if (!World) return nullptr;
		for (TActorIterator<AVrgNoiseAudioActor> It(World); It; ++It) return *It;
		return nullptr;
	}

	FButtonStyle ButtonStyle(bool bSelected)
	{
		const FLinearColor Normal = bSelected ? AccentDim() : WithAlpha(Text(), .04f);
		const FLinearColor Hover = bSelected ? Accent() : WithAlpha(Text(), .10f);
		const FLinearColor Outline = bSelected ? WithAlpha(Accent(), .95f) : Line();
		FButtonStyle S;
		S.SetNormal(FSlateRoundedBoxBrush(Normal, Radius(5.f), Outline, 1.f));
		S.SetHovered(FSlateRoundedBoxBrush(Hover, Radius(5.f), Outline, 1.f));
		S.SetPressed(FSlateRoundedBoxBrush(Accent(), Radius(5.f), Outline, 1.f));
		S.SetNormalPadding(FMargin(0.f));
		S.SetPressedPadding(FMargin(0.f));
		return S;
	}
}

void UNoiseSettingsButton::HandleClicked()
{
	if (UNoiseSettingsWidget* W = Owner.Get()) W->DoAction(Action);
}

UTextBlock* UNoiseSettingsWidget::AddText(UVerticalBox* Body, const FString& Value, int32 Size, const FLinearColor& Color, bool bBold)
{
	auto* T = WidgetTree->ConstructWidget<UTextBlock>();
	T->SetText(FText::FromString(Value));
	T->SetAutoWrapText(true);
	T->SetFont(FCoreStyle::GetDefaultFontStyle(bBold ? "Bold" : "Regular", Size));
	T->SetColorAndOpacity(FSlateColor(Color));
	Body->AddChildToVerticalBox(T)->SetPadding(FMargin(0, 0, 0, 6));
	return T;
}

UNoiseSettingsButton* UNoiseSettingsWidget::AddButton(UHorizontalBox* Row, const FString& Label, int32 Action)
{
	auto* B = WidgetTree->ConstructWidget<UNoiseSettingsButton>();
	B->Action = Action;
	B->Owner = this;
	B->OnClicked.AddDynamic(B, &UNoiseSettingsButton::HandleClicked);
	auto* T = WidgetTree->ConstructWidget<UTextBlock>();
	T->SetText(FText::FromString(Label));
	T->SetFont(FCoreStyle::GetDefaultFontStyle("Regular", 12));
	T->SetJustification(ETextJustify::Center);
	B->AddChild(T);
	if (auto* S = Cast<UButtonSlot>(B->GetContentSlot())) S->SetPadding(FMargin(8, 5, 8, 5));
	auto* RowSlot = Row->AddChildToHorizontalBox(B);
	RowSlot->SetPadding(FMargin(0, 0, 6, 0));
	RowSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	Buttons.Add(B);
	return B;
}

void UNoiseSettingsWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	auto* Canvas = WidgetTree->ConstructWidget<UCanvasPanel>();
	WidgetTree->RootWidget = Canvas;
	PanelBorder = WidgetTree->ConstructWidget<UBorder>();
	PanelBorder->SetBrush(FSlateRoundedBoxBrush(PanelHi(), Radius(10.f), Line(), 1.f));
	PanelBorder->SetPadding(FMargin(18, 14, 18, 14));
	auto* PanelSlot = Canvas->AddChildToCanvas(PanelBorder);
	PanelSlot->SetAnchors(FAnchors(1.f, .5f));
	PanelSlot->SetAlignment(FVector2D(1.0, .5));
	PanelSlot->SetPosition(FVector2D(-16, 0));
	PanelSlot->SetAutoSize(true);
	auto* Width = WidgetTree->ConstructWidget<USizeBox>();
	Width->SetWidthOverride(430.f);   // UI pixels; wrapped text needs a fixed width
	PanelBorder->SetContent(Width);
	auto* Scroll = WidgetTree->ConstructWidget<UScrollBox>();   // small windows: scroll instead of clipping
	Width->SetMaxDesiredHeight(820.f);
	Width->SetContent(Scroll);
	auto* Body = WidgetTree->ConstructWidget<UVerticalBox>();
	Scroll->AddChild(Body);

	auto Row = [&]()
	{
		auto* R = WidgetTree->ConstructWidget<UHorizontalBox>();
		Body->AddChildToVerticalBox(R)->SetPadding(FMargin(0, 0, 0, 8));
		return R;
	};
	auto Section = [&](const TCHAR* Title) { AddText(Body, Title, 13, Text2(), true)->SetAutoWrapText(false); };

	AddText(Body, TEXT("소음 소리 설정  (K 닫기)"), 16, Text(), true);
	Readout = AddText(Body, TEXT(""), 12, Text());

	Section(TEXT("소리"));
	{
		auto* R = Row();
		AddButton(R, TEXT("소리 켜기·끄기 (M)"), ActSound);
		AddButton(R, TEXT("닫기"), ActClose);
	}

	Section(TEXT("건물 벽·지붕 재질 (방 밖에서 들리는 크기)"));
	{
		UHorizontalBox* R = nullptr;
		for (int32 I = 0; I < VrgNoise::EnvelopeWallPresetCount(); ++I)
		{
			if (I % 3 == 0) R = Row();
			const VrgNoise::FEnvelopeWallPreset& P = VrgNoise::EnvelopeWallPreset(I);
			AddButton(R, FString::Printf(TEXT("%s\nRw %.0f%s"), P.Label, P.Rw, P.bEstimate ? TEXT(" (추정)") : TEXT("")), ActWall0 + I);
		}
	}
	Section(TEXT("열린 부분 (환기구·문틈·루버)"));
	{
		auto* R = Row();
		for (int32 I = 0; I < UE_ARRAY_COUNT(OpenPercents); ++I)
			AddButton(R, OpenPercents[I] == 0.0 ? FString(TEXT("닫힘 0%")) : FString::Printf(TEXT("%g%%"), OpenPercents[I]), ActOpen0 + I);
	}
	WallNote = AddText(Body, TEXT(""), 11, Text3());

	Section(TEXT("외기 온도 (마당 드라이쿨러 팬)"));
	{
		auto* R = Row();
		for (int32 I = 0; I < UE_ARRAY_COUNT(AmbientC); ++I)
			AddButton(R, I == 0 ? FString::Printf(TEXT("%.0f °C (설계)"), AmbientC[I]) : FString::Printf(TEXT("%.0f °C"), AmbientC[I]), ActAmbient0 + I);
	}
	PlantNote = AddText(Body, TEXT(""), 11, Text3());

	Section(TEXT("재생 크기"));
	{
		auto* R = Row();
		AddButton(R, TEXT("강하게 압축 (기본)"), ActStrong);
		AddButton(R, TEXT("보통 압축"), ActCompressed);
		AddButton(R, TEXT("계산 비율 그대로"), ActExact);
	}
	{
		auto* R = Row();
		AddButton(R, TEXT("음량 -6 dB"), ActQuieter);
		AddButton(R, TEXT("0 dB"), ActGainReset);
		AddButton(R, TEXT("음량 +6 dB"), ActLouder);
	}
	PlayNote = AddText(Body, TEXT(""), 11, Text3());
	Refresh();
}

void UNoiseSettingsWidget::DoAction(int32 Action)
{
	ADataCenterSimulationActor* Sim = FindSim(GetWorld());
	if (Action == ActClose)
	{
		if (auto* C = Cast<ADataCenterDebugController>(GetOwningPlayer())) C->SetNoisePanelOpen(false);
		return;
	}
	if (Action == ActSound)
	{
		if (IConsoleVariable* V = Var(TEXT("vrg.Noise.Audio"))) V->Set(V->GetInt() == 0 ? 1 : 0, ECVF_SetByConsole);
	}
	else if (Action >= ActWall0 && Action < ActWall0 + VrgNoise::EnvelopeWallPresetCount())
	{
		if (Sim) Sim->SetNoiseEnvelopeRw(VrgNoise::EnvelopeWallPreset(Action - ActWall0).Rw);
	}
	else if (Action >= ActOpen0 && Action < ActOpen0 + int32(UE_ARRAY_COUNT(OpenPercents)))
	{
		if (Sim) Sim->SetNoiseEnvelopeOpenFraction(OpenPercents[Action - ActOpen0] / 100.0);
	}
	else if (Action == ActExact || Action == ActCompressed || Action == ActStrong)
	{
		if (IConsoleVariable* V = Var(TEXT("vrg.Noise.Audio.Compress")))
			V->Set(Action == ActExact ? 1.f : Action == ActCompressed ? .5f : float(DefaultCompress), ECVF_SetByConsole);
	}
	else if (Action >= ActAmbient0 && Action < ActAmbient0 + int32(UE_ARRAY_COUNT(AmbientC)))
	{
		// The same as vrg.Plant.Ambient <C>: the plant model then decides the drycooler fans (they stop when the air is
		// not colder than the water).
		if (Sim)
		{
			Sim->GetMutableFacilityPlant().SetAmbientK(AmbientC[Action - ActAmbient0] + 273.15);
			UE_LOG(LogTemp, Display, TEXT("[Plant] 외기 %.2f C (소리 설정 창)"), AmbientC[Action - ActAmbient0]);
		}
	}
	else if (Action == ActQuieter || Action == ActLouder || Action == ActGainReset)
	{
		if (IConsoleVariable* V = Var(TEXT("vrg.Noise.Audio.GainDb")))
		{
			const float Db = Action == ActGainReset ? 0.f : FMath::Clamp(V->GetFloat() + (Action == ActLouder ? 6.f : -6.f), -30.f, 24.f);
			V->Set(Db, ECVF_SetByConsole);
		}
	}
	if (Sim)
		UE_LOG(LogTemp, Display, TEXT("[NoiseAudio] 설정 창: 동작 %d -> 벽 Rw %.0f dB, 열린 부분 %.1f%%"), Action, Sim->GetNoiseEnvelopeRw(),
			100.0 * Sim->GetNoiseEnvelopeOpenFraction());
	Refresh();
}

void UNoiseSettingsWidget::NativeTick(const FGeometry& Geometry, float DeltaSeconds)
{
	Super::NativeTick(Geometry, DeltaSeconds);
	RefreshAccumS += DeltaSeconds;
	if (RefreshAccumS >= .25) Refresh();
}

void UNoiseSettingsWidget::Refresh()
{
	RefreshAccumS = 0.0;
	ADataCenterSimulationActor* Sim = FindSim(GetWorld());
	const AVrgNoiseAudioActor* Audio = FindAudio(GetWorld());
	const IConsoleVariable* SoundVar = Var(TEXT("vrg.Noise.Audio"));
	const IConsoleVariable* CompressVar = Var(TEXT("vrg.Noise.Audio.Compress"));
	const IConsoleVariable* GainVar = Var(TEXT("vrg.Noise.Audio.GainDb"));
	const IConsoleVariable* RefVar = Var(TEXT("vrg.Noise.Audio.RefDb"));
	const bool bSound = SoundVar && SoundVar->GetInt() != 0;
	const double Compress = CompressVar ? CompressVar->GetFloat() : .5;
	const double GainDb = GainVar ? GainVar->GetFloat() : 0.0;
	const double Rw = Sim ? Sim->GetNoiseEnvelopeRw() : VrgNoise::DefaultEnvelopeRw;
	const double Open = Sim ? Sim->GetNoiseEnvelopeOpenFraction() : 0.0;

	FString Lines;
	if (!bSound) Lines = TEXT("소리 꺼짐 - '소리 켜기·끄기'를 누르세요.");
	else if (!Audio || !Audio->IsPlaying()) Lines = TEXT("소리 준비 중(시뮬레이션 모드에서 소음 모델을 짓는 중)…");
	else
	{
		const VrgNoise::FListenerMix& Mix = Audio->GetLastMix();
		const TCHAR* Where = Mix.bInRoom ? TEXT("방 안") : Mix.bOutdoor ? TEXT("방 밖(건물 바깥)") : TEXT("방 밖");
		Lines = FString::Printf(TEXT("카메라 위치: %s\n계산 소음: %s"), Where,
			Mix.TotalDb.IsSet() ? *FString::Printf(TEXT("%.1f dBA"), *Mix.TotalDb) : TEXT("-"));
		if (Mix.TotalPa2 > 0.0 && Mix.EnvelopePa2 > 0.0)
			Lines += FString::Printf(TEXT("  (벽 너머 %s %.0f%%)"), Mix.bInRoom ? TEXT("드라이쿨러") : TEXT("실내 장비"), 100.0 * Mix.EnvelopePa2 / Mix.TotalPa2);
		const double RefDb = RefVar ? RefVar->GetFloat() : 92.0;
		const double Rms = FMath::Pow(10.0, GainDb / 20.0) * VrgNoise::PlaybackRms(Mix.TotalPa2, RefDb, .25, .3, Compress);
		Lines += FString::Printf(TEXT("\n재생 크기: %s"), Rms > 0.0 ? *FString::Printf(TEXT("%.0f dBFS"), 20.0 * FMath::LogX(10.0, Rms)) : TEXT("무음"));
		Lines += Mix.bPlantRunning ? TEXT("\n설비 계산 켬: 마당 드라이쿨러 팬 소리 포함")
			: TEXT("\n설비 계산 꺼짐: 드라이쿨러 소리 없음(vrg.Plant.Enable 1)");
	}
	Readout->SetText(FText::FromString(Lines));

	double R[VrgNoise::EnvelopeOctaves];
	VrgNoise::EnvelopeCompositeReductionDb(Rw, Open, R);
	WallNote->SetText(FText::FromString(FString::Printf(TEXT("지금: Rw %.0f dB, 열림 %.1f%% -> 1 kHz 차음 %.1f dB. 벽은 방 밖 소리와 방 안의 드라이쿨러 소리에 함께 쓰인다."),
		Rw, 100.0 * Open, R[4])));
	PlayNote->SetText(FText::FromString(FString::Printf(TEXT("압축 %.2f (1 = 계산 비율 그대로, 0.5 = 기준보다 작은 소리의 dB 차를 절반으로) · 음량 %+.0f dB. 표시 dBA는 늘 계산값."),
		Compress, GainDb)));
	const double AmbC = Sim ? Sim->GetFacilityPlant().GetAmbientK() - 273.15 : 35.0;
	if (!Sim || !Sim->IsFacilityPlantActive())
		PlantNote->SetText(FText::FromString(TEXT("설비 계산 꺼짐: 마당 드라이쿨러 소리 없음.")));
	else
	{
		const double FanKw = (Sim->GetFacilityPlant().GetFanElectricW() + Sim->GetFacilityPlant().GetCwFanElectricW()) / 1000.0;
		PlantNote->SetText(FText::FromString(FString::Printf(TEXT("외기 %.0f °C · 드라이쿨러 팬 전력 %.1f kW%s"), AmbC, FanKw,
			FanKw < .05 ? TEXT("\n팬 정지 = 소리 없음: 외기가 물(설정 32 °C)보다 차갑지 않으면 드라이쿨러가 식힐 수 없어 팬이 멈추고 칠러가 대신한다. 외기를 낮추면 팬이 서서히(약 20 s) 돈다.")
				: TEXT(""))));
	}

	for (UNoiseSettingsButton* B : Buttons)
	{
		bool bSelected = false;
		const int32 A = B->Action;
		if (A == ActSound) bSelected = bSound;
		else if (A >= ActWall0 && A < ActWall0 + VrgNoise::EnvelopeWallPresetCount())
			bSelected = FMath::Abs(VrgNoise::EnvelopeWallPreset(A - ActWall0).Rw - Rw) < 1e-6;
		else if (A >= ActOpen0 && A < ActOpen0 + int32(UE_ARRAY_COUNT(OpenPercents)))
			bSelected = FMath::Abs(OpenPercents[A - ActOpen0] / 100.0 - Open) < 1e-9;
		else if (A == ActExact) bSelected = Compress >= .999;
		else if (A == ActCompressed) bSelected = FMath::Abs(Compress - .5) < 1e-3;
		else if (A == ActStrong) bSelected = FMath::Abs(Compress - DefaultCompress) < 1e-3;
		else if (A >= ActAmbient0 && A < ActAmbient0 + int32(UE_ARRAY_COUNT(AmbientC)))
			bSelected = Sim && FMath::Abs(AmbC - AmbientC[A - ActAmbient0]) < 1e-6;
		else if (A == ActGainReset) bSelected = FMath::Abs(GainDb) < 1e-3;
		B->SetStyle(ButtonStyle(bSelected));
		if (auto* T = Cast<UTextBlock>(B->GetChildAt(0))) T->SetColorAndOpacity(FSlateColor(bSelected ? OnAccent() : Text()));
	}
}

#include "HAL/IConsoleManager.h"
static FAutoConsoleCommandWithWorld GVrgNoisePanelCommand(TEXT("vrg.Noise.Panel"),
	TEXT("Open or close the noise sound settings panel (simulation mode), as the K key does."),
	FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
	{
		auto* C = World ? Cast<ADataCenterDebugController>(World->GetFirstPlayerController()) : nullptr;
		if (C) C->SetNoisePanelOpen(!C->IsNoisePanelOpen());
	}));
