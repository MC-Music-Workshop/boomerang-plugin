#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "git_version.h"  // Generated at build time with current git hash

// OUTPUT LEVEL roller geometry (issue #82), in base 700x200 units, measured off the faceplate photo
namespace Roller
{
    constexpr float visibleHalfAngle = 1.22f;  // the window shows the drum's front ±70°
    constexpr float dotSpacing       = 8.5f;   // between dots, along the drum surface
    constexpr float dotSlope         = 0.35f;  // each dot sits this much right per unit further round
    constexpr float dotSize          = 5.5f;
    constexpr float knurlPitch       = 6.5f;

    // Surface rolled past the window across the full level range: just enough for the
    // dot line's exit point to sweep the printed 0-10 scale once
    inline float travel(const Skin& s) { return s.rollerScaleX.getLength() / dotSlope; }
}

// Extension control legends sit just outside their control; hit areas include them
static juce::Rectangle<float> miniButtonLegendArea(juce::Rectangle<float> pad)
{
    return juce::Rectangle<float>(36.0f, 8.0f).withCentre({ pad.getCentreX(), pad.getY() - 4.5f });
}

static juce::Rectangle<float> latchLegendArea(const Skin& s)
{
    return { s.latchSlot.getRight() + 1.5f, s.latchSlot.getCentreY() - 6.5f, 20.0f, 13.0f };
}

//==============================================================================
BoomerangAudioProcessorEditor::BoomerangAudioProcessorEditor (BoomerangAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p), progressBar(progressValue)
{
    // Restore the skin saved with the session (background image + control layout + palette)
    setSkin(audioProcessor.getAPVTS().state.getProperty(StateIDs::skin, 0));

    // Set default size and make resizable with aspect ratio constraint
    // Aspect ratio depends on footer visibility: 700x240 (with footer) or 700x200 (without)
    setResizable(true, true);
    if (showFooterBar)
    {
        // Footer visible: 700x240 aspect ratio, default at 1.5x scale (1050x360)
        setSize(1050, 360);
        setResizeLimits(350, 120, 1400, 480);  // 0.5x to 2x scale
        getConstrainer()->setFixedAspectRatio(700.0 / 240.0);
    }
    else
    {
        // Footer hidden: 700x200 aspect ratio (image only), default at 1.5x scale (1050x300)
        setSize(1050, 300);
        setResizeLimits(350, 100, 1400, 400);  // 0.5x to 2x scale
        getConstrainer()->setFixedAspectRatio(700.0 / 200.0);
    }

    // Setup buttons as transparent overlays
    // Position them over the foot switches in the image
    // Image dimensions: 700x200, buttons are roughly centered vertically at y~130
    
    setupButton(thruMuteButton, "", juce::Colours::transparentBlack, true);  // No text, transparent
    setupButton(recordButton, "", juce::Colours::transparentBlack, false);
    setupButton(playButton, "", juce::Colours::transparentBlack, false);
    setupButton(onceButton, "", juce::Colours::transparentBlack, false);
    setupButton(stackButton, "", juce::Colours::transparentBlack, false);  // Momentary, not toggle
    setupButton(reverseButton, "", juce::Colours::transparentBlack, true);
    
    // Make buttons semi-transparent for hover feedback
    thruMuteButton.setAlpha(0.0f);  // Fully transparent by default
    recordButton.setAlpha(0.0f);
    playButton.setAlpha(0.0f);
    onceButton.setAlpha(0.0f);
    stackButton.setAlpha(0.0f);
    reverseButton.setAlpha(0.0f);

    // STACK mode slide switch: invisible hit area, the switch itself is drawn in paint() (issue #71)
    setupButton(stackLatchButton, "", juce::Colours::transparentBlack, true);
    stackLatchButton.setAlpha(0.0f);

    // ONCE OFF push-button: invisible hit area, the button itself is drawn in paint() (issue #62)
    setupButton(onceOffButton, "", juce::Colours::transparentBlack, false);
    onceOffButton.setAlpha(0.0f);

    // SLOW push-button: invisible hit area, the button itself is drawn in paint() (issue #78)
    setupButton(slowButton, "", juce::Colours::transparentBlack, false);
    slowButton.setAlpha(0.0f);

    // Setup sliders
    // Volume slider overlays the OUTPUT LEVEL knob in the image
    volumeSlider.setSliderStyle(juce::Slider::LinearVertical);
    volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider.setRange(0.0, 1.0, 0.01);
    volumeSlider.setValue(1.0);
    volumeSlider.setAlpha(1.0f);  // Semi-transparent to show device knob
    addAndMakeVisible(volumeSlider);

    statusLabel.setText("Stopped", juce::dontSendNotification);
    statusLabel.setJustificationType(juce::Justification::centred);
    statusLabel.setFont(juce::Font(juce::FontOptions(12.0f)));
    addAndMakeVisible(statusLabel);

    // Setup version label
    versionLabel.setText("v" BOOMERANG_VERSION " (" BOOMERANG_GIT_HASH ")", juce::dontSendNotification);
    versionLabel.setJustificationType(juce::Justification::bottomRight);
    versionLabel.setFont(juce::Font(juce::FontOptions(10.0f)));
    versionLabel.setColour(juce::Label::textColourId, juce::Colours::white.withAlpha(0.5f));
    addAndMakeVisible(versionLabel);

    // Setup settings button (invisible, gear drawn in paint())
    settingsButton.setButtonText("");
    settingsButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    settingsButton.setColour(juce::TextButton::buttonOnColourId, juce::Colours::transparentBlack);
    settingsButton.onClick = [this]() { showSettingsMenu(); };
    addAndMakeVisible(settingsButton);

    // Setup progress bar
    // addAndMakeVisible(progressBar);  // Hidden for now

    // Attach continuous controls to APVTS
    volumeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        audioProcessor.getAPVTS(), "volume", volumeSlider);
    stackLatchAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        audioProcessor.getAPVTS(), ParameterIDs::stackLatch, stackLatchButton);
    stackLatchThumbPos = stackLatchButton.getToggleState() ? 1.0f : 0.0f;  // Start in place, no slide on open

    // All buttons use onClick - manual control, visual state synced in timer
    thruMuteButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onThruMuteButtonPressed();
    };
    
    recordButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onRecordButtonPressed();
    };
    
    playButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onPlayButtonPressed();
    };
    
    onceButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onOnceButtonPressed();
    };

    onceOffButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onOnceOffButtonPressed();
    };

    slowButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onSlowButtonPressed();
    };

    reverseButton.onClick = [this]() {
        audioProcessor.getLooperEngine()->onReverseButtonPressed();
    };
    
    // Stack button - use onClick for stopped (speed toggle), onStateChange for playing (overdub)
    stackButton.onClick = [this]() {
        auto state = audioProcessor.getLooperEngine()->getState();
        // onClick only does something when stopped - toggles speed
        if (state == LooperEngine::LooperState::Stopped)
        {
            audioProcessor.getLooperEngine()->onStackButtonPressed();
        }
    };
    
    // Handle press/release for overdub while playing
    stackButton.onStateChange = [this]() {
        // Only count it as down while the mouse is really held. On release, JUCE flashes an
        // unpainted (alpha 0) button back to down for 100ms, which read as a second press
        // and unlatched the stack straight away (issue #71)
        bool isDown = stackButton.isDown() && stackButton.isMouseButtonDown();
        bool wasDown = stackButtonWasDown.load();
        auto state = audioProcessor.getLooperEngine()->getState();
        
        // Only handle state changes when playing/overdubbing
        if (state == LooperEngine::LooperState::Playing || state == LooperEngine::LooperState::Overdubbing)
        {
            if (isDown && !wasDown)
            {
                audioProcessor.getLooperEngine()->onStackButtonPressed();
                stackButtonWasDown.store(true);
            }
            else if (!isDown && wasDown)
            {
                audioProcessor.getLooperEngine()->onStackButtonReleased();
                stackButtonWasDown.store(false);
            }
        }
        else
        {
            // Keep tracking synced when not playing
            stackButtonWasDown.store(isDown);
        }
    };

    // Start timer for UI updates and audio thread request processing (issue #38)
    startTimer(16); // 16ms (~60Hz) for responsive UI and Once mode auto-off
}

