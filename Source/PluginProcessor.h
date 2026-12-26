/*
  ==============================================================================

    BBD Chorus 2 | PluginProcessor.h

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include <array>

//==============================================================================
// BBD Chorus 2 BBD DSP engine – hardware-oriented MN3007 model.
//
// Signal path (matches the BBD Chorus 2 hardware):
//
//   IN -> input HPF -> pre-emphasis -> compand -> anti-aliasing LPF
//      -> BBD (512-stage clocked MN3007 + MOSFET saturation + S&H)
//      -> reconstruction LPF -> expand -> de-emphasis -> output HPF -> OUT (100% wet)
//
// The BBD is modelled as a real clocked analog memory:
//   - 1024 MOSFET stages (MN3007) in 2-phase push-pull -> 512 simultaneous buckets
//   - delay time = 512 / f_clock
//   - sub-sample clock-edge interpolation & band-limited sample-and-hold output
//
// The whole BBD path runs at an internally oversampled rate (~176-192 kHz)
// so the BBD clock can be represented accurately.
//==============================================================================
class BBDProcessor
{
public:
    BBDProcessor();
    ~BBDProcessor();

    // Called once from prepareToPlay.
    void prepare (double hostSampleRate, int maximumBlockSize);

    // Called when the plugin is reset (e.g. on releaseResources).
    void reset();

    void setRandomSeed (uint32_t seed) noexcept { initialSeed = seed; randomState = seed; }

    // Kanalweise Verarbeitung (für echtes Dual-BBD-Stereo)
    void processChannel (juce::AudioBuffer<float>& buffer, int channelIndex,
                         float rateHz, float depth01, float mix01, bool bypassed = false);

private:
    //==========================================================================
    // MN3007 BBD line: 1024 stages, push-pull with discrete Sample-and-Hold
    // stepping, inter-bucket charge bleed, and multi-tap comb-filtering.
    //==========================================================================
    class BBDLine
    {
    public:
        static constexpr int NUM_STAGES = 1024;

        void reset() noexcept
        {
            stages.fill (0.0f);
            heldMain      = 0.0f;
            heldSecondary = 0.0f;
            heldSwitching = 0.0f;
            prevInput     = 0.0f;
            prevOut       = 0.0f;
            writeIndex    = 0;
        }

        // Clocks one sample into the BBD.
        void clockIn (float input) noexcept
        {
            // Subtle capacitive charge-sharing with the preceding bucket
            const float bucketVal = 0.92f * input + 0.08f * prevInput;
            prevInput = bucketVal;

            stages[static_cast<size_t> (writeIndex)] = bucketVal;
            writeIndex = (writeIndex + 1) & (NUM_STAGES - 1);
        }

        // Reads the current output (sample-and-hold between clocks).
        float output() const noexcept
        {
            const int readIndex = (writeIndex + 1) & (NUM_STAGES - 1);
            return stages[static_cast<size_t> (readIndex)];
        }

        // Called once per BBD clock to update the S&H values and switching transient.
        void updateHeld() noexcept
        {
            const int mainIdx = (writeIndex + 1)   & (NUM_STAGES - 1); // full BBD delay
            const int secIdx  = (writeIndex + 385) & (NUM_STAGES - 1); // secondary comb tap

            const float rawMain = stages[static_cast<size_t> (mainIdx)];
            const float rawSec  = stages[static_cast<size_t> (secIdx)];

            // MOSFET S&H switching step artifact (captures the discrete bucket-transfer
            // step delta that overlays the modulated BBD signal)
            heldSwitching = rawMain - prevOut;
            prevOut       = rawMain;

            heldMain      = rawMain;
            heldSecondary = rawSec;
        }

        float held() const noexcept          { return heldMain; }
        float secondaryHeld() const noexcept { return heldSecondary; }
        float switchingStep() const noexcept { return heldSwitching; }

    private:
        std::array<float, NUM_STAGES> stages {};
        float heldMain      = 0.0f;
        float heldSecondary = 0.0f;
        float heldSwitching = 0.0f;
        float prevInput     = 0.0f;
        float prevOut       = 0.0f;
        int   writeIndex    = 0;
    };

    //==========================================================================
    // MN3101-style clock generator.
    //
    // Produces a variable-frequency square wave. We only need a "tick" per
    // clock cycle; the BBD does the rest. The frequency is modulated by the
    // triangle LFO around a fixed centre frequency.
    //==========================================================================
    class ClockGenerator
    {
    public:
        void prepare (double sr) noexcept
        {
            sampleRate = sr > 1.0 ? sr : 44100.0;
            invSampleRate = 1.0 / sampleRate;
            phase = 0.0;
            currentFreq = 100000.0f;   // ~100 kHz centre (BBD Chorus 2 typical)
        }

        void reset() noexcept
        {
            phase = 0.0;
            currentFreq = 100000.0f;
        }

        void setFrequency (float hz) noexcept
        {
            currentFreq = juce::jlimit (20000.0f, 250000.0f, hz);
        }

        // Returns the number of clock ticks that occur during this sample.
        int ticksForThisSample() noexcept
        {
            phase += static_cast<double> (currentFreq) * invSampleRate;
            int ticks = 0;
            while (phase >= 1.0)
            {
                phase -= 1.0;
                ++ticks;
            }
            return ticks;
        }

    private:
        double sampleRate = 44100.0;
        double invSampleRate = 1.0 / 44100.0;
        double phase = 0.0;
        float  currentFreq = 100000.0f;
    };

    //==========================================================================
    // Triangle LFO, output in [-1, +1].
    // Pure constant-slope triangle avoids continuous sine-like pitch sliding ("Eiern").
    //==========================================================================
    class TriangleLFO
    {
    public:
        void prepare (double sr) noexcept
        {
            sampleRate = sr > 1.0 ? sr : 44100.0;
            invSampleRate = 1.0f / static_cast<float> (sampleRate);
            phase = 0.0f;
            rateHz = 1.2f;
        }

        void reset() noexcept { phase = 0.0f; }

        void setRate (float hz) noexcept
        {
            rateHz = juce::jlimit (0.1f, 3.6f, hz);
        }

        float process() noexcept
        {
            phase += rateHz * invSampleRate;
            if (phase >= 1.0f)
                phase -= 1.0f;

            // Linear integrator triangle: 0..0.5 -> -1..+1, 0.5..1 -> +1..-1
            const float tri = (phase < 0.5f) ? (4.0f * phase - 1.0f)
                                             : (3.0f - 4.0f * phase);

            // CE-2 Schmitt-trigger integrator + D1/Q5 exponential VCO shaping:
            // Moderately concave flanks (0.78 linear + 0.22 cubic) for a lively
            // turnaround without being overly abrupt at the peak.
            return tri * (0.78f + 0.22f * tri * tri);
        }

    private:
        double sampleRate = 44100.0;
        float  invSampleRate = 1.0f / 44100.0f;
        float  phase = 0.0f;
        float  rateHz = 1.2f;
    };

    //==========================================================================
    // Biquad filter for pre-/de-emphasis, anti-aliasing/reconstruction LPF, and HPF.
    //==========================================================================
    class BiquadFilter
    {
    public:
        void setHighShelf (double sr, float freqHz, float gainDb, float slope = 1.0f) noexcept
        {
            const double A = std::pow (10.0, gainDb / 40.0);
            const double w0 = 2.0 * juce::MathConstants<double>::pi * freqHz / sr;
            const double cosw0 = std::cos (w0);
            const double sinw0 = std::sin (w0);
            const double alpha = sinw0 / 2.0 * std::sqrt ((A + 1.0 / A) * (1.0 / slope - 1.0) + 2.0);
            const double twoSqrtAalpha = 2.0 * std::sqrt (A) * alpha;

            const double b0 =  A * ((A + 1.0) + (A - 1.0) * cosw0 + twoSqrtAalpha);
            const double b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0);
            const double b2 =  A * ((A + 1.0) + (A - 1.0) * cosw0 - twoSqrtAalpha);
            const double a0 =       (A + 1.0) - (A - 1.0) * cosw0 + twoSqrtAalpha;
            const double a1 =  2.0 * ((A - 1.0) - (A + 1.0) * cosw0);
            const double a2 =       (A + 1.0) - (A - 1.0) * cosw0 - twoSqrtAalpha;

            setNormalizedCoeffs (b0, b1, b2, a0, a1, a2);
        }

        void setLowPass (double sr, float freqHz, float q = 0.70710678f) noexcept
        {
            const double w0 = 2.0 * juce::MathConstants<double>::pi * freqHz / sr;
            const double cosw0 = std::cos (w0);
            const double sinw0 = std::sin (w0);
            const double alpha = sinw0 / (2.0 * static_cast<double> (q));

            const double b0 = (1.0 - cosw0) * 0.5;
            const double b1 =  1.0 - cosw0;
            const double b2 = (1.0 - cosw0) * 0.5;
            const double a0 =  1.0 + alpha;
            const double a1 = -2.0 * cosw0;
            const double a2 =  1.0 - alpha;

            setNormalizedCoeffs (b0, b1, b2, a0, a1, a2);
        }

        void setHighPass (double sr, float freqHz, float q = 0.70710678f) noexcept
        {
            const double w0 = 2.0 * juce::MathConstants<double>::pi * freqHz / sr;
            const double cosw0 = std::cos (w0);
            const double sinw0 = std::sin (w0);
            const double alpha = sinw0 / (2.0 * static_cast<double> (q));

            const double b0 =  (1.0 + cosw0) * 0.5;
            const double b1 = -(1.0 + cosw0);
            const double b2 =  (1.0 + cosw0) * 0.5;
            const double a0 =   1.0 + alpha;
            const double a1 =  -2.0 * cosw0;
            const double a2 =   1.0 - alpha;

            setNormalizedCoeffs (b0, b1, b2, a0, a1, a2);
        }

        void reset() noexcept { x1 = x2 = y1 = y2 = 0.0f; }

        float process (float x) noexcept
        {
            const float y = c.b0 * x + c.b1 * x1 + c.b2 * x2
                                    - c.a1 * y1 - c.a2 * y2;
            x2 = x1; x1 = x;
            y2 = y1; y1 = y;
            return y;
        }

    private:
        void setNormalizedCoeffs (double b0, double b1, double b2,
                                  double a0, double a1, double a2) noexcept
        {
            c.b0 = static_cast<float> (b0 / a0);
            c.b1 = static_cast<float> (b1 / a0);
            c.b2 = static_cast<float> (b2 / a0);
            c.a1 = static_cast<float> (a1 / a0);
            c.a2 = static_cast<float> (a2 / a0);
        }

        struct Coeffs { float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f; } c;
        float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
    };

    //==========================================================================
    // Soft compander: gentle compression before BBD, matching expansion after.
    // Scaled with 14 dB headroom so the +14 dB pre-emphasis never clips.
    //==========================================================================
    class Compander
    {
    public:
        static float compress (float x) noexcept
        {
            const float ax = std::abs (x) * 0.2f;
            const float shaped = std::pow (ax, 0.85f);
            return std::copysign (shaped, x);
        }

        static float expand (float x) noexcept
        {
            const float ax = std::abs (x);
            const float shaped = std::pow (ax, 1.0f / 0.85f) * 5.0f;
            return std::copysign (shaped, x);
        }
    };

    //==========================================================================
    // 1st-order allpass filter for analog RC phase dispersion (0 dB flat magnitude).
    //==========================================================================
    class FirstOrderAllpass
    {
    public:
        void prepare (double sr, float breakFreqHz) noexcept
        {
            const double t = std::tan (juce::MathConstants<double>::pi * breakFreqHz / sr);
            coeff = static_cast<float> ((t - 1.0) / (t + 1.0));
            reset();
        }

        void reset() noexcept { x1 = y1 = 0.0f; }

        float process (float x) noexcept
        {
            const float y = coeff * x + x1 - coeff * y1;
            x1 = x;
            y1 = y;
            return y;
        }

    private:
        float coeff = 0.0f;
        float x1 = 0.0f, y1 = 0.0f;
    };

    //==========================================================================
    // Internal processing at the oversampled rate.
    //==========================================================================
    float processOversampledSample (float x, float rateHz, float depth01, float mix01, float bypassTarget);

    //==========================================================================
    // State.
    //==========================================================================
    double hostSampleRate = 44100.0;
    double oversampledRate = 176400.0;
    int    oversamplingFactorLog2 = 2;   // 2 = 4x, 1 = 2x

    std::unique_ptr<juce::dsp::Oversampling<float>> oversampling;
    juce::AudioBuffer<float> oversampledBuffer;
    juce::AudioBuffer<float> hostBuffer;

    BBDLine           bbd;
    ClockGenerator    clock;
    TriangleLFO       lfo;

    BiquadFilter      preEmphasis;    // +14 dB high shelf @ ~2.3 kHz
    BiquadFilter      deEmphasis;     // -14 dB high shelf @ ~2.3 kHz
    FirstOrderAllpass phaseDisperser; // 0 dB allpass @ ~2.4 kHz for analog transient smoothness

    float smoothedRate   = 1.85f;
    float smoothedDepth  = 0.5f;
    float smoothedMix    = 0.5f;
    float smoothedBypass = 0.0f;

    // Precomputed per-sample smoothing coefficients (initialized in prepare)
    float paramSmoothCoeff  = 0.0003f;
    float bypassSmoothCoeff = 0.0007f;
    float driftSmoothCoeff  = 0.00005f;
    float sagAttackCoeff    = 0.0006f;
    float sagReleaseCoeff   = 0.00006f;
    float cachedExpandedWet = 0.0f;

    // Analog smoothness state (1-pole RC S&H edge rounding, clock drift/sag, op-amp DC blocker)
    float rcSmoothCoeff   = 0.35f;
    float rcSmoothState   = 0.0f;
    float clockDriftState = 0.0f;
    float envSagState     = 0.0f;
    float dcBlockX1       = 0.0f;
    float dcBlockY1       = 0.0f;

    // Internal fixed calibration.
    static constexpr float bbdCentreClockHz    = 64000.0f;
    static constexpr float clockModulationFrac = 0.065f;  // balanced modulation depth
    static constexpr float bbdStageLoss        = 0.985f;  // per-clock charge loss

    // Subtle analogue BBD noise floor (injected inside BBD prior to LPF & de-emphasis).
    float noiseState = 0.0f;
    uint32_t initialSeed = 0x13579BDFu;
    uint32_t randomState = 0x13579BDFu;
    float pseudoRandom() noexcept
    {
        randomState ^= randomState << 13;
        randomState ^= randomState >> 17;
        randomState ^= randomState << 5;
        return static_cast<float> (randomState) * (1.0f / 4294967295.0f) * 2.0f - 1.0f;
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BBDProcessor)
};

//==============================================================================
class BBDChorus2Processor : public juce::AudioProcessor
{
public:
    BBDChorus2Processor();
    ~BBDChorus2Processor() override;

    juce::AudioProcessorValueTreeState apvts;
    juce::AudioProcessorParameter* getBypassParameter() const override;    
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

   #ifndef JucePlugin_PreferredChannelConfigurations
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
   #endif

    using juce::AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    const juce::String getName() const override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

private:
    static constexpr int maxNumChannels = 2;
    std::array<BBDProcessor, maxNumChannels> bbd;
    double currentSampleRate = 44100.0;

    std::atomic<float>* bypassParam = nullptr;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BBDChorus2Processor)
};