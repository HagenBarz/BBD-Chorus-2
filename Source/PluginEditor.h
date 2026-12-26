/*
  ==============================================================================

    BBD Chorus 2 | PluginEditor.h

  ==============================================================================
*/

#pragma once
#include <JuceHeader.h>
#include "PluginProcessor.h"
//==============================================================================
namespace CE2Colours
{
    const juce::Colour chassis     { 0xff4fb3d9 };  // helles Türkis
    const juce::Colour chassisDark { 0xff2e87ab };
    const juce::Colour knobBody    { 0xff1a1a1a };
    const juce::Colour knobEdge    { 0xff333333 };
    const juce::Colour knobPointer { 0xfff0f0f0 };
    const juce::Colour labelText   { 0xff0d2a33 };
}
//==============================================================================
class BBDChorus2LookAndFeel : public juce::LookAndFeel_V4
{
public:
    void drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float startAngle, float endAngle,
                           juce::Slider&) override;
};
//==============================================================================
class BBDChorus2LEDButton : public juce::Button
{
public:
    BBDChorus2LEDButton() : juce::Button ("bypass")
    {
        setClickingTogglesState (true);
        setToggleState (false, juce::dontSendNotification);
    }
    void paintButton (juce::Graphics& g, bool, bool) override;
};
//==============================================================================
class BBDChorus2Editor : public juce::AudioProcessorEditor
{
public:
    BBDChorus2Editor (BBDChorus2Processor&);
    ~BBDChorus2Editor() override;
    void paint (juce::Graphics&) override;
    void resized() override;
private:
    BBDChorus2Processor& audioProcessor;
    BBDChorus2LookAndFeel     lnf;
    juce::Slider rateSlider, depthSlider, mixSlider;
    juce::Label  rateLabel, depthLabel, mixLabel, titleLabel;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> rateAttachment, depthAttachment, mixAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    std::unique_ptr<ButtonAttachment> bypassAttachment;
    BBDChorus2LEDButton ledButton;
    // Reference design size used for proportional scaling
    static constexpr float designW = 300.0f;
    static constexpr float designH = 200.0f;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BBDChorus2Editor)
};