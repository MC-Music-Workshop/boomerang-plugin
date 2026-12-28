#include "PluginProcessor.h"
#include "PluginEditor.h"

// True while this thread writes the engine's state back to a parameter, so
// parameterChanged() skips that write instead of treating it as a press.
// Thread-local: a press arriving from another thread (MIDI, host automation)
// during the write-back still counts.
static thread_local bool updatingFromInternalState = false;

//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout BoomerangAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Button parameters - use bool parameters that can be MIDI mapped
    // Note: For momentary buttons, we'll handle press/release in parameter change callback
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::thruMute, 1),
        "Thru/Mute",
        false));  // toggle button

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::record, 1),
        "Record",
        false));  // momentary button

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::play, 1),
        "Play/Stop",
        false));  // momentary button

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::once, 1),
        "Once",
        false));  // momentary button

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::stack, 1),
        "Stack/Speed",
        false));  // momentary button (tracks press/release)

    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::reverse, 1),
        "Reverse",
        false));  // toggle button

    // Loop cycle indicator - pulses briefly when loop wraps (for external REC blink)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::loopCycle, 1),
        "Loop Cycle",
        false));  // read-only pulse indicator

    // Slow mode indicator - on when speed is half (for external SLOW LED)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::slowMode, 1),
        "Slow Mode",
        false));  // read-only state indicator

    // Once state indicator - on when Once mode is active (for external ONCE LED)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::onceState, 1),
        "Once State",
        false));  // read-only state indicator

    // Play state indicator - on when playing (for external PLAY/STOP widget)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::playState, 1),
        "Play State",
        false));  // read-only state indicator

    // Continuous parameters
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID(ParameterIDs::volume, 1),
        "Volume",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f),
        1.0f));

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID(ParameterIDs::feedback, 1),
        "Feedback",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f),
        0.5f));

    // Input routing - which input channels feed the looper (issue #69)
    // Version hint 2: AU orders parameters by hint, so new parameters need a
    // higher hint than existing ones to keep Logic/GarageBand automation intact
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID(ParameterIDs::inputSource, 2),
        "Input Source",
        InputSource::names,
        InputSource::stereo));

    // STACK mode - Latch turns each STACK press into an on/off toggle, so a
    // momentary footswitch can start and end a stack hands-free (issue #71)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::stackLatch, 2),
        "Stack Latch",
        false));  // false = Momentary (default)

    // Stack state indicator - on while stacking (for external STACK LED, issue #71)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::stackState, 2),
        "Stack State",
        false));  // read-only state indicator

    // ONCE OFF - cancels Once mode so the loop keeps cycling (issue #62)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::onceOff, 2),
        "Once Off",
        false));  // momentary button

    // SLOW - toggles full/half speed in any state, apart from STACK (issue #78)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::slow, 2),
        "Slow",
        false));  // momentary button

    // Record state indicator - on while recording (for external REC LED).
    // Version hint 3: added after the hint-2 parameters (see Input Source)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(ParameterIDs::recordState, 3),
        "Record State",
        false));  // read-only state indicator

    return layout;
}

//==============================================================================
BoomerangAudioProcessor::BoomerangAudioProcessor()
#ifndef JucePlugin_PreferredChannelConfigurations
     : AudioProcessor (BusesProperties()
                     #if ! JucePlugin_IsMidiEffect
                      #if ! JucePlugin_IsSynth
                       .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                      #endif
                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                     #endif
                       ),
       apvts(*this, nullptr, "Parameters", createParameterLayout())
#endif
{
    // Initialize looper engine
    looperEngine = std::make_unique<LooperEngine>();
    
    // Set up callback for looper engine to notify host of internal state changes
    looperEngine->setParameterNotifyCallback([this](const juce::String& paramID, float value)
    {
        // Capture parameter ID and value to pass to message thread
        // Don't capture raw parameter pointer - look it up in the async call
        juce::MessageManager::callAsync([this, paramID, value]()
        {
            if (auto* param = apvts.getParameter(paramID))
            {
                // Normalize value to 0-1 range
                float normalizedValue = param->convertTo0to1(value);
                
                // Set flag to prevent parameterChanged from being called
                updatingFromInternalState = true;
                
                // Use gesture for proper host notification
                param->beginChangeGesture();
                param->setValueNotifyingHost(normalizedValue);
                param->endChangeGesture();
                
                // Clear flag
                updatingFromInternalState = false;
            }
        });
    });
    
    // Add parameter listeners for MIDI/automation support
    apvts.addParameterListener(ParameterIDs::thruMute, this);
    apvts.addParameterListener(ParameterIDs::record, this);
    apvts.addParameterListener(ParameterIDs::play, this);
    apvts.addParameterListener(ParameterIDs::once, this);
    apvts.addParameterListener(ParameterIDs::onceOff, this);
    apvts.addParameterListener(ParameterIDs::slow, this);
    apvts.addParameterListener(ParameterIDs::stack, this);
    apvts.addParameterListener(ParameterIDs::reverse, this);
}

BoomerangAudioProcessor::~BoomerangAudioProcessor()
{
    // Remove parameter listeners
    apvts.removeParameterListener(ParameterIDs::thruMute, this);
    apvts.removeParameterListener(ParameterIDs::record, this);
    apvts.removeParameterListener(ParameterIDs::play, this);
    apvts.removeParameterListener(ParameterIDs::once, this);
    apvts.removeParameterListener(ParameterIDs::onceOff, this);
    apvts.removeParameterListener(ParameterIDs::slow, this);
    apvts.removeParameterListener(ParameterIDs::stack, this);
    apvts.removeParameterListener(ParameterIDs::reverse, this);
}

//==============================================================================
// Parameter change listener - handles MIDI CC and DAW automation
void BoomerangAudioProcessor::parameterChanged(const juce::String& parameterID, float newValue)
{
    // Ignore parameter changes that originated from internal state changes
    if (updatingFromInternalState)
        return;
    
    // Safety check - ensure looperEngine exists
    if (looperEngine == nullptr)
        return;
    
    const bool buttonPressed = (newValue >= 0.5f);  // Treat bool params as pressed when >= 0.5
    
    // Pure toggle buttons - call engine on EVERY change (both on and off)
    // These buttons toggle their internal state each time they're pressed
    if (parameterID == ParameterIDs::thruMute)
    {
        looperEngine->onThruMuteButtonPressed();
    }
    else if (parameterID == ParameterIDs::reverse)
    {
        looperEngine->onReverseButtonPressed();
    }
    // Action buttons are momentary: act on the press edge only. Acting on both
    // edges double-fires: e.g. PLAY/STOP during record would stop recording on
    // press, then start playback on release (issue #66). The engine never echoes
    // to these inputs (state goes to the *State outputs), so every press is a
    // real 0 -> 1 change.
    else if (parameterID == ParameterIDs::record)
    {
        if (buttonPressed)
            looperEngine->onRecordButtonPressed();
    }
    else if (parameterID == ParameterIDs::play)
    {
        if (buttonPressed)
            looperEngine->onPlayButtonPressed();
    }
    else if (parameterID == ParameterIDs::once)
    {
        if (buttonPressed)
            looperEngine->onOnceButtonPressed();
    }
    else if (parameterID == ParameterIDs::onceOff)
    {
        if (buttonPressed)
            looperEngine->onOnceOffButtonPressed();
    }
    else if (parameterID == ParameterIDs::slow)
    {
        if (buttonPressed)
            looperEngine->onSlowButtonPressed();
    }
    // Stack button - needs both press and release events
    else if (parameterID == ParameterIDs::stack)
    {
        bool prevValue = prevStackValue.load();
        prevStackValue.store(buttonPressed);
        
        // Detect edges: 0→1 = press, 1→0 = release
        if (buttonPressed && !prevValue)
            looperEngine->onStackButtonPressed();
        else if (!buttonPressed && prevValue)
            looperEngine->onStackButtonReleased();
    }
}

//==============================================================================
const juce::String BoomerangAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool BoomerangAudioProcessor::acceptsMidi() const
{
   #if JucePlugin_WantsMidiInput
    return true;
   #else
    return false;
   #endif
}

bool BoomerangAudioProcessor::producesMidi() const
{
   #if JucePlugin_ProducesMidiOutput
    return true;
   #else
    return false;
   #endif
}

bool BoomerangAudioProcessor::isMidiEffect() const
{
   #if JucePlugin_IsMidiEffect
    return true;
   #else
    return false;
   #endif
}

double BoomerangAudioProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

int BoomerangAudioProcessor::getNumPrograms()
{
    return 1;
}

int BoomerangAudioProcessor::getCurrentProgram()
{
    return 0;
}

void BoomerangAudioProcessor::setCurrentProgram (int index)
{
    juce::ignoreUnused(index);
}

const juce::String BoomerangAudioProcessor::getProgramName (int index)
{
    juce::ignoreUnused(index);
    return {};
}

void BoomerangAudioProcessor::changeProgramName (int index, const juce::String& newName)
{
    juce::ignoreUnused(index, newName);
}

//==============================================================================
void BoomerangAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    juce::ignoreUnused(samplesPerBlock);

    // Use whichever is larger so we can still play back in stereo even if the host only
    // provides a mono input (common with a single mic).
    const int maxChannels = std::max(getTotalNumInputChannels(), getTotalNumOutputChannels());
    looperEngine->prepare(sampleRate, maxChannels);
}

void BoomerangAudioProcessor::releaseResources()
{
    looperEngine->reset();
}

#ifndef JucePlugin_PreferredChannelConfigurations
bool BoomerangAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
  #if JucePlugin_IsMidiEffect
    juce::ignoreUnused (layouts);
    return true;
  #else
    const auto& outSet = layouts.getMainOutputChannelSet();
    const auto& inSet  = layouts.getMainInputChannelSet();

    // Allow mono or stereo output only
    if (outSet != juce::AudioChannelSet::mono() && outSet != juce::AudioChannelSet::stereo())
        return false;

    #if ! JucePlugin_IsSynth
    // Permit mono-in→stereo-out or matching mono/mono, stereo/stereo.
    const bool inputIsMonoOrStereo = (inSet == juce::AudioChannelSet::mono() || inSet == juce::AudioChannelSet::stereo());
    if (! inputIsMonoOrStereo)
        return false;

    // NOTE: We don't currently support stereo-in → mono-out because the engine assumes
    // output channels >= input channels. If we add downmixing, we can relax this.
    const bool matches = (inSet == outSet) || (inSet == juce::AudioChannelSet::mono() && outSet == juce::AudioChannelSet::stereo());
    if (! matches)
        return false;
    #endif

    return true;
  #endif
}
#endif

void BoomerangAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    juce::ignoreUnused(midiMessages);

    auto totalNumInputChannels  = getTotalNumInputChannels();
    auto totalNumOutputChannels = getTotalNumOutputChannels();

    // Clear any unused output channels
    for (auto i = totalNumInputChannels; i < totalNumOutputChannels; ++i)
        buffer.clear (i, 0, buffer.getNumSamples());

    // Safety check
    if (looperEngine == nullptr)
    {
        buffer.clear();
        return;
    }

    // Update continuous parameters from APVTS (thread-safe)
    if (auto* volumeParam = apvts.getRawParameterValue(ParameterIDs::volume))
    {
        float volumeValue = volumeParam->load();
        if (!std::isnan(volumeValue) && !std::isinf(volumeValue))
            looperEngine->setVolume(volumeValue);
    }
    
    if (auto* feedbackParam = apvts.getRawParameterValue(ParameterIDs::feedback))
    {
        float feedbackValue = feedbackParam->load();
        if (!std::isnan(feedbackValue) && !std::isinf(feedbackValue))
            looperEngine->setFeedback(feedbackValue);
    }

    // LATCH isn't on the original hardware, so it's ignored when Extended Features is off
    if (auto* latchParam = apvts.getRawParameterValue(ParameterIDs::stackLatch))
        looperEngine->setStackLatch(latchParam->load() >= 0.5f && looperEngine->getExtendedFeatures());

    // Route the stereo input pair before the engine, so the dry signal and the
    // recorded loop both follow the selected source (issue #69)
    if (totalNumInputChannels >= 2)
    {
        if (auto* sourceParam = apvts.getRawParameterValue(ParameterIDs::inputSource))
            applyInputSource(buffer, static_cast<int>(sourceParam->load()));
    }

    // Process audio through looper engine
    looperEngine->processBlock(buffer);

    // Upmix mono input to stereo output so users with a single mic still hear both channels
    if (totalNumInputChannels == 1 && totalNumOutputChannels >= 2)
        buffer.copyFrom(1, 0, buffer, 0, 0, buffer.getNumSamples());
    
    // Process audio thread requests (issue #51 - ensures Once mode updates even when UI closed)
    // This handles shouldDisableOnce flag set by audio thread when loop wraps in Once mode
    looperEngine->processAudioThreadRequests();
    
    // Pulse loopCycle parameter when loop wraps (issue #51)
    // This runs in processBlock so it works even when UI is closed
    // Use peek (load) to check without clearing - the UI may also want to flash
    if (looperEngine->checkAndClearLoopWrapped())
    {
        // Start the pulse
        if (!loopCyclePulseActive.load())
        {
            loopCyclePulseActive.store(true);
            loopCyclePulseCounter.store(loopCyclePulseDurationFrames);
            
            // Set parameter to 1.0 (on) using async call to avoid audio thread blocking
            juce::MessageManager::callAsync([this]()
            {
                if (auto* param = apvts.getParameter(ParameterIDs::loopCycle))
                {
                    param->beginChangeGesture();
                    param->setValueNotifyingHost(1.0f);
                    param->endChangeGesture();
                }
            });
        }
    }
    else if (loopCyclePulseActive.load())
    {
        // Decrement pulse counter
        int count = loopCyclePulseCounter.load();
        if (count > 0)
        {
            loopCyclePulseCounter.store(count - 1);
        }
        else
        {
            // Pulse complete - reset to 0
            loopCyclePulseActive.store(false);
            
            juce::MessageManager::callAsync([this]()
            {
                if (auto* param = apvts.getParameter(ParameterIDs::loopCycle))
                {
                    param->beginChangeGesture();
                    param->setValueNotifyingHost(0.0f);
                    param->endChangeGesture();
                }
            });
        }
    }
}

// 2x2 input matrix: Stereo passes L/R through, Left/Right copy one side to both,
// Mono averages both sides onto both (0.5 gain keeps two hot sources from clipping)
void BoomerangAudioProcessor::applyInputSource(juce::AudioBuffer<float>& buffer, int source)
{
    const int num_samples = buffer.getNumSamples();

    switch (source)
    {
        case InputSource::left:
            buffer.copyFrom(1, 0, buffer, 0, 0, num_samples);
            break;
        case InputSource::right:
            buffer.copyFrom(0, 0, buffer, 1, 0, num_samples);
            break;
        case InputSource::mono:
            buffer.addFrom(0, 0, buffer, 1, 0, num_samples);
            buffer.applyGain(0, 0, num_samples, 0.5f);
            buffer.copyFrom(1, 0, buffer, 0, 0, num_samples);
            break;
        default:  // stereo - leave as is
            break;
    }
}

//==============================================================================
bool BoomerangAudioProcessor::hasEditor() const
{
    return true;
}

juce::AudioProcessorEditor* BoomerangAudioProcessor::createEditor()
{
    return new BoomerangAudioProcessorEditor (*this);
}

//==============================================================================
void BoomerangAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    // Save APVTS state - this automatically handles all parameters
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void BoomerangAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    // Restore APVTS state - this automatically handles all parameters
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));

    if (xmlState.get() != nullptr)
        if (xmlState->hasTagName(apvts.state.getType()))
            apvts.replaceState(juce::ValueTree::fromXml(*xmlState));

    // Sessions saved before this setting existed have no property: default on
    looperEngine->setExtendedFeatures(apvts.state.getProperty(StateIDs::extendedFeatures, true));

    // Reset read-only indicator parameters AND engine state to defaults
    // These are state indicators, not persistent settings
    if (auto* slowParam = apvts.getParameter(ParameterIDs::slowMode))
        slowParam->setValueNotifyingHost(0.0f);  // Normal speed
    if (auto* onceParam = apvts.getParameter(ParameterIDs::onceState))
        onceParam->setValueNotifyingHost(0.0f);  // Once off
    if (auto* cycleParam = apvts.getParameter(ParameterIDs::loopCycle))
        cycleParam->setValueNotifyingHost(0.0f);  // No pulse
    if (auto* recordParam = apvts.getParameter(ParameterIDs::recordState))
        recordParam->setValueNotifyingHost(0.0f);  // Not recording
    
    // Reset engine to default state (Normal speed, Once off, etc.)
    looperEngine->resetTransientState();
}

void BoomerangAudioProcessor::setExtendedFeatures(bool enabled)
{
    // Stored on the APVTS state so it's saved with the session, without being a host parameter
    apvts.state.setProperty(StateIDs::extendedFeatures, enabled, nullptr);
    looperEngine->setExtendedFeatures(enabled);
}

//==============================================================================
// This creates new instances of the plugin..
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BoomerangAudioProcessor();
}
