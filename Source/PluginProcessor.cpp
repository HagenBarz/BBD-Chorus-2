/*
  ==============================================================================

    BBD Chorus 2 | PluginProcessor.cpp

  ==============================================================================
*/

#include "PluginProcessor.h"
#include "PluginEditor.h"

//==============================================================================
// BBDProcessor
//==============================================================================
BBDProcessor::BBDProcessor() = default;
BBDProcessor::~BBDProcessor() = default;

void BBDProcessor::prepare (double hostSampleRateIn, int maximumBlockSize)
{
    hostSampleRate = hostSampleRateIn > 1.0 ? hostSampleRateIn : 44100.0;

    // Dynamic oversampling so the internal rate stays around 176-192 kHz
    // regardless of the host rate.
    //   <= 60 kHz host  -> 4x oversampling
    //   >  60 kHz host  -> 2x oversampling
    oversamplingFactorLog2 = (hostSampleRate < 60000.0) ? 2 : 1;
    oversampledRate = hostSampleRate * static_cast<double> (1 << oversamplingFactorLog2);

    oversampling = std::make_unique<juce::dsp::Oversampling<float>> (
        1,                              // mono
        oversamplingFactorLog2,
        juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR,
        true,                           // max quality
        false);                         // no integer latency

    oversampling->initProcessing (static_cast<size_t> (maximumBlockSize));
    oversampling->reset();

    hostBuffer.setSize (1, maximumBlockSize);
    oversampledBuffer.setSize (1, maximumBlockSize * (1 << oversamplingFactorLog2));

    // Pre-emphasis: +14 dB high shelf at ~2.3 kHz (BBD Chorus 2 style).
    preEmphasis.setHighShelf (oversampledRate, 2300.0f, +14.0f, 0.7f);
    deEmphasis.setHighShelf  (oversampledRate, 2300.0f, -14.0f, 0.7f);
    phaseDisperser.prepare   (oversampledRate, 2400.0f);

    // 1-pole RC capacitor smoothing (~12.5 kHz, 6 dB/oct) matching C16 across IC1b:
    // rounds off the 90-degree vertical S&H step edges while keeping BBD artifacts intact.
    const float fs = static_cast<float> (oversampledRate);
    rcSmoothCoeff     = 1.0f - std::exp (-2.0f * juce::MathConstants<float>::pi * 12500.0f / fs);
    paramSmoothCoeff  = 1.0f - std::exp (-1.0f / (0.020f * fs));
    bypassSmoothCoeff = 1.0f - std::exp (-1.0f / (0.008f * fs));
    driftSmoothCoeff  = 10.0f / fs;
    sagAttackCoeff    = 120.0f / fs;
    sagReleaseCoeff   = 12.0f / fs;

    clock.prepare (oversampledRate);
    lfo.prepare   (oversampledRate);

    reset();
}

void BBDProcessor::reset()
{
    bbd.reset();
    clock.reset();
    lfo.reset();

    preEmphasis.reset();
    deEmphasis.reset();
    phaseDisperser.reset();

    smoothedRate   = 1.85f;
    smoothedDepth  = 0.5f;
    smoothedMix    = 0.5f;
    smoothedBypass = 0.0f;

    cachedExpandedWet = 0.0f;
    rcSmoothState     = 0.0f;
    clockDriftState   = 0.0f;
    envSagState       = 0.0f;
    dcBlockX1         = 0.0f;
    dcBlockY1         = 0.0f;

    noiseState  = 0.0f;
    randomState = initialSeed;

    if (oversampling != nullptr)
        oversampling->reset();

    if (hostBuffer.getNumSamples() > 0)
        hostBuffer.clear();
    if (oversampledBuffer.getNumSamples() > 0)
        oversampledBuffer.clear();
}

void BBDProcessor::processChannel (juce::AudioBuffer<float>& buffer, int channelIndex,
                                   float rateHz, float depth01, float mix01, bool bypassed)
{
    if (oversampling == nullptr || buffer.getNumSamples() == 0)
        return;

    const int numSamples = buffer.getNumSamples();
    const float bypassTarget = bypassed ? 1.0f : 0.0f;

    // Puffer sicherstellen (falls Block größer als beim prepare)
    if (hostBuffer.getNumSamples() < numSamples)
    {
        hostBuffer.setSize (1, numSamples, false, false, true);
        oversampledBuffer.setSize (1, numSamples * (1 << oversamplingFactorLog2),
                                   false, false, true);
    }

    // Host-Kanal in den Arbeitspuffer kopieren
    hostBuffer.copyFrom (0, 0, buffer, channelIndex, 0, numSamples);

    // Block hochskalieren
    juce::dsp::AudioBlock<float> hostBlock (hostBuffer);
    auto smallBlock = hostBlock.getSubBlock (0, static_cast<size_t> (numSamples));
    auto upBlock = oversampling->processSamplesUp (smallBlock);

    // Intern durch alle oversampled Samples laufen
    const int upSamples = static_cast<int> (upBlock.getNumSamples());
    auto* upData = upBlock.getChannelPointer (0);

    for (int i = 0; i < upSamples; ++i)
        upData[i] = processOversampledSample (upData[i], rateHz, depth01, mix01, bypassTarget);

    // Block herunterskalieren (in-place)
    oversampling->processSamplesDown (smallBlock);

    // Zurück in den Host-Kanal kopieren
    buffer.copyFrom (channelIndex, 0, hostBuffer, 0, 0, numSamples);
}