BoomerangAudioProcessorEditor::~BoomerangAudioProcessorEditor()
{
    stopTimer();
}

//==============================================================================
void BoomerangAudioProcessorEditor::mouseDown(const juce::MouseEvent& event)
{
    // Right-click no longer used - settings are in the gear menu
    juce::AudioProcessorEditor::mouseDown(event);
}

void BoomerangAudioProcessorEditor::paint (juce::Graphics& g)
{
    // Draw the skin's background image scaled to window size
    if (skin->background.isValid())
    {
        // When footer is hidden, image fills entire window
        // When footer is shown, image fills top portion (200/240 of height)
        int destHeight = showFooterBar
            ? static_cast<int>(getHeight() * (200.0 / 240.0))
            : getHeight();

        // drawImage(image, destX, destY, destW, destH, srcX, srcY, srcW, srcH)
        g.drawImage(skin->background,
                   0, 0, getWidth(), destHeight,
                   0, 0, skin->background.getWidth(), skin->background.getHeight(),
                   false);
    }
    else
    {
        // Fallback: solid color
        g.fillAll(juce::Colour(0xff404040));
        g.setColour(juce::Colours::white);
        g.drawText("Background image not found", getLocalBounds(), juce::Justification::centred);
    }
    
    // Draw inset shadow effect when buttons are pressed (always active)
    // This creates a "pushed in" look by drawing shadows at top/left edges
    auto drawPressedInsetShadow = [&](juce::TextButton& button, bool round) {
        if (button.isDown())
        {
            auto bounds = button.getBounds();

            // Circular footswitch (drawn skins): simple darkening reads as "pressed"
            if (round)
            {
                g.setColour(juce::Colours::black.withAlpha(0.35f));
                g.fillEllipse(bounds.toFloat());
                return;
            }
            float shadowDepth = 4.0f;  // How "deep" the button appears pressed
            auto boundsF = bounds.toFloat();  // Gradient points are floats

            // Dark shadow on top edge (light coming from above)
            g.setGradientFill(juce::ColourGradient(
                juce::Colours::black.withAlpha(0.6f),
                boundsF.getX(), boundsF.getY(),
                juce::Colours::transparentBlack,
                boundsF.getX(), boundsF.getY() + shadowDepth * 2,
                false));
            g.fillRect(bounds.getX(), bounds.getY(), bounds.getWidth(), (int)(shadowDepth * 2));
            
            // Dark shadow on left edge
            g.setGradientFill(juce::ColourGradient(
                juce::Colours::black.withAlpha(0.5f),
                boundsF.getX(), boundsF.getY(),
                juce::Colours::transparentBlack,
                boundsF.getX() + shadowDepth * 2, boundsF.getY(),
                false));
            g.fillRect(bounds.getX(), bounds.getY(), (int)(shadowDepth * 2), bounds.getHeight());
            
            // Subtle highlight on bottom edge (recessed surface catching light)
            g.setGradientFill(juce::ColourGradient(
                juce::Colours::transparentWhite,
                boundsF.getX(), boundsF.getBottom() - shadowDepth,
                juce::Colours::white.withAlpha(0.15f),
                boundsF.getX(), boundsF.getBottom(),
                false));
            g.fillRect(bounds.getX(), bounds.getBottom() - (int)shadowDepth, bounds.getWidth(), (int)shadowDepth);
            
            // Overall darkening to simulate being in shadow
            g.setColour(juce::Colours::black.withAlpha(0.2f));
            g.fillRect(bounds);
        }
    };
    
    // Apply inset shadow to all buttons when pressed
    drawPressedInsetShadow(thruMuteButton, false);
    drawPressedInsetShadow(recordButton,   skin->roundFootswitches);
    drawPressedInsetShadow(playButton,     skin->roundFootswitches);
    drawPressedInsetShadow(onceButton,     skin->roundFootswitches);
    drawPressedInsetShadow(stackButton,    skin->roundFootswitches);
    drawPressedInsetShadow(reverseButton,  skin->roundFootswitches);
    
    // Additional overlay effects - only when overlays enabled
    if (showButtonOverlays)
    {
        auto drawButtonPressEffect = [&](juce::TextButton& button, juce::Colour colour, int flashCounter) {
            auto bounds = button.getBounds();
            
            // Release flash - bright pulse that fades
            if (!button.isDown() && flashCounter > 0)
            {
                float alpha = static_cast<float>(flashCounter) / 5.0f * 0.5f;  // Fade from 0.5 to 0
                g.setColour(colour.withAlpha(alpha));
                g.fillRect(bounds);
            }
        };
        
        // Draw release flash effects for all buttons
        drawButtonPressEffect(thruMuteButton, juce::Colours::yellow, thruMuteFlashCounter);
        drawButtonPressEffect(playButton, juce::Colours::green, playFlashCounter);
        drawButtonPressEffect(onceButton, juce::Colours::blue, onceFlashCounter);
        drawButtonPressEffect(stackButton, juce::Colours::orange, stackFlashCounter);
        drawButtonPressEffect(reverseButton, juce::Colours::purple, reverseFlashCounter);
        
        // Record button: combine press effect with loop wrap flash
        if (recordButton.isDown())
        {
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillRect(recordButton.getBounds());
        }
        else if (recordFlashCounter > 0)  // Loop wrap flash
        {
            g.setColour(juce::Colours::red.withAlpha(0.7f));
            g.fillRect(recordButton.getBounds());
        }
        else if (recordBtnFlashCounter > 0)  // Release flash
        {
            float alpha = static_cast<float>(recordBtnFlashCounter) / 5.0f * 0.5f;
            g.setColour(juce::Colours::red.withAlpha(alpha));
            g.fillRect(recordButton.getBounds());
        }
        
        // Hover/toggle overlays
        auto drawHoverOverlay = [&](juce::TextButton& button, juce::Colour colour) {
            if (button.isMouseOver() && !button.isDown())
            {
                g.setColour(colour.withAlpha(0.2f));
                g.fillRect(button.getBounds());
            }
            if (button.getToggleState())
            {
                g.setColour(colour.withAlpha(0.4f));
                g.fillRect(button.getBounds());
            }
        };
        
        drawHoverOverlay(thruMuteButton, juce::Colours::yellow);
        drawHoverOverlay(recordButton, juce::Colours::red);
        drawHoverOverlay(playButton, juce::Colours::green);
        drawHoverOverlay(onceButton, juce::Colours::blue);
        drawHoverOverlay(stackButton, juce::Colours::orange);
        drawHoverOverlay(reverseButton, juce::Colours::purple);
    }
    
    // Volume thumb overlay - small box that follows the slider position
    // (skins that draw their own fader show the thumb at all times)
    if (! skin->hasVolumeRoller
        && (skin->alwaysShowVolumeThumb || volumeSlider.isMouseOver() || volumeSlider.isMouseButtonDown()))
    {
        auto sliderBounds = volumeSlider.getBounds();
        double proportion = (volumeSlider.getValue() - volumeSlider.getMinimum()) / 
                           (volumeSlider.getMaximum() - volumeSlider.getMinimum());
        
        // Calculate thumb position (inverted for vertical slider - top is max)
        int thumbHeight = sliderBounds.getHeight() / 8;  // Small box
        int thumbWidth = sliderBounds.getWidth() / 2;     // Half width
        int thumbX = sliderBounds.getX() + (sliderBounds.getWidth() - thumbWidth) / 2;  // Center horizontally
        int thumbY = sliderBounds.getY() + static_cast<int>((1.0 - proportion) * (sliderBounds.getHeight() - thumbHeight));
        
        juce::Rectangle<int> thumbRect(thumbX, thumbY, thumbWidth, thumbHeight);
        
        float thumbAlpha = skin->alwaysShowVolumeThumb
            ? (volumeSlider.isMouseButtonDown() ? 1.0f : 0.85f)
            : (volumeSlider.isMouseButtonDown() ? 0.5f : 0.3f);
        g.setColour(skin->volumeThumbColour.withAlpha(thumbAlpha));
        g.fillRect(thumbRect);
    }

    // Draw LEDs at the skin's positions (scaled coordinates)
    float scale = static_cast<float>(getWidth()) / 700.0f;
    int ledSize = static_cast<int>(static_cast<float>(skin->ledSize) * scale);
    auto scaled = [scale](juce::Point<int> p) { return (p.toFloat() * scale).toInt(); };

    // Record LED: flash when loop wraps (like record button overlay), otherwise show normal state
    bool recordLEDFlashing = (recordFlashCounter > 0);
    const bool ledStates[5] = { recordLEDFlashing || recordLED, playLED, onceLED, reverseLED, stackLED };
    for (size_t i = 0; i < 5; ++i)
    {
        auto p = scaled(skin->ledPositions[i]);
        drawLED(g, p.x, p.y, ledSize, skin->ledColours[i], ledStates[i]);
    }

    auto slowPos = scaled(skin->slowLedPosition);
    drawLED(g, slowPos.x, slowPos.y, ledSize, skin->slowLedColour, slowLED);

    // Thru Mute engaged LED (only on skins that have one)
    if (skin->hasThruMuteLed)
    {
        auto thruPos = scaled(skin->thruMuteLedPosition);
        drawLED(g, thruPos.x, thruPos.y, ledSize, skin->thruMuteLedColour, thruMuteButton.getToggleState());
    }

    if (skin->hasVolumeRoller)
        drawVolumeRoller(g, scale, static_cast<float>(volumeSlider.valueToProportionOfLength(volumeSlider.getValue())));

    if (stackLatchButton.isVisible())
        drawStackLatchSwitch(g, scale);
    // Legends read brighter while there's a Once to cancel / while at half speed
    if (onceOffButton.isVisible())
        drawMiniButton(g, scale, onceOffButton, skin->onceOffPad, "ONCE OFF", onceLED);
    if (slowButton.isVisible())
        drawMiniButton(g, scale, slowButton,    skin->slowPad,    "SLOW",     slowLED);

    // Draw gear icon for settings button
    {
        auto gearBounds = settingsButton.getBounds().toFloat();
        float gearRadius = gearBounds.getWidth() * 0.35f;
        float centerX = gearBounds.getCentreX();
        float centerY = gearBounds.getCentreY();
        
        // Gear color - brighter on hover
        float alpha = settingsButton.isMouseOver() ? 0.95f : 0.75f;
        g.setColour(juce::Colours::white.withAlpha(alpha));
        
        // Draw gear teeth using a path
        juce::Path gearPath;
        int numTeeth = 8;
        float toothDepth = gearRadius * 0.3f;
        float innerRadius = gearRadius - toothDepth;
        
        for (int i = 0; i < numTeeth * 2; ++i)
        {
            float angle = (float)i * juce::MathConstants<float>::pi / (float)numTeeth;
            float r = (i % 2 == 0) ? gearRadius : innerRadius;
            float x = centerX + std::cos(angle) * r;
            float y = centerY + std::sin(angle) * r;
            
            if (i == 0)
                gearPath.startNewSubPath(x, y);
            else
                gearPath.lineTo(x, y);
        }
        gearPath.closeSubPath();
        
        // Cut out center hole
        float holeRadius = innerRadius * 0.45f;
        gearPath.addEllipse(centerX - holeRadius, centerY - holeRadius, 
                           holeRadius * 2, holeRadius * 2);
        gearPath.setUsingNonZeroWinding(false);
        
        g.fillPath(gearPath);
    }
}

