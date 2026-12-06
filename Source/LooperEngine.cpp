#include "LooperEngine.h"
#include "PluginProcessor.h"  // For ParameterIDs

//==============================================================================
LooperEngine::LooperEngine()
{
}

LooperEngine::~LooperEngine()
{
}

//==============================================================================
void LooperEngine::prepare(double newSampleRate, int newSamplesPerBlock, int newNumChannels)
{
    sampleRate = newSampleRate;
    samplesPerBlock = newSamplesPerBlock;
    numChannels = newNumChannels;
    maxLoopSamples = static_cast<int>(sampleRate * maxLoopLengthSeconds);

    // Initialize all loop slots
    for (auto& slot : loopSlots)
    {
        slot.buffer.setSize(numChannels, maxLoopSamples);
        slot.buffer.clear();
        slot.length.store(0);
        slot.hasContent.store(false);
        slot.isRecording.store(false);
        slot.isPlaying.store(false);
        slot.playPosition.store(0.0);
        slot.recordPosition.store(0.0);
    }

    reset();
}

void LooperEngine::reset()
{
    currentState = LooperState::Stopped;
    loopMode = LoopMode::Normal;
    currentDirection = DirectionMode::Forward;
    stackMode = StackMode::Off;
    onceMode = OnceMode::Off;
    thruMute = ThruMuteState::Off;
    speedMode = SpeedMode::Normal;
    activeLoopSlot = 0;

    for (auto& slot : loopSlots)
    {
        slot.buffer.clear();
        slot.length.store(0);
        slot.hasContent.store(false);
        slot.isRecording.store(false);
        slot.isPlaying.store(false);
        slot.playPosition.store(0.0);
        slot.recordPosition.store(0.0);
    }
}

//==============================================================================
void LooperEngine::processBlock(juce::AudioBuffer<float>& buffer)
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];

    // Thread-safe state access (issue #38)
    auto state = currentState.load();
    
    switch (state)
    {
        case LooperState::Stopped:
            // When thru mute is on, mute the input passthrough
            if (thruMute.load() == ThruMuteState::On)
                buffer.clear();
            // Otherwise pass-through audio when stopped
            break;

        case LooperState::Recording:
            processRecording(buffer, activeSlot);
            break;

        case LooperState::Playing:
            processPlayback(buffer, activeSlot);
            break;

        case LooperState::Overdubbing:
            processOverdubbing(buffer, activeSlot);
            break;

        case LooperState::ContinuousReverse:
            processContinuousReverse(buffer, activeSlot);
            break;

        case LooperState::BufferFilled:
            // No processing defined yet
            break;
    }
    // Note: Volume is applied to loop signal only in processPlayback/processOverdubbing (issue #44)
}

//==============================================================================
void LooperEngine::onThruMuteButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    // Toggle thru/mute state
    // In ThruMute mode, input is recorded but not passed through. Only the recorded sound is played back.
    toggleThruMute();
    
    stateTransitionInProgress.store(false);
}
//==============================================================================
void LooperEngine::onRecordButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    auto state = currentState.load();
    
    switch (state)
    {
        case LooperState::Stopped:
            // Start recording first loop
            startRecording();
            break;

        case LooperState::Recording:
            // Check if we've recorded anything yet
            if (activeSlot.recordPosition.load() > 0) 
            {
                // README, DIRECTION: with REVERSE on before the take began, the end of the
                // take enters continuous reverse. REVERSE pressed during the take only
                // arms reversed playback.
                const bool continuous = reverseAtRecordStart && loopMode.load() == LoopMode::Reverse;
                stopRecording();
                if (continuous)
                    startContinuousReverse();
                else
                    startPlayback();
            }
            break;

        case LooperState::Playing:
        case LooperState::ContinuousReverse:
            // Stop playing and start new recording
            stopPlayback();
            startRecording();
            break;

        case LooperState::Overdubbing:
            // Stop overdubbing, continue playing
            stopOverdubbing();
            break;

        case LooperState::BufferFilled:
            break;
    }
    
    stateTransitionInProgress.store(false);
}

void LooperEngine::onPlayButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    auto state = currentState.load();

    switch (state)
    {
        case LooperState::Stopped:
            if (activeSlot.hasContent.load())
            {
                startPlayback();
            }
            break;

        case LooperState::Recording:
            // Stop recording, go idle
            stopRecording();
            break;

        case LooperState::Playing:
        case LooperState::Overdubbing:
            // Stop playback
            stopPlayback();
            break;

        case LooperState::ContinuousReverse:
            // go idle
            stopPlayback();
            break;

        case LooperState::BufferFilled:
            break;
    }
    
    stateTransitionInProgress.store(false);
}

void LooperEngine::onOnceButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    auto state = currentState.load();
    auto once = onceMode.load();
    
    if (state == LooperState::Playing)
    {
        if (once == OnceMode::Off)
        {
            // The first time Once is pressed while playing, enable Once mode.
            // Playback continues until the end of the loop.
            // Another Once press will restart the loop.
            toggleOnceMode();
        }
        else
        {
            // Once when playing in once mode restarts at the beginning of the loop
            stopPlayback();
            startPlayback();
            // onceMode is unchanged here, so re-assert onceState so the ONCE
            // widget re-syncs after its toggle press (issue #66)
            setOnceMode(OnceMode::On);
        }
    }
    else if (state == LooperState::Stopped || state == LooperState::Recording)
    {
        if (state == LooperState::Recording)
        {
            stopRecording();
        }

        // If stopped or recording, play once. With no loop there is nothing to
        // play, so don't arm Once for the next loop either
        if (loopSlots[static_cast<size_t>(activeLoopSlot.load())].hasContent.load())
        {
            setOnceMode(OnceMode::On);
            startPlayback();
        }
    }
    
    stateTransitionInProgress.store(false);
}

// Cancels Once mode so the loop keeps cycling instead of stopping at its end (issue #62).
// Not on the original hardware: ONCE itself restarts the loop, so it can't turn Once off.
void LooperEngine::onOnceOffButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press

    if (extendedFeatures.load() && onceMode.load() == OnceMode::On)
        setOnceMode(OnceMode::Off);

    stateTransitionInProgress.store(false);
}

// Toggles full/half speed without going through STACK, so it also works while
// playing or stacking for an instant octave shift (issue #78).
// Not on the original hardware, where only STACK while stopped changes the speed.
void LooperEngine::onSlowButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press

    if (extendedFeatures.load())
        toggleSpeedMode();

    stateTransitionInProgress.store(false);
}

// Momentary behavior - engaged while pressed
void LooperEngine::onStackButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    auto state = currentState.load();

    if (state == LooperState::Playing)
    {
        startOverdubbing();
    }
    else if (state == LooperState::Overdubbing && stackLatch.load())
    {
        // Latch mode: a second press ends the stack (issue #71)
        stopOverdubbing();
    }
    else if (state == LooperState::Stopped)
    {
        toggleSpeedMode();
    }

    stateTransitionInProgress.store(false);
}

void LooperEngine::onStackButtonReleased()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press

    auto state = currentState.load();

    // Latch mode ignores the release; the next press ends the stack (issue #71)
    if (state == LooperState::Overdubbing && !stackLatch.load())
    {
        stopOverdubbing();
    }
    
    stateTransitionInProgress.store(false);
}

void LooperEngine::onReverseButtonPressed()
{
    // Thread safety: Only allow one button press at a time
    bool expected = false;
    if (!stateTransitionInProgress.compare_exchange_strong(expected, true))
        return;  // Another thread is already processing a button press
    
    toggleDirection();

    // Turning REVERSE off ends continuous reverse: recording stops and the loop plays on forwards
    if (currentState.load() == LooperState::ContinuousReverse)
    {
        stopContinuousReverse();
        currentState.store(LooperState::Playing);
    }
    
    stateTransitionInProgress.store(false);
}

//==============================================================================
void LooperEngine::startRecording()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    
    activeSlot.isRecording.store(true);
    reverseAtRecordStart = (loopMode.load() == LoopMode::Reverse);
    // Always record forward from the start of the buffer: playback reads the loop
    // from 0 to length, and REVERSE only sets the playback direction
    activeSlot.recordPosition.store(0.0);
    currentState.store(LooperState::Recording);
    
    // Notify host on the recordState output, not the record input: echoing an
    // input swallows the next momentary press (same as stackState, issue #71)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::recordState, 1.0f);
}

void LooperEngine::stopRecording()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    
    activeSlot.isRecording.store(false);
    
    int finalLength = static_cast<int>(activeSlot.recordPosition.load());
    activeSlot.length.store(finalLength);
    activeSlot.hasContent.store(finalLength > 0);
    currentState.store(LooperState::Stopped);
    
    // Notify host that recording stopped (recordState output, not record input)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::recordState, 0.0f);
}

void LooperEngine::startPlayback()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    
    if (activeSlot.hasContent.load())
    {
        activeSlot.isPlaying.store(true);
        activeSlot.playPosition.store((loopMode.load() == LoopMode::Reverse)
            ? static_cast<double>(activeSlot.length.load() - 1)
            : 0.0);
        currentState.store(LooperState::Playing);

        // Notify host on the dedicated read-only output for the PLAY/STOP widget
        // (issue #66). Not on the play input: that would swallow the next momentary press
        if (parameterNotifyCallback)
            parameterNotifyCallback(ParameterIDs::playState, 1.0f);
    }
}

void LooperEngine::stopPlayback()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];

    // End any stack first, so the next playback doesn't resume overdubbing
    // (in Latch mode the stack is usually still running when STOP or Once ends playback - issue #71)
    if (currentState.load() == LooperState::Overdubbing)
        stopOverdubbing();
    else if (currentState.load() == LooperState::ContinuousReverse)
        stopContinuousReverse();

    activeSlot.isPlaying.store(false);
    currentState.store(LooperState::Stopped);

    // Notify host that playback stopped (playState output, not play input - issue #66)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::playState, 0.0f);
}

void LooperEngine::startOverdubbing()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    
    if (activeSlot.hasContent.load())
    {
        activeSlot.isRecording.store(true);
        activeSlot.isPlaying.store(true);
        lastStackedPos.store(-1);  // Nothing stacked yet in this stack
        currentState.store(LooperState::Overdubbing);
        stackMode.store(StackMode::On);

        // Notify host of stack mode on. Use the stackState output, not the stack
        // input: echoing the input can swallow the pedal's next edge (issue #71)
        if (parameterNotifyCallback)
            parameterNotifyCallback(ParameterIDs::stackState, 1.0f);
    }
}

void LooperEngine::stopOverdubbing()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    
    activeSlot.isRecording.store(false);
    currentState.store(LooperState::Playing);
    stackMode.store(StackMode::Off);
    
    // Notify host of stack mode off (stackState output, not stack input - issue #71)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::stackState, 0.0f);
}

// Plays the take backwards while recording over it (issue #14)
void LooperEngine::startContinuousReverse()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];

    if (activeSlot.hasContent.load())
    {
        // The first pass reads the take from its end
        continuousReverseStep = -1;
        activeSlot.playPosition.store(static_cast<double>(activeSlot.length.load() - 1));
        activeSlot.isRecording.store(true);
        activeSlot.isPlaying.store(true);
        currentState.store(LooperState::ContinuousReverse);

        // RECORD and PLAY both stay lit in this mode. Notify on the *State
        // outputs only: echoing the record/play inputs swallows the next momentary press
        if (parameterNotifyCallback)
        {
            parameterNotifyCallback(ParameterIDs::recordState, 1.0f);
            parameterNotifyCallback(ParameterIDs::playState,   1.0f);
        }
    }
}

// Stops recording over the loop; the caller sets the next state
void LooperEngine::stopContinuousReverse()
{
    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];

    activeSlot.isRecording.store(false);

    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::recordState, 0.0f);
}

void LooperEngine::toggleThruMute()
// do we even need enable/disable functions separately?
{
    auto current = thruMute.load();
    auto newState = (current == ThruMuteState::Off) ? ThruMuteState::On : ThruMuteState::Off;
    thruMute.store(newState);
    
    // Notify host of state change
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::thruMute, (newState == ThruMuteState::On) ? 1.0f : 0.0f);
}

void LooperEngine::toggleDirection()
{
    auto currentDir = currentDirection.load();
    auto currentLoop = loopMode.load();
    
    auto newDir = (currentDir == DirectionMode::Forward) ? DirectionMode::Reverse : DirectionMode::Forward;
    auto newLoop = (currentLoop == LoopMode::Normal) ? LoopMode::Reverse : LoopMode::Normal;
    
    currentDirection.store(newDir);
    loopMode.store(newLoop);

    auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot.load())];
    // Ensure playhead stays within bounds after direction change
    double currentPlayPos = activeSlot.playPosition.load();
    int currentLength = activeSlot.length.load();
    if (currentPlayPos < 0.0f && currentLength > 0)
        activeSlot.playPosition.store(currentPlayPos + currentLength);
    else if (currentPlayPos >= currentLength && currentLength > 0)
        activeSlot.playPosition.store(std::fmod(currentPlayPos, static_cast<double>(currentLength)));
    
    // Notify host of state change
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::reverse, (newLoop == LoopMode::Reverse) ? 1.0f : 0.0f);
}

void LooperEngine::toggleOnceMode()
{
    auto current = onceMode.load();
    auto newMode = (current == OnceMode::Off) ? OnceMode::On : OnceMode::Off;
    onceMode.store(newMode);
    
    // Notify host of state change (use onceState output param, not once input)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::onceState, (newMode == OnceMode::On) ? 1.0f : 0.0f);
}

void LooperEngine::setOnceMode(OnceMode mode)
{
    onceMode.store(mode);
    
    // Notify host of state change (use onceState output param, not once input)
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::onceState, (mode == OnceMode::On) ? 1.0f : 0.0f);
}

void LooperEngine::toggleStackMode()
{
    auto current = stackMode.load();
    stackMode.store((current == StackMode::Off) ? StackMode::On : StackMode::Off);
}

void LooperEngine::setStackMode(StackMode mode)
{
    stackMode.store(mode);
}

void LooperEngine::toggleSpeedMode()
{
    auto current = speedMode.load();
    auto newMode = (current == SpeedMode::Normal) ? SpeedMode::Half : SpeedMode::Normal;
    speedMode.store(newMode);
    
    // Notify host of speed mode change
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::slowMode, (newMode == SpeedMode::Half) ? 1.0f : 0.0f);
}

void LooperEngine::setSpeedMode(SpeedMode mode)
{
    speedMode.store(mode);
    
    // Notify host of speed mode change
    if (parameterNotifyCallback)
        parameterNotifyCallback(ParameterIDs::slowMode, (mode == SpeedMode::Half) ? 1.0f : 0.0f);
}

//==============================================================================
void LooperEngine::processRecording(juce::AudioBuffer<float>& buffer, LoopSlot& slot)
{
    int numSamples = buffer.getNumSamples();
    const int inputChannels = buffer.getNumChannels();
    float speed = (speedMode.load() == SpeedMode::Half) ? 0.5f : 1.0f;
    
    for (int sample = 0; sample < numSamples; ++sample)
    {
        double currentRecordPos = slot.recordPosition.load();
        int writePos = static_cast<int>(currentRecordPos);
        
        // Check bounds BEFORE writing
        if (writePos < 0 || writePos >= maxLoopSamples)
        {
            // Buffer filled or invalid position - stop recording
            stopRecording();
            break;  // Stop writing; THRU MUTE below still applies to the whole block
        }

        for (int channel = 0; channel < numChannels; ++channel)
        {
            // If we only have a mono input, mirror it across all loop channels
            const int sourceChannel = (inputChannels > 0) ? juce::jmin(channel, inputChannels - 1) : 0;
            const float inputSample = (inputChannels > 0) ? buffer.getSample(sourceChannel, sample) : 0.0f;
            slot.buffer.setSample(channel, writePos, inputSample);
        }
        
        slot.recordPosition.store(currentRecordPos + speed);
    }
    
    // When thru mute is on, mute the input passthrough while recording
    if (thruMute.load() == ThruMuteState::On)
        buffer.clear();
}

void LooperEngine::processPlayback(juce::AudioBuffer<float>& buffer, LoopSlot& slot)
{
    if (!slot.hasContent.load() || slot.length.load() == 0)
    {
        buffer.clear();
        return;
    }

    // If stack mode is active, handle the whole buffer in the overdub path to
    // avoid re-processing the buffer per channel/sample.
    if (stackMode.load() == StackMode::On)
    {
        processOverdubbing(buffer, slot);
        return;
    }

    int numSamples = buffer.getNumSamples();
    float speed = (speedMode.load() == SpeedMode::Half) ? 0.5f : 1.0f;
    auto thruMuteState = thruMute.load();
    int slotLength = slot.length.load();
    float volume = outputVolume.load();  // Apply volume to loop signal only (issue #44)
    
    for (int sampleNum = 0; sampleNum < numSamples; ++sampleNum)
    {
        double currentPlayPos = slot.playPosition.load();
        for (int channel = 0; channel < numChannels; ++channel)
        {
            int pos = static_cast<int>(currentPlayPos);
            float frac = static_cast<float>(currentPlayPos - pos);

            // A fractional playhead sits between pos and pos + 1 in either direction
            int nextPos = (pos + 1) % slotLength;
            float sample1 = slot.buffer.getSample(channel, pos);
            float sample2 = slot.buffer.getSample(channel, nextPos);
            float loopSample = sample1 + frac * (sample2 - sample1);
            
            // Apply volume to loop signal only, not input (issue #44)
            float scaledLoopSample = loopSample * volume;
            
            // Thru mute handling: when ON, only play loop; when OFF, mix input with loop
            if (thruMuteState == ThruMuteState::On)
            {
                buffer.setSample(channel, sampleNum, scaledLoopSample);
            }
            else
            {
                float inputSample = buffer.getSample(channel, sampleNum);
                buffer.setSample(channel, sampleNum, scaledLoopSample + inputSample);
            }
        }
        
        bool wrapped = advancePosition(slot.playPosition, slotLength, speed);
        
        if (wrapped)
            loopWrapped.store(true);
        
        // Once mode: request stop via flag instead of direct state write (issue #38)
        // Read onceMode live, so a ONCE OFF that lands mid-block still keeps the loop going (issue #62)
        if (wrapped && onceMode.load() == OnceMode::On)
        {
            stopPlayback();
            shouldDisableOnce.store(true);  // Cleared by processAudioThreadRequests()
            // Stopped from here on: pass the rest of the block through, or silence it under THRU MUTE
            if (thruMuteState == ThruMuteState::On)
                buffer.clear(sampleNum + 1, numSamples - sampleNum - 1);
            break;
        }
    }
}

void LooperEngine::processOverdubbing(juce::AudioBuffer<float>& buffer, LoopSlot& slot)
{
    if (!slot.hasContent.load() || slot.length.load() == 0)
    {
        processRecording(buffer, slot);
        return;
    }

    int numSamples = buffer.getNumSamples();
    const int inputChannels = buffer.getNumChannels();
    float speed = (speedMode.load() == SpeedMode::Half) ? 0.5f : 1.0f;
    auto thruMuteState = thruMute.load();
    int slotLength = slot.length.load();
    float volume = outputVolume.load();  // Apply volume to loop output only (issue #44)
    
    for (int sample = 0; sample < numSamples; ++sample)
    {
        double currentPlayPos = slot.playPosition.load();
        int pos = static_cast<int>(currentPlayPos);

        // At half speed the playhead visits each loop sample twice; stack only on the
        // first visit, so each pass applies the 2.5 dB drop and adds the input once
        const bool stackThisSample = (pos != lastStackedPos.exchange(pos));

        for (int channel = 0; channel < numChannels; ++channel)
        {
            // Mirror mono input across all loop channels when needed
            const int sourceChannel = (inputChannels > 0) ? juce::jmin(channel, inputChannels - 1) : 0;
            float inputSample = (inputChannels > 0) ? buffer.getSample(sourceChannel, sample) : 0.0f;
            float overdubSample = slot.buffer.getSample(channel, pos);

            if (stackThisSample)
            {
                // Overdub: mix input with existing content
                // Attenuate existing loop by 2.5dB to prevent overloading when stacking
                constexpr float stackAttenuation = 0.74989420933f; // -2.5dB
                overdubSample = overdubSample * stackAttenuation + (inputSample * feedbackAmount.load());
                slot.buffer.setSample(channel, pos, overdubSample);
            }
            
            // Apply volume to loop output only, not input (issue #44)
            float scaledLoopOutput = overdubSample * volume;
            
            // Thru mute handling: when ON, only output loop; when OFF, mix with input
            if (thruMuteState == ThruMuteState::On)
            {
                buffer.setSample(channel, sample, scaledLoopOutput);
            }
            else
            {
                buffer.setSample(channel, sample, scaledLoopOutput + inputSample);
            }
        }
        
        bool wrapped = advancePosition(slot.playPosition, slotLength, speed);

        if (wrapped)
            loopWrapped.store(true);

        // Once mode: request stop via flag instead of direct state write (issue #38)
        // Read onceMode live, so a ONCE OFF that lands mid-block still keeps the loop going (issue #62)
        if (wrapped && onceMode.load() == OnceMode::On)
        {
            stopPlayback();
            shouldDisableOnce.store(true);  // Cleared by processAudioThreadRequests()
            // Stopped from here on: pass the rest of the block through, or silence it under THRU MUTE
            if (thruMuteState == ThruMuteState::On)
                buffer.clear(sample + 1, numSamples - sample - 1);
            break;
        }
    }
}

// Continuous reverse (README, DIRECTION): each pass plays the pass before it
// backwards while recording the live input over it. The head reads a loop sample,
// writes the input in its place, and turns around at each end of the loop, so every
// pass reads back what the previous pass wrote, in the opposite order.
// Always runs at full speed.
void LooperEngine::processContinuousReverse(juce::AudioBuffer<float>& buffer, LoopSlot& slot)
{
    int numSamples = buffer.getNumSamples();
    const int inputChannels = buffer.getNumChannels();
    auto thruMuteState = thruMute.load();
    int slotLength = slot.length.load();
    float volume = outputVolume.load();  // Apply volume to loop output only (issue #44)

    for (int sample = 0; sample < numSamples; ++sample)
    {
        int pos = static_cast<int>(slot.playPosition.load());

        for (int channel = 0; channel < numChannels; ++channel)
        {
            // Mirror mono input across all loop channels when needed
            const int sourceChannel = (inputChannels > 0) ? juce::jmin(channel, inputChannels - 1) : 0;
            float inputSample = (inputChannels > 0) ? buffer.getSample(sourceChannel, sample) : 0.0f;
            float loopSample = slot.buffer.getSample(channel, pos);
            slot.buffer.setSample(channel, pos, inputSample);

            float scaledLoopOutput = loopSample * volume;

            // Thru mute handling: when ON, only output the reversed loop; when OFF, mix with input
            if (thruMuteState == ThruMuteState::On)
                buffer.setSample(channel, sample, scaledLoopOutput);
            else
                buffer.setSample(channel, sample, scaledLoopOutput + inputSample);
        }

        // At either end, stay on the sample just written and turn around: it is the
        // newest input, so the next pass starts with it
        int nextPos = pos + continuousReverseStep;
        if (nextPos < 0 || nextPos >= slotLength)
        {
            continuousReverseStep = -continuousReverseStep;
            nextPos = pos;
            loopWrapped.store(true);
        }
        slot.playPosition.store(static_cast<double>(nextPos));
    }
}

bool LooperEngine::advancePosition(std::atomic<double>& position, int length, float speed)
{
    bool wrapped = false;
    auto loopDirection = loopMode.load();
    double currentPos = position.load();

    if (loopDirection == LoopMode::Reverse)
    {
        currentPos -= speed;
        // Wrap to end when going below 0
        if (currentPos < 0)
        {
            currentPos += length;
            wrapped = true;
        }
    }
    else
    {
        currentPos += speed;
        // Wrap to beginning when going past end
        if (currentPos >= length)
        {
            currentPos = 0.0;
            wrapped = true;
        }
    }

    position.store(currentPos);
    return wrapped;
}

void LooperEngine::switchToNextLoopSlot()
{
    activeLoopSlot = (activeLoopSlot + 1) % maxLoopSlots;
}

float LooperEngine::getLoopProgress() const
{
    const auto& activeSlot = loopSlots[static_cast<size_t>(activeLoopSlot)];
    
    if (!activeSlot.hasContent.load() || activeSlot.length.load() == 0)
        return 0.0f;
    
    return static_cast<float>(activeSlot.playPosition.load() / activeSlot.length.load());
}