float BBDProcessor::processOversampledSample (float x, float rateHz, float depth01, float mix01, float bypassTarget)
{
    // ---- Parameter smoothing at the oversampled rate -----------------------
    const float clampedRate = juce::jlimit (0.1f, 3.6f, rateHz);
    const float clampedMix  = juce::jlimit (0.0f, 1.0f, mix01);
    smoothedRate   += (clampedRate  - smoothedRate)   * paramSmoothCoeff;
    smoothedDepth  += (depth01      - smoothedDepth)  * paramSmoothCoeff;
    smoothedMix    += (clampedMix   - smoothedMix)    * paramSmoothCoeff;
    smoothedBypass += (bypassTarget - smoothedBypass) * bypassSmoothCoeff;

    // ---- Pre-emphasis (stateful IIR must run every oversampled sample) -----
    const float preEmph = preEmphasis.process (x);

    // ---- Organic MN3101 clock drift & subtle 9V supply sag -----------------
    const float whiteRand = pseudoRandom();
    clockDriftState += (whiteRand * 0.0015f - clockDriftState) * driftSmoothCoeff;
    const float absIn = std::abs (x);
    const float sagCoeff = (absIn > envSagState) ? sagAttackCoeff : sagReleaseCoeff;
    envSagState += (absIn - envSagState) * sagCoeff;
    const float analogClockVariance = clockDriftState - 0.0022f * juce::jmin (envSagState, 1.0f);

    // ---- LFO & clock modulation -------------------------------------------
    lfo.setRate (smoothedRate);
    const float lfoValue  = lfo.process();                          // -1..+1
    const float modAmount = smoothedDepth * clockModulationFrac;
    const float fClock    = bbdCentreClockHz * (1.0f + modAmount * lfoValue + analogClockVariance);
    clock.setFrequency (fClock);

    // ---- Clock the BBD (compress & expand only when a BBD clock edge occurs)
    const int ticks = clock.ticksForThisSample();
    if (ticks > 0)
    {
        const float s = Compander::compress (preEmph);

        for (int t = 0; t < ticks; ++t)
        {
            bbd.clockIn (s);
            bbd.updateHeld();

            // Per-clock charge-transfer loss: each clock slightly attenuates
            // the stored value. This is what gives the BBD its "dulling" over
            // longer delay times.
            const float held = bbd.held();
            bbd.clockIn (held * bbdStageLoss);   // replace with lossy value
            bbd.updateHeld();
        }

        // ---- Expand each BBD tap individually before summing ---------------
        // (Expanding a sum inside a power-law expander would create intermodulation
        // distortion / phantom tones; expanding each tap first keeps it 100% clean!)
        const float wetMain = Compander::expand (bbd.held());
        const float wetSec  = Compander::expand (bbd.secondaryHeld() * bbdStageLoss);

        // Combine main BBD delay with secondary comb tap + discrete S&H switching artifact
        cachedExpandedWet = 0.78f * wetMain + 0.22f * wetSec + 0.08f * bbd.switchingStep();
    }

    float wet = cachedExpandedWet;

    // ---- 1-pole RC capacitor smoothing of S&H step edges (~12.5 kHz) -------
    rcSmoothState += (wet - rcSmoothState) * rcSmoothCoeff;
    wet = rcSmoothState;

    // ---- De-emphasis & analog RC phase dispersion (0 dB allpass) -----------
    wet = deEmphasis.process (wet);
    wet = phaseDisperser.process (wet);

    // ---- Subtle asymmetric IC1b op-amp warmth (even-order k2) + DC block ---
    wet = wet + 0.032f * (wet * wet) / (1.0f + std::abs (wet));
    const float dcBlocked = wet - dcBlockX1 + 0.9993f * dcBlockY1;
    dcBlockX1 = wet;
    dcBlockY1 = dcBlocked;
    wet = dcBlocked;

    // ---- Subtle analogue texture: very low noise floor ---------------------
    const float noise = whiteRand * 0.00003f;
    noiseState += (noise - noiseState) * 0.05f;
    wet += noiseState;

    // ---- Dry/Wet Mix & Output (with click-free crossfade to dry when bypassed)
    const float mixed = x + smoothedMix * (wet - x);
    return mixed + smoothedBypass * (x - mixed);
}

//==============================================================================
// BBDChorus2Processor
//==============================================================================
BBDChorus2Processor::BBDChorus2Processor()
#ifndef JucePlugin_PreferredChannelConfigurations
    : AudioProcessor (BusesProperties()
                      .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                      .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", createParameterLayout())
#endif
{
    bypassParam = apvts.getRawParameterValue ("BYPASS");
    bbd[0].setRandomSeed (0x13579BDFu);
    bbd[1].setRandomSeed (0x2468ACE1u);
}

BBDChorus2Processor::~BBDChorus2Processor() = default;

juce::AudioProcessorValueTreeState::ParameterLayout BBDChorus2Processor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    // Default 1.85 Hz = exact 50% middle position of [0.1, 3.6] Hz
    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        "RATE", "Rate", juce::NormalisableRange<float> (0.1f, 3.6f, 0.01f), 1.85f));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        "DEPTH", "Depth", juce::NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.5f));

    // Default 0.5 = 50/50 Dry/Wet mix
    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        "MIX", "Wet/Dry", juce::NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.5f));

    params.push_back (std::make_unique<juce::AudioParameterBool> (
        "BYPASS", "Bypass", false));

    return { params.begin(), params.end() };
}

juce::AudioProcessorParameter* BBDChorus2Processor::getBypassParameter() const
{
    return apvts.getParameter ("BYPASS");
}

const juce::String BBDChorus2Processor::getName() const { return JucePlugin_Name; }

bool BBDChorus2Processor::acceptsMidi() const
{
   #if JucePlugin_WantsMidiInput
    return true;
   #else
    return false;
   #endif
}

bool BBDChorus2Processor::producesMidi() const
{
   #if JucePlugin_ProducesMidiOutput
    return true;
   #else
    return false;
   #endif
}

bool BBDChorus2Processor::isMidiEffect() const
{
   #if JucePlugin_IsMidiEffect
    return true;
   #else
    return false;
   #endif
}

double BBDChorus2Processor::getTailLengthSeconds() const { return 0.0; }

int BBDChorus2Processor::getNumPrograms() { return 1; }
int BBDChorus2Processor::getCurrentProgram() { return 0; }
void BBDChorus2Processor::setCurrentProgram (int) {}
const juce::String BBDChorus2Processor::getProgramName (int) { return {}; }
void BBDChorus2Processor::changeProgramName (int, const juce::String&) {}

void BBDChorus2Processor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    for (auto& processor : bbd)
        processor.prepare (sampleRate, samplesPerBlock);
}

void BBDChorus2Processor::releaseResources()
{
    for (auto& processor : bbd)
        processor.reset();
}

#ifndef JucePlugin_PreferredChannelConfigurations
bool BBDChorus2Processor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto outSet = layouts.getMainOutputChannelSet();
    const auto inSet  = layouts.getMainInputChannelSet();

    if (outSet != juce::AudioChannelSet::mono() && outSet != juce::AudioChannelSet::stereo())
        return false;

   #if ! JucePlugin_IsSynth
    if (inSet != juce::AudioChannelSet::mono() && inSet != juce::AudioChannelSet::stereo())
        return false;

    if (inSet.size() > outSet.size())
        return false;
   #endif

    return true;
}
#endif

void BBDChorus2Processor::processBlock (juce::AudioBuffer<float>& buffer,
                                        juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);
    juce::ScopedNoDenormals noDenormals;

    const int inputChannels  = getTotalNumInputChannels();
    const int outputChannels = getTotalNumOutputChannels();
    const int numSamples     = buffer.getNumSamples();

    auto* rateParam  = apvts.getRawParameterValue ("RATE");
    auto* depthParam = apvts.getRawParameterValue ("DEPTH");
    auto* mixParam   = apvts.getRawParameterValue ("MIX");

    const float rate     = rateParam   != nullptr ? rateParam->load()   : 1.85f;
    const float depth    = depthParam  != nullptr ? depthParam->load()  : 0.5f;
    const float mix      = mixParam    != nullptr ? mixParam->load()    : 0.5f;
    const bool  bypassed = bypassParam != nullptr && bypassParam->load() > 0.5f;

    if (inputChannels > 0)
    {
        // Falls Mono-Eingang auf Stereo-Ausgang geroutet ist, Eingang auf Kanal 1 duplizieren
        if (inputChannels == 1 && outputChannels >= 2)
            buffer.copyFrom (1, 0, buffer, 0, 0, numSamples);

        const int activeChannels = juce::jmin (outputChannels, maxNumChannels);
        for (int ch = 0; ch < activeChannels; ++ch)
            bbd[static_cast<size_t> (ch)].processChannel (buffer, ch, rate, depth, mix, bypassed);

        for (int ch = activeChannels; ch < outputChannels; ++ch)
            buffer.clear (ch, 0, numSamples);
    }
    else
    {
        buffer.clear();
    }
}

bool BBDChorus2Processor::hasEditor() const { return true; }

juce::AudioProcessorEditor* BBDChorus2Processor::createEditor()
{
    return new BBDChorus2Editor (*this);
}

void BBDChorus2Processor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void BBDChorus2Processor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml && xml->hasTagName (apvts.state.getType()))
        apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BBDChorus2Processor();
}