void BoomerangAudioProcessorEditor::resized()
{
    auto bounds = getLocalBounds();
    
    // Calculate scale factor based on current width (base width is 700)
    float scale = static_cast<float>(getWidth()) / 700.0f;
    
    // Helper lambda to scale positions
    auto scaleRect = [scale](juce::Rectangle<int> r) {
        return juce::Rectangle<int>(
            static_cast<int>(static_cast<float>(r.getX()) * scale),
            static_cast<int>(static_cast<float>(r.getY()) * scale),
            static_cast<int>(static_cast<float>(r.getWidth()) * scale),
            static_cast<int>(static_cast<float>(r.getHeight()) * scale)
        );
    };

    // Position transparent controls over the skin's control locations
    // (base positions are in 700x200 coordinates)

    // Thru/Mute button
    thruMuteButton.setBounds(scaleRect(skin->thruMuteRect));

    // Volume slider overlays the OUTPUT LEVEL control
    // Wide clickable area to emulate rolling the volume knob
    volumeSlider.setBounds(scaleRect(skin->volumeRect));

    // Rolling the full range takes as many pixels as the drum surface travels, so it tracks the pointer
    if (skin->hasVolumeRoller)
        volumeSlider.setMouseDragSensitivity(juce::jmax(1, juce::roundToInt(Roller::travel(*skin) * scale)));

    // Main foot switches
    recordButton.setBounds (scaleRect(skin->footswitchRects[0]));
    playButton.setBounds   (scaleRect(skin->footswitchRects[1]));
    onceButton.setBounds   (scaleRect(skin->footswitchRects[2]));
    reverseButton.setBounds(scaleRect(skin->footswitchRects[3]));
    stackButton.setBounds  (scaleRect(skin->footswitchRects[4]));

    // Extension controls, legends included in the hit area (issues #62, #71, #78)
    stackLatchButton.setBounds(scaleRect(skin->latchSlot.getUnion(latchLegendArea(*skin)).expanded(2.0f).getSmallestIntegerContainer()));
    onceOffButton.setBounds   (scaleRect(skin->onceOffPad.getUnion(miniButtonLegendArea(skin->onceOffPad)).expanded(1.0f).getSmallestIntegerContainer()));
    slowButton.setBounds      (scaleRect(skin->slowPad.getUnion(miniButtonLegendArea(skin->slowPad)).expanded(1.0f).getSmallestIntegerContainer()));

    // Settings button (gear icon) - top right corner of the device image
    int gearSize = static_cast<int>(28 * scale);
    settingsButton.setBounds(
        getWidth() - gearSize - static_cast<int>(6 * scale),
        static_cast<int>(6 * scale),
        gearSize,
        gearSize
    );
    
    // Controls area below the image (base: skip 210px for image, then 30px for controls)
    auto controlsArea = bounds;
    controlsArea.removeFromTop(static_cast<int>(210 * scale));
    controlsArea = controlsArea.removeFromTop(static_cast<int>(30 * scale)).reduced(
        static_cast<int>(20 * scale),
        static_cast<int>(5 * scale)
    );
    
    // Status label - visible only when footer bar is shown
    statusLabel.setBounds(controlsArea);
    statusLabel.setFont(juce::Font(juce::FontOptions(12.0f * scale)));
    statusLabel.setVisible(showFooterBar);
    
    // Version label (bottom right, scaled) - visible only when footer bar is shown
    versionLabel.setBounds(
        getWidth() - static_cast<int>(150 * scale),
        getHeight() - static_cast<int>(20 * scale),
        static_cast<int>(140 * scale),
        static_cast<int>(15 * scale)
    );
    versionLabel.setFont(juce::Font(juce::FontOptions(10.0f * scale)));
    versionLabel.setVisible(showFooterBar);
}

void BoomerangAudioProcessorEditor::timerCallback()
{
    // Note: processAudioThreadRequests() is now called from processBlock (issue #51)
    // to ensure Once mode updates even when UI is closed

    // What paint() draws from this timer's state. Buttons and the slider repaint themselves
    auto drawnState = [this] {
        return std::make_tuple(recordLED, playLED, onceLED, reverseLED, stackLED, slowLED,
                               recordFlashCounter, stackLatchThumbPos, slowButton.isVisible(),
                               thruMuteFlashCounter, recordBtnFlashCounter, playFlashCounter,
                               onceFlashCounter, stackFlashCounter, reverseFlashCounter);
    };
    const auto lastDrawnState = drawnState();
    
    updateStatusDisplay();
    
    // Update progress bar
    progressValue = audioProcessor.getLooperEngine()->getLoopProgress();
    
    // Update button toggle states to match engine state
    auto thruState = audioProcessor.getLooperEngine()->getThruMuteState();
    thruMuteButton.setToggleState(thruState == LooperEngine::ThruMuteState::On, juce::dontSendNotification);
    
    auto looperState = audioProcessor.getLooperEngine()->getState();
    // Continuous reverse lights both RECORD and PLAY (issue #14)
    bool isRecording = audioProcessor.getLooperEngine()->isRecording();
    recordButton.setToggleState(isRecording, juce::dontSendNotification);
    
    bool isPlaying = audioProcessor.getLooperEngine()->isPlaying();
    playButton.setToggleState(isPlaying, juce::dontSendNotification);
    
    auto loopMode = audioProcessor.getLooperEngine()->getLoopMode();
    bool isReverse = (loopMode == LooperEngine::LoopMode::Reverse);
    reverseButton.setToggleState(isReverse, juce::dontSendNotification);
    
    auto onceMode = audioProcessor.getLooperEngine()->getOnceMode();
    bool isOnce = (onceMode == LooperEngine::OnceMode::On);
    onceButton.setToggleState(isOnce, juce::dontSendNotification);
    
    auto thruMuteState = audioProcessor.getLooperEngine()->getThruMuteState();
    bool isThruMuted = (thruMuteState == LooperEngine::ThruMuteState::On);
    thruMuteButton.setToggleState(isThruMuted, juce::dontSendNotification);

    // Ease the slide switch thumb towards its new position over a few frames
    float latchTarget = stackLatchButton.getToggleState() ? 1.0f : 0.0f;
    stackLatchThumbPos += (latchTarget - stackLatchThumbPos) * 0.4f;

    // Extension controls disappear when Extended Features is off (also follows session reloads)
    onceOffButton.setVisible(audioProcessor.getExtendedFeatures());
    stackLatchButton.setVisible(audioProcessor.getExtendedFeatures());
    slowButton.setVisible(audioProcessor.getExtendedFeatures());

    // Flash record button when loopCycle parameter is pulsed (issue #51)
    // The Processor now handles detecting loop wraps and pulsing loopCycle
    // We just read the parameter value to sync our visual flash
    if (auto* loopCycleParam = audioProcessor.getAPVTS().getRawParameterValue(ParameterIDs::loopCycle))
    {
        bool loopCycleActive = loopCycleParam->load() >= 0.5f;
        if (loopCycleActive && recordFlashCounter == 0)
        {
            recordFlashCounter = 5;  // Start flash for ~80ms (5 frames at 16ms)
        }
        else if (!loopCycleActive && recordFlashCounter > 0)
        {
            recordFlashCounter--;
        }
    }
    
    // Update LED states
    recordLED = isRecording;
    playLED = isPlaying;
    onceLED = isOnce;
    reverseLED = isReverse;
    
    // Stack LED: on when overdubbing (holding stack while playing)
    stackLED = (looperState == LooperEngine::LooperState::Overdubbing);
    
    // SLOW LED: on when speed mode is slow (half speed)
    auto speedMode = audioProcessor.getLooperEngine()->getSpeedMode();
    slowLED = (speedMode == LooperEngine::SpeedMode::Half);
    
    // Button release flash animation - track state changes
    auto updateButtonFlash = [](juce::TextButton& button, bool& prevDown, int& flashCounter) {
        bool currentlyDown = button.isDown();
        
        if (prevDown && !currentlyDown)  // Just released
            flashCounter = 5;  // Start flash (~80ms)
        else if (flashCounter > 0)
            flashCounter--;
        
        prevDown = currentlyDown;
    };
    
    updateButtonFlash(thruMuteButton, prevThruMuteDown, thruMuteFlashCounter);
    updateButtonFlash(recordButton, prevRecordDown, recordBtnFlashCounter);
    updateButtonFlash(playButton, prevPlayDown, playFlashCounter);
    updateButtonFlash(onceButton, prevOnceDown, onceFlashCounter);
    updateButtonFlash(stackButton, prevStackDown, stackFlashCounter);
    updateButtonFlash(reverseButton, prevReverseDown, reverseFlashCounter);
    
    // Redraw only on a change: an idle window costs nothing
    if (drawnState() != lastDrawnState)
        repaint();
}

//==============================================================================
void BoomerangAudioProcessorEditor::setupButton(juce::TextButton& button, 
                                               const juce::String& text, 
                                               juce::Colour colour,
                                               bool isToggle)
{
    button.setButtonText(text);
    button.setColour(juce::TextButton::buttonColourId, colour.darker(0.8f));
    button.setColour(juce::TextButton::buttonOnColourId, colour);
    button.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    button.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    button.setClickingTogglesState(isToggle);
    addAndMakeVisible(button);
}

void BoomerangAudioProcessorEditor::drawLED(juce::Graphics& g, int x, int y, int size, juce::Colour colour, bool isLit)
{
    // Draw LED as a circle
    if (isLit)
    {
        // Glowing effect when lit
        g.setColour(colour.withAlpha(0.3f));
        g.fillEllipse(juce::Rectangle<int>(x - size, y - size, size * 2, size * 2).toFloat());  // Outer glow

        g.setColour(colour);
        g.fillEllipse(juce::Rectangle<int>(x - size/2, y - size/2, size, size).toFloat());  // LED center
    }
    else
    {
        // Dim when off
        g.setColour(colour.withAlpha(0.1f));
        g.fillEllipse(juce::Rectangle<int>(x - size/2, y - size/2, size, size).toFloat());
    }
}

void BoomerangAudioProcessorEditor::setSkin(int index)
{
    skinIndex = index;
    skin      = &Skins::get(index);

    // Procedural skins draw their own fader and roller skins their own drum, so hide the stock slider chrome there
    if (skin->alwaysShowVolumeThumb || skin->hasVolumeRoller)
    {
        volumeSlider.setColour(juce::Slider::backgroundColourId, juce::Colours::transparentBlack);
        volumeSlider.setColour(juce::Slider::trackColourId,      juce::Colours::transparentBlack);
        volumeSlider.setColour(juce::Slider::thumbColourId,      juce::Colours::transparentBlack);
    }
    else
    {
        volumeSlider.removeColour(juce::Slider::backgroundColourId);
        volumeSlider.removeColour(juce::Slider::trackColourId);
        volumeSlider.removeColour(juce::Slider::thumbColourId);
    }

    // A thumbwheel moves with your finger: clicking it shouldn't jump the level (issue #82)
    volumeSlider.setSliderSnapsToMousePosition(! skin->hasVolumeRoller);

    resized();  // re-place controls on the new skin's layout
    repaint();
}

// Miniature slide switch for STACK mode, styled like panel hardware (issue #71)
// Placement comes from the skin, in 700x200 base coordinates scaled to the window
void BoomerangAudioProcessorEditor::drawStackLatchSwitch(juce::Graphics& g, float scale)
{
    auto s = [scale](float v) { return v * scale; };

    const auto  slot = skin->latchSlot * scale;
    const float slotRadius = slot.getHeight() * 0.5f;

    // Recessed slot: faint highlight on the lower lip, dark well with a shadowed top edge
    g.setColour(juce::Colours::white.withAlpha(0.12f));
    g.fillRoundedRectangle(slot.translated(0.0f, s(0.8f)), slotRadius);
    g.setColour(juce::Colour(0xff080808));
    g.fillRoundedRectangle(slot, slotRadius);
    g.setGradientFill(juce::ColourGradient(juce::Colours::black, slot.getX(), slot.getY(),
                                           juce::Colours::transparentBlack, slot.getX(), slot.getCentreY(), false));
    g.fillRoundedRectangle(slot, slotRadius);

    // Thumb: moulded plastic actuator that slides between the two ends of the slot
    const float thumbSize   = s(9.0f);
    const float thumbRadius = s(1.5f);
    const float thumbLeft   = slot.getX() - s(0.5f);
    const float thumbRight  = slot.getRight() - thumbSize + s(0.5f);
    const juce::Rectangle<float> thumb(thumbLeft + (thumbRight - thumbLeft) * stackLatchThumbPos,
                                       slot.getCentreY() - thumbSize * 0.5f, thumbSize, thumbSize);

    g.setColour(juce::Colours::black.withAlpha(0.55f));
    g.fillRoundedRectangle(thumb.translated(0.0f, s(1.0f)), thumbRadius);  // Drop shadow
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff6a6a6a), thumb.getX(), thumb.getY(),
                                           juce::Colour(0xff262626), thumb.getX(), thumb.getBottom(), false));
    g.fillRoundedRectangle(thumb, thumbRadius);
    g.setColour(juce::Colour(0xff111111));
    g.drawRoundedRectangle(thumb, thumbRadius, s(0.5f));

    // Grip ridges: a dark groove with a lit edge, three across
    for (int i = -1; i <= 1; ++i)
    {
        const float x = thumb.getCentreX() + static_cast<float>(i) * s(2.2f);
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.fillRect(x, thumb.getY() + s(2.0f), s(0.6f), thumbSize - s(4.0f));
        g.setColour(juce::Colours::white.withAlpha(0.18f));
        g.fillRect(x + s(0.6f), thumb.getY() + s(2.0f), s(0.5f), thumbSize - s(4.0f));
    }

    // Single LATCH legend printed like the panel's own labels; it reads brighter when latched
    const bool latched = stackLatchButton.getToggleState();
    const auto font    = juce::Font(juce::FontOptions(s(6.0f)));

    g.setFont(skin->italicLegends ? font.italicised() : font);
    g.setColour(skin->legendColour.withMultipliedAlpha(latched ? 0.95f : 0.45f));
    g.drawText("LATCH", latchLegendArea(*skin) * scale, juce::Justification::centredLeft, false);
}

// Half-size copy of the skin's footswitches, for ONCE OFF (issue #62) and SLOW (issue #78)
// basePad comes from the skin, in 700x200 base coordinates scaled to the window
void BoomerangAudioProcessorEditor::drawMiniButton(juce::Graphics& g, float scale, const juce::Button& button,
                                                   juce::Rectangle<float> basePad, const juce::String& legend, bool legendLit)
{
    auto s = [scale](float v) { return v * scale; };

    const auto pad     = basePad * scale;
    const bool pressed = button.isDown();

    // Legend printed like the panel's own labels; it reads brighter while lit
    const auto font = juce::Font(juce::FontOptions(s(6.0f)));
    g.setFont(skin->italicLegends ? font.italicised() : font);
    g.setColour(skin->legendColour.withMultipliedAlpha(legendLit ? 0.95f : 0.45f));
    g.drawText(legend, miniButtonLegendArea(basePad) * scale, juce::Justification::centred, false);

    if (skin->roundFootswitches)
    {
        // Steel footswitch, in the same proportions as the drawn skin's full-size ones
        const float unit = pad.getWidth() / 44.0f;

        g.setColour(juce::Colour(0xff0d0e11));
        g.fillEllipse(pad);  // Recessed bezel

        const auto cap = pad.reduced(4.0f * unit);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff5a616b), cap.getCentreX(), cap.getY(),
                                               juce::Colour(0xff30353c), cap.getCentreX(), cap.getBottom(), false));
        g.fillEllipse(cap);
        g.setColour(juce::Colour(0x30ffffff));
        g.drawEllipse(cap.reduced(unit), unit);

        const auto inner = pad.reduced(10.0f * unit);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff3d434b), inner.getCentreX(), inner.getY(),
                                               juce::Colour(0xff4a515a), inner.getCentreX(), inner.getBottom(), false));
        g.fillEllipse(inner);

        if (pressed)
        {
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillEllipse(pad);
        }
        return;
    }

    // Ribbed rubber pad. Shadow under its lower edge, like the footswitches cast on the panel
    const float radius = s(3.5f);
    g.setColour(juce::Colours::black.withAlpha(0.6f));
    g.fillRoundedRectangle(pad.expanded(s(0.3f)).translated(0.0f, s(0.8f)), radius);

    // Rubber body, lit from above; sinks a little while pressed
    const auto body = pad.translated(0.0f, pressed ? s(0.5f) : 0.0f);
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff5e5e5e), body.getX(), body.getY(),
                                           juce::Colour(0xff363636), body.getX(), body.getBottom(), false));
    g.fillRoundedRectangle(body, radius);

    // Grooves: dark horizontal ribs across the pad, split down the middle
    g.setColour(juce::Colour(0xff141414));
    const int numGrooves = 4;
    for (int i = 1; i <= numGrooves; ++i)
    {
        const float y = body.getY() + body.getHeight() * static_cast<float>(i) / static_cast<float>(numGrooves + 1);
        g.fillRect(body.getX() + s(1.2f), y - s(0.45f), body.getWidth() - s(2.4f), s(0.9f));
    }
    g.fillRect(body.getCentreX() - s(0.4f), body.getY() + s(1.5f), s(0.8f), body.getHeight() - s(3.0f));

    // Rubber rim catching the light
    g.setColour(juce::Colours::white.withAlpha(0.22f));
    g.drawRoundedRectangle(body.reduced(s(0.3f)), radius, s(0.6f));

    if (pressed)
    {
        g.setColour(juce::Colours::black.withAlpha(0.25f));
        g.fillRoundedRectangle(body, radius);
    }
}

// OUTPUT LEVEL thumbwheel seen through the faceplate window (issue #82).
// The drum is a cylinder on its side; the window shows its front face. Surface points are
// (x, u) with u running round the circumference: a point shows at angle a = (u - rolled) / radius,
// i.e. at y = centre + radius * sin(a), foreshortened by cos(a). The dots sit on a diagonal
// line, so as the drum rolls, the point where that line leaves the window's bottom edge
// walks along the 0-10 scale printed below it.
void BoomerangAudioProcessorEditor::drawVolumeRoller(juce::Graphics& g, float scale, float proportion)
{
    const auto  win    = skin->rollerWindow;
    const float radius = win.getHeight() * 0.5f / std::sin(Roller::visibleHalfAngle);
    const float arc    = radius * Roller::visibleHalfAngle;                            // surface visible either side of centre
    const float rolled = proportion * Roller::travel(*skin);                           // surface at the window's centre line
    const float lineX0 = skin->rollerScaleX.getStart() - Roller::dotSlope * arc;      // dot line's x at u = 0: exits at "0" when rolled = 0

    juce::Graphics::ScopedSaveState state(g);
    g.addTransform(juce::AffineTransform::scale(scale));  // draw in base 700x200 units
    g.reduceClipRegion(win.toNearestInt());

    // Drum body
    g.setColour(juce::Colour(0xff060606));
    g.fillRect(win);

    // Knurl: two families of diagonal grooves, sampled down the visible arc so they bend with the drum
    constexpr int samples = 16;
    const int firstGroove = static_cast<int>(std::floor((rolled - arc - win.getWidth()) / Roller::knurlPitch));
    const int lastGroove  = static_cast<int>(std::ceil ((rolled + arc + win.getWidth()) / Roller::knurlPitch));

    g.setColour(juce::Colour(0xff5e5e5e));
    for (int n = firstGroove; n <= lastGroove; ++n)
    {
        for (float dir : { 1.0f, -1.0f })
        {
            juce::Path groove;
            for (int i = 0; i <= samples; ++i)
            {
                const float a = Roller::visibleHalfAngle * (2.0f * static_cast<float>(i) / samples - 1.0f);
                const float u = rolled + radius * a;
                const juce::Point<float> p(win.getX() + dir * (u - static_cast<float>(n) * Roller::knurlPitch),
                                           win.getCentreY() + radius * std::sin(a));
                if (i == 0) groove.startNewSubPath(p);
                else        groove.lineTo(p);
            }
            g.strokePath(groove, juce::PathStrokeType(1.0f));
        }
    }

    // Dots, squashed and dimmed as they turn away
    const int firstDot = static_cast<int>(std::ceil ((rolled - arc) / Roller::dotSpacing));
    const int lastDot  = static_cast<int>(std::floor((rolled + arc) / Roller::dotSpacing));
    for (int i = firstDot; i <= lastDot; ++i)
    {
        const float u      = static_cast<float>(i) * Roller::dotSpacing;
        const float a      = (u - rolled) / radius;
        const float facing = std::cos(a);
        const juce::Point<float> centre(lineX0 + Roller::dotSlope * u, win.getCentreY() + radius * std::sin(a));

        g.setColour(juce::Colour(0xfff2f0e6).withAlpha(0.5f + 0.5f * facing));
        g.fillEllipse(juce::Rectangle<float>(Roller::dotSize, Roller::dotSize * facing).withCentre(centre));
    }

    // Cylinder shading: top and bottom turn away into shadow; lit from just above centre
    juce::ColourGradient shade(juce::Colours::black.withAlpha(0.7f), 0.0f, win.getY(),
                               juce::Colours::black.withAlpha(0.6f), 0.0f, win.getBottom(), false);
    shade.addColour(0.3, juce::Colours::transparentBlack);
    shade.addColour(0.7, juce::Colours::transparentBlack);
    g.setGradientFill(shade);
    g.fillRect(win);
}

void BoomerangAudioProcessorEditor::updateStatusDisplay()
{
    juce::String statusText;
    auto state = audioProcessor.getLooperEngine()->getState();
    auto loopMode = audioProcessor.getLooperEngine()->getLoopMode();
    auto once = audioProcessor.getLooperEngine()->getOnceMode();
    auto stack = audioProcessor.getLooperEngine()->getStackMode();
    auto speed = audioProcessor.getLooperEngine()->getSpeedMode();
    auto thru = audioProcessor.getLooperEngine()->getThruMuteState();
    
    switch (state)
    {
        case LooperEngine::LooperState::Stopped:
            statusText = "Stopped";
            break;
        case LooperEngine::LooperState::Recording:
            statusText = "Recording";
            break;
        case LooperEngine::LooperState::Playing:
            statusText = "Playing";
            break;
        case LooperEngine::LooperState::Overdubbing:
            statusText = "Overdubbing";
            break;
        case LooperEngine::LooperState::ContinuousReverse:
            statusText = "Continuous Reverse";
            break;
        case LooperEngine::LooperState::BufferFilled:
            statusText = "Buffer Filled";
            break;
        default:
            break;
    }
    
    // Add mode info
    if (loopMode == LooperEngine::LoopMode::Reverse)
        statusText += " [Reverse]";

    if (once == LooperEngine::OnceMode::On)
        statusText += " [Once]";
    
    if (stack == LooperEngine::StackMode::On)
        statusText += " [Stack]";

    if (speed == LooperEngine::SpeedMode::Half)
        statusText += " [1/2 Speed]";

    if (thru == LooperEngine::ThruMuteState::On)
        statusText += " [Thru Mute]";
    
    statusLabel.setText(statusText, juce::dontSendNotification);
}
void BoomerangAudioProcessorEditor::showSettingsMenu()
{
    juce::PopupMenu menu;
    
    menu.addItem(1, "Show Button Overlays", true, showButtonOverlays);
    menu.addItem(2, "Show Footer Bar",      true, showFooterBar);

    // Input Source submenu (issue #69) - item IDs start at inputSourceMenuBase
    auto* sourceParam = audioProcessor.getAPVTS().getParameter(ParameterIDs::inputSource);
    auto  current     = static_cast<int>(audioProcessor.getAPVTS().getRawParameterValue(ParameterIDs::inputSource)->load());
    juce::PopupMenu sourceMenu;
    for (int i = 0; i < InputSource::names.size(); ++i)
        sourceMenu.addItem(inputSourceMenuBase + i, InputSource::names[i], true, i == current);

    juce::PopupMenu skinMenu;
    for (int i = 0; i < Skins::count(); ++i)
        skinMenu.addItem(skinMenuBase + i, Skins::get(i).name, true, i == skinIndex);

    menu.addSeparator();
    menu.addSubMenu("Skin", skinMenu);
    menu.addItem(3, "Extended Features", true, audioProcessor.getExtendedFeatures());
    menu.addSubMenu("Input Source", sourceMenu);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settingsButton),
        [this, sourceParam](int result) {
            if (result >= skinMenuBase)
            {
                // Saved with the session, so the editor reopens in the same skin
                audioProcessor.getAPVTS().state.setProperty(StateIDs::skin, result - skinMenuBase, nullptr);
                setSkin(result - skinMenuBase);
                return;
            }

            if (result >= inputSourceMenuBase && sourceParam != nullptr)
            {
                sourceParam->beginChangeGesture();
                sourceParam->setValueNotifyingHost(sourceParam->convertTo0to1(static_cast<float>(result - inputSourceMenuBase)));
                sourceParam->endChangeGesture();
                return;
            }

            switch (result)
            {
                case 1:
                    showButtonOverlays = !showButtonOverlays;
                    repaint();
                    break;
                case 2:
                {
                    showFooterBar = !showFooterBar;
                    
                    // Update aspect ratio constraint and resize window
                    int currentWidth = getWidth();
                    if (showFooterBar)
                    {
                        // Footer visible: 700x240 aspect ratio
                        getConstrainer()->setFixedAspectRatio(700.0 / 240.0);
                        setResizeLimits(350, 120, 1400, 480);
                        int newHeight = static_cast<int>(currentWidth * (240.0 / 700.0));
                        setSize(currentWidth, newHeight);
                    }
                    else
                    {
                        // Footer hidden: 700x200 aspect ratio (image only)
                        getConstrainer()->setFixedAspectRatio(700.0 / 200.0);
                        setResizeLimits(350, 100, 1400, 400);
                        int newHeight = static_cast<int>(currentWidth * (200.0 / 700.0));
                        setSize(currentWidth, newHeight);
                    }
                    break;
                }
                case 3:
                    audioProcessor.setExtendedFeatures(!audioProcessor.getExtendedFeatures());
                    break;
                default:
                    break;
            }
        });
}