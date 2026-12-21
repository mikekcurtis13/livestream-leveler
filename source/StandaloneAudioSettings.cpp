#include "StandaloneAudioSettings.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

namespace mkc
{
namespace
{
constexpr int kItemH = 24;
constexpr int kGap = 6;
constexpr int kPairListMaxH = 100;
constexpr const char* kMonoIOKey = "monoIO";

// Apply an operator-initiated setup change. JUCE sends no change message for
// an unchanged setup or a failed open, so raising OperatorDeviceIntent in
// either case would leave it set and the lock would adopt the next automatic
// OS fallback as if the operator had chosen it. Raise only for a real change;
// drop the flag again if the change failed.
juce::String applyOperatorSetup (juce::AudioDeviceManager& deviceManager,
                                 const juce::AudioDeviceManager::AudioDeviceSetup& setup)
{
    if (setup != deviceManager.getAudioDeviceSetup())
        OperatorDeviceIntent::raise();
    const auto error = deviceManager.setAudioDeviceSetup (setup, true);
    if (error.isNotEmpty())
        OperatorDeviceIntent::clear();
    return error;
}

juce::BigInteger firstBitOnly (juce::BigInteger bits)
{
    const int first = bits.findNextSetBit (0);
    juce::BigInteger one;
    one.setBit (first >= 0 ? first : 0);
    return one;
}

juce::BigInteger pairFromFirstBit (juce::BigInteger bits, int numDeviceChans)
{
    const int first = bits.findNextSetBit (0);
    const int a = first >= 0 ? first : 0;
    const int b = (a % 2 == 0) ? a + 1 : a - 1;
    juce::BigInteger pair;
    pair.setBit (a);
    if (b >= 0 && b < juce::jmax (1, numDeviceChans))
        pair.setBit (b);
    return pair;
}

int numDeviceChannels (juce::AudioIODevice* device, bool isInput)
{
    if (device == nullptr)
        return 0;
    return isInput ? device->getInputChannelNames().size()
                   : device->getOutputChannelNames().size();
}

int countValidBits (juce::BigInteger bits, int numDeviceChans)
{
    int n = 0;
    for (int i = bits.findNextSetBit (0); i >= 0 && i < numDeviceChans; i = bits.findNextSetBit (i + 1))
        ++n;
    return n;
}

int firstValidBit (juce::BigInteger bits, int numDeviceChans)
{
    const int i = bits.findNextSetBit (0);
    return (i >= 0 && i < numDeviceChans) ? i : 0;
}

// True when `bits` was rewritten to agree with `mono`. Only bits the device
// actually has count — a stale mask from a different interface (e.g. a lone
// bit 10 on a 10-input device) is not a valid mono channel or stereo pair.
bool reconcileSide (juce::BigInteger& bits, bool mono, int numDeviceChans)
{
    if (numDeviceChans <= 0)
        return false;

    const int set  = bits.countNumberOfSetBits();
    const int valid = countValidBits (bits, numDeviceChans);

    if (mono)
    {
        if (valid == 1 || (valid == 0 && set == 0))
            return false;

        juce::BigInteger one;
        one.setBit (valid > 0 ? firstValidBit (bits, numDeviceChans) : 0);
        bits = one;
        return true;
    }

    if (valid >= 2)
        return false;

    juce::BigInteger pair;
    pair.setBit (0);
    if (numDeviceChans >= 2)
        pair.setBit (1);
    bits = pair;
    return true;
}

juce::String pairName (const juce::String& a, const juce::String& b)
{
    juce::String common;
    for (int j = 0; j < a.length(); ++j)
        if (a.substring (0, j).equalsIgnoreCase (b.substring (0, j)))
            common = a.substring (0, j);

    while (common.isNotEmpty() && ! juce::CharacterFunctions::isWhitespace (common.getLastCharacter()))
        common = common.dropLastCharacters (1);

    return a.trim() + " + " + b.substring (common.length()).trim();
}

class PairTickList final : public juce::ListBox,
                           private juce::ListBoxModel
{
public:
    PairTickList (juce::AudioDeviceManager& dm, bool isInput)
        : juce::ListBox ({}, nullptr), deviceManager (dm), input (isInput)
    {
        setModel (this);
        setOutlineThickness (1);
        setRowHeight (22);
        refresh();
    }

    void refresh()
    {
        items.clear();
        if (auto* device = deviceManager.getCurrentAudioDevice())
        {
            const auto names = input ? device->getInputChannelNames()
                                     : device->getOutputChannelNames();
            for (int i = 0; i < names.size(); i += 2)
            {
                if (i + 1 >= names.size())
                    items.add (names[i].trim());
                else
                    items.add (pairName (names[i], names[i + 1]));
            }
        }
        updateContent();
        repaint();
    }

    int getBestHeight() const
    {
        return getRowHeight() * juce::jlimit (2, juce::jmax (2, kPairListMaxH / getRowHeight()),
                                              items.size())
               + getOutlineThickness() * 2;
    }

    int getNumRows() override { return items.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool) override
    {
        if (! juce::isPositiveAndBelow (row, items.size()))
            return;

        g.fillAll (findColour (juce::ListBox::backgroundColourId));
        const auto setup = deviceManager.getAudioDeviceSetup();
        const auto& bits = input ? setup.inputChannels : setup.outputChannels;
        const bool on = bits[row * 2] || bits[row * 2 + 1];
        const float tick = (float) height * 0.75f;
        const int x = getRowHeight();
        getLookAndFeel().drawTickBox (g, *this,
                                      (float) x - tick, ((float) height - tick) * 0.5f,
                                      tick, tick, on, true, true, false);
        g.setColour (findColour (juce::ListBox::textColourId)
                         .withMultipliedAlpha (on ? 1.0f : 0.55f));
        g.setFont ((float) height * 0.6f);
        g.drawText (items[row], x + 5, 0, width - x - 5, height,
                    juce::Justification::centredLeft, true);
    }

    void listBoxItemClicked (int row, const juce::MouseEvent&) override
    {
        selectRow (row);
        flipRow (row);
    }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override { flipRow (row); }
    void returnKeyPressed (int row) override { flipRow (row); }

private:
    void flipRow (int row)
    {
        if (! juce::isPositiveAndBelow (row, items.size()))
            return;

        auto setup = deviceManager.getAudioDeviceSetup();
        auto& bits = input ? setup.inputChannels : setup.outputChannels;
        if (input)
            setup.useDefaultInputChannels = false;
        else
            setup.useDefaultOutputChannels = false;

        bits.clear();
        bits.setBit (row * 2);
        if (auto* device = deviceManager.getCurrentAudioDevice())
        {
            const int n = input ? device->getInputChannelNames().size()
                                : device->getOutputChannelNames().size();
            if (row * 2 + 1 < n)
                bits.setBit (row * 2 + 1);
        }
        applyOperatorSetup (deviceManager, setup);
    }

    juce::AudioDeviceManager& deviceManager;
    bool input;
    juce::StringArray items;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PairTickList)
};

class StandaloneAudioSettingsPanel final : public juce::Component,
                                           private juce::ChangeListener
{
public:
    StandaloneAudioSettingsPanel (juce::StandalonePluginHolder& holderIn)
        : holder (holderIn), deviceManager (holderIn.deviceManager)
    {
        setOpaque (true);
        setComponentID ("livestream-leveler-audio-settings");

        if (auto* props = holder.settings.get())
            mono = props->getBoolValue (kMonoIOKey, false);

        muteButton.setButtonText ("Mute audio input");
        muteButton.setClickingTogglesState (true);
        muteButton.getToggleStateValue().referTo (holder.shouldMuteInput);
        muteLabel.setText ("Feedback Loop:", juce::dontSendNotification);
        muteLabel.setJustificationType (juce::Justification::centredRight);
        muteLabel.attachToComponent (&muteButton, true);

        deviceTypeLabel.setText ("Audio device type:", juce::dontSendNotification);
        deviceTypeLabel.setJustificationType (juce::Justification::centredRight);
        deviceTypeLabel.attachToComponent (&deviceTypeBox, true);
        deviceTypeBox.onChange = [this] { changeDeviceType(); };

        monoButton.setButtonText ("Mono");
        monoButton.setClickingTogglesState (true);
        monoButton.setToggleState (mono, juce::dontSendNotification);
        monoButton.onClick = [this] { setMono (monoButton.getToggleState()); };
        monoLabel.setText ("Channel mode:", juce::dontSendNotification);
        monoLabel.setJustificationType (juce::Justification::centredRight);
        monoLabel.attachToComponent (&monoButton, true);

        inputLabel.setText ("Input:", juce::dontSendNotification);
        inputLabel.setJustificationType (juce::Justification::centredRight);
        inputLabel.attachToComponent (&inputDeviceBox, true);
        inputDeviceBox.onChange = [this] { changeDevice (true); };

        outputLabel.setText ("Output:", juce::dontSendNotification);
        outputLabel.setJustificationType (juce::Justification::centredRight);
        outputLabel.attachToComponent (&outputDeviceBox, true);
        outputDeviceBox.onChange = [this] { changeDevice (false); };

        testButton.setButtonText ("Test");
        testButton.onClick = [this] { deviceManager.playTestSound(); };

        controlPanelButton.setButtonText ("Control Panel");
        controlPanelButton.setTooltip ("Opens the audio driver's own control panel");
        controlPanelButton.onClick = [this] { openControlPanel(); };

        resetDeviceButton.setButtonText ("Reset Device");
        resetDeviceButton.setTooltip ("Closes and reopens the audio interface — useful after Control Panel changes or reconnecting an ASIO device");
        resetDeviceButton.onClick = [this] { resetDevice(); };

        inputChanLabel.setText ("Input channel:", juce::dontSendNotification);
        inputChanLabel.setJustificationType (juce::Justification::centredRight);
        inputChanLabel.attachToComponent (&inputChanBox, true);
        inputChanBox.onChange = [this] { applyMonoChannel (true); };

        outputChanLabel.setText ("Output channel:", juce::dontSendNotification);
        outputChanLabel.setJustificationType (juce::Justification::centredRight);
        outputChanLabel.attachToComponent (&outputChanBox, true);
        outputChanBox.onChange = [this] { applyMonoChannel (false); };

        inputPairLabel.setText ("Active input channels:", juce::dontSendNotification);
        inputPairLabel.setJustificationType (juce::Justification::centredRight);
        outputPairLabel.setText ("Active output channels:", juce::dontSendNotification);
        outputPairLabel.setJustificationType (juce::Justification::centredRight);

        rateLabel.setText ("Sample rate:", juce::dontSendNotification);
        rateLabel.setJustificationType (juce::Justification::centredRight);
        rateLabel.attachToComponent (&rateBox, true);
        rateBox.onChange = [this] { applyRateOrBuffer (true); };

        bufferLabel.setText ("Audio buffer size:", juce::dontSendNotification);
        bufferLabel.setJustificationType (juce::Justification::centredRight);
        bufferLabel.attachToComponent (&bufferBox, true);
        bufferBox.onChange = [this] { applyRateOrBuffer (false); };

        addAndMakeVisible (muteButton);
        addChildComponent (deviceTypeBox);
        addAndMakeVisible (monoButton);
        addAndMakeVisible (inputDeviceBox);
        addAndMakeVisible (outputDeviceBox);
        addAndMakeVisible (testButton);
        addChildComponent (controlPanelButton);
        addChildComponent (resetDeviceButton);
        addAndMakeVisible (inputChanBox);
        addAndMakeVisible (outputChanBox);
        addAndMakeVisible (rateBox);
        addAndMakeVisible (bufferBox);

        if (holder.getProcessorHasPotentialFeedbackLoop())
            addAndMakeVisible (muteLabel);

        addChildComponent (deviceTypeLabel);
        addAndMakeVisible (monoLabel);
        addAndMakeVisible (inputLabel);
        addAndMakeVisible (outputLabel);
        addAndMakeVisible (inputChanLabel);
        addAndMakeVisible (outputChanLabel);
        addAndMakeVisible (inputPairLabel);
        addAndMakeVisible (outputPairLabel);
        addAndMakeVisible (rateLabel);
        addAndMakeVisible (bufferLabel);

        inputPairs = std::make_unique<PairTickList> (deviceManager, true);
        outputPairs = std::make_unique<PairTickList> (deviceManager, false);
        addAndMakeVisible (*inputPairs);
        addAndMakeVisible (*outputPairs);

        // Scan the active backend once on panel open (matching JUCE's stock
        // AudioDeviceSettingsPanel) so newly connected interfaces appear immediately.
        if (auto* type = deviceManager.getCurrentDeviceTypeObject())
            type->scanForDevices();

        deviceManager.addChangeListener (this);
        refreshFromDevice();
        setSize (520, contentHeight());
        placeControls();
    }

    ~StandaloneAudioSettingsPanel() override
    {
        deviceManager.removeChangeListener (this);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (getLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId));
    }

    void resized() override { placeControls(); }

private:
    bool hasMultipleDeviceTypes() const
    {
        return deviceManager.getAvailableDeviceTypes().size() > 1;
    }

    bool isSeparateIO() const
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        return type == nullptr || type->hasSeparateInputsAndOutputs();
    }

    bool showControlPanelBtn() const
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        return device != nullptr && device->hasControlPanel();
    }

    bool showResetBtn() const
    {
        if (showControlPanelBtn())
            return true;

        // Also offer Reset Device when a named device is selected but currently
        // closed (e.g. an ASIO interface unplugged and plugged back in — Windows
        // ASIO registry enumeration does not fire hot-plug notifications, and
        // re-clicking the already-selected ComboBox item does not fire onChange).
        if (deviceManager.getCurrentAudioDevice() == nullptr)
        {
            const auto setup = deviceManager.getAudioDeviceSetup();
            return setup.inputDeviceName.isNotEmpty() || setup.outputDeviceName.isNotEmpty();
        }
        return false;
    }

    void changeDeviceType()
    {
        if (applying)
            return;

        const auto& types = deviceManager.getAvailableDeviceTypes();
        const int idx = deviceTypeBox.getSelectedId() - 1;
        if (! juce::isPositiveAndBelow (idx, types.size()))
            return;

        auto* targetType = types.getUnchecked (idx);
        const auto typeName = targetType->getTypeName();
        if (typeName == deviceManager.getCurrentAudioDeviceType())
            return;

        applying = true;
        targetType->scanForDevices();
        OperatorDeviceIntent::raise();
        deviceManager.setCurrentAudioDeviceType (typeName, true);
        if (deviceManager.getCurrentAudioDeviceType() != typeName)
        {
            OperatorDeviceIntent::clear();
            applying = false;
            refreshFromDevice();
            return;
        }
        applying = false;

        if (deviceManager.getCurrentAudioDevice() != nullptr)
            enforceModeAfterDeviceChange (true);
        else
            refreshFromDevice();
    }

    void openControlPanel()
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr || ! device->hasControlPanel())
            return;

        juce::Component::SafePointer<StandaloneAudioSettingsPanel> safeThis (this);

        bool needsRestart = false;
        {
            // Mirror JUCE's AudioDeviceSettingsPanel: keep a desktop modal
            // component active while the native Win32 ASIO panel runs.
            juce::Component modalWindow;
            modalWindow.setOpaque (true);
            modalWindow.addToDesktop (0);
            modalWindow.enterModalState();
            needsRestart = device->showControlPanel();
        }

        if (safeThis == nullptr)
            return;

        if (needsRestart)
        {
            auto setup = safeThis->deviceManager.getAudioDeviceSetup();
            if (setup.inputDeviceName.isNotEmpty() || setup.outputDeviceName.isNotEmpty())
            {
                // Leave rate and buffer size unset so JUCE picks the driver's
                // new sample rate and preferred buffer size from Control Panel,
                // and persist via treatAsChosenDevice=true. Do NOT raise
                // OperatorDeviceIntent: device identity and channel masks did
                // not change, so StandaloneDeviceLock holds (updating rate/buffer)
                // on success and stays/goes REMOVED on failure without leaking intent.
                setup.sampleRate = 0.0;
                setup.bufferSize = 0;

                safeThis->applying = true;
                safeThis->deviceManager.closeAudioDevice();
                const auto error = safeThis->deviceManager.setAudioDeviceSetup (setup, true);
                safeThis->deviceManager.sendChangeMessage();
                safeThis->applying = false;

                if (error.isNotEmpty())
                    juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                            "Audio device", error);
            }

            if (auto* top = safeThis->getTopLevelComponent())
                top->toFront (true);

            safeThis->refreshFromDevice();
        }
    }

    void resetDevice()
    {
        auto setup = deviceManager.getAudioDeviceSetup();
        if (setup.inputDeviceName.isEmpty() && setup.outputDeviceName.isEmpty())
            return;

        // Do NOT raise OperatorDeviceIntent: reopening the same setup must never
        // adopt a failed/empty state or leave stale intent armed if no setup
        // change fires. Sending an explicit change message guarantees the lock
        // re-evaluates once (clearing REMOVED on success, holding REMOVED on failure).
        applying = true;
        if (auto* type = deviceManager.getCurrentDeviceTypeObject())
            type->scanForDevices();
        deviceManager.closeAudioDevice();
        const auto error = deviceManager.setAudioDeviceSetup (setup, false);
        deviceManager.sendChangeMessage();
        applying = false;

        if (error.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                    "Audio device", error);
        refreshFromDevice();
    }

    void setMono (bool shouldBeMono)
    {
        if (mono == shouldBeMono)
            return;

        mono = shouldBeMono;
        if (auto* props = holder.settings.get())
            props->setValue (kMonoIOKey, mono);

        applying = true;
        auto setup = deviceManager.getAudioDeviceSetup();
        auto* device = deviceManager.getCurrentAudioDevice();
        setup.useDefaultInputChannels = false;
        setup.useDefaultOutputChannels = false;
        if (mono)
        {
            setup.inputChannels  = firstBitOnly (setup.inputChannels);
            setup.outputChannels = firstBitOnly (setup.outputChannels);
        }
        else
        {
            setup.inputChannels  = pairFromFirstBit (setup.inputChannels,
                                                     numDeviceChannels (device, true));
            setup.outputChannels = pairFromFirstBit (setup.outputChannels,
                                                     numDeviceChannels (device, false));
        }
        applyOperatorSetup (deviceManager, setup);
        applying = false;
        refreshFromDevice();
        setSize (520, contentHeight());
        placeControls();
    }

    void changeDevice (bool isInput)
    {
        if (applying)
            return;

        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr)
            return;

        applying = true;
        auto setup = deviceManager.getAudioDeviceSetup();
        auto& box = isInput ? inputDeviceBox : outputDeviceBox;
        const int idx = box.getSelectedId() - 1;
        const auto names = type->getDeviceNames (isInput);
        const juce::String name = juce::isPositiveAndBelow (idx, names.size()) ? names[idx]
                                                                               : juce::String{};
        if (isInput)
        {
            setup.inputDeviceName = name;
            setup.useDefaultInputChannels = true;
        }
        else
        {
            setup.outputDeviceName = name;
            setup.useDefaultOutputChannels = true;
        }

        if (type != nullptr && ! type->hasSeparateInputsAndOutputs())
        {
            // Shared input/output device type (e.g. ASIO): there is only
            // one physical device, so whichever dropdown the operator
            // changed must drive BOTH names. Copying output -> input
            // unconditionally made the Input dropdown a no-op.
            setup.inputDeviceName = name;
            setup.outputDeviceName = name;
            setup.useDefaultInputChannels = true;
            setup.useDefaultOutputChannels = true;
        }

        const auto error = applyOperatorSetup (deviceManager, setup);
        applying = false;
        if (error.isNotEmpty())
        {
            juce::AlertWindow::showMessageBoxAsync (juce::AlertWindow::WarningIcon,
                                                    "Audio device", error);
            refreshFromDevice();
            return;
        }
        if (deviceManager.getCurrentAudioDevice() != nullptr)
            enforceModeAfterDeviceChange (true);
        else
            refreshFromDevice();
    }

    void enforceModeAfterDeviceChange (bool preservePriorIntent = false)
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr)
        {
            refreshFromDevice();
            return;
        }

        auto setup = deviceManager.getAudioDeviceSetup();
        const bool inChanged  = reconcileSide (setup.inputChannels,  mono, numDeviceChannels (device, true));
        const bool outChanged = reconcileSide (setup.outputChannels, mono, numDeviceChannels (device, false));

        if (inChanged || outChanged)
        {
            applying = true;
            if (inChanged)
                setup.useDefaultInputChannels = false;
            if (outChanged)
                setup.useDefaultOutputChannels = false;

            if (preservePriorIntent)
            {
                // The parent changeDevice/changeDeviceType call already queued an
                // async ChangeBroadcaster update for a real operator switch. Keep
                // OperatorDeviceIntent raised even if this secondary mask adjustment
                // fails so the lock never bounces the operator back.
                OperatorDeviceIntent::raise();
                deviceManager.setAudioDeviceSetup (setup, true);
                OperatorDeviceIntent::raise();
            }
            else
            {
                applyOperatorSetup (deviceManager, setup);
            }
            applying = false;
        }

        refreshFromDevice();
    }

    void applyMonoChannel (bool isInput)
    {
        if (applying || ! mono)
            return;

        auto& box = isInput ? inputChanBox : outputChanBox;
        const int ch = box.getSelectedId() - 1;
        const int numChans = numDeviceChannels (deviceManager.getCurrentAudioDevice(), isInput);
        if (ch < 0 || ch >= numChans)
        {
            if (numChans > 0)
            {
                applying = true;
                fillMonoChannelBox (box, isInput);
                applying = false;
            }
            return;
        }

        applying = true;
        auto setup = deviceManager.getAudioDeviceSetup();
        juce::BigInteger one;
        one.setBit (ch);
        if (isInput)
        {
            setup.inputChannels = one;
            setup.useDefaultInputChannels = false;
        }
        else
        {
            setup.outputChannels = one;
            setup.useDefaultOutputChannels = false;
        }
        applyOperatorSetup (deviceManager, setup);
        applying = false;
    }

    void applyRateOrBuffer (bool isRate)
    {
        if (applying)
            return;

        applying = true;
        auto setup = deviceManager.getAudioDeviceSetup();
        if (isRate)
        {
            if (rateBox.getSelectedId() > 0)
                setup.sampleRate = (double) rateBox.getSelectedId();
        }
        else if (bufferBox.getSelectedId() > 0)
        {
            setup.bufferSize = bufferBox.getSelectedId();
        }
        applyOperatorSetup (deviceManager, setup);
        applying = false;
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        if (! applying)
            refreshFromDevice();
    }

    void refreshFromDevice()
    {
        applying = true;
        fillDeviceTypeBox();
        outputLabel.setText (isSeparateIO() ? "Output:" : "Device:", juce::dontSendNotification);
        fillDeviceBox (inputDeviceBox, true);
        fillDeviceBox (outputDeviceBox, false);
        testButton.setEnabled (deviceManager.getCurrentAudioDevice() != nullptr);
        fillRateAndBuffer();
        fillMonoChannelBox (inputChanBox, true);
        fillMonoChannelBox (outputChanBox, false);
        if (inputPairs != nullptr)
            inputPairs->refresh();
        if (outputPairs != nullptr)
            outputPairs->refresh();
        applying = false;
        const int h = contentHeight();
        if (getWidth() > 0 && getHeight() != h)
            setSize (getWidth(), h);
        else if (getWidth() > 0)
            placeControls();
    }

    void fillDeviceTypeBox()
    {
        deviceTypeBox.clear (juce::dontSendNotification);
        const auto& types = deviceManager.getAvailableDeviceTypes();
        if (types.size() <= 1)
            return;

        const auto currentType = deviceManager.getCurrentAudioDeviceType();
        int selectedId = 0;
        for (int i = 0; i < types.size(); ++i)
        {
            const auto name = types.getUnchecked (i)->getTypeName();
            deviceTypeBox.addItem (name, i + 1);
            if (name == currentType)
                selectedId = i + 1;
        }
        deviceTypeBox.setSelectedId (selectedId, juce::dontSendNotification);
    }

    void fillDeviceBox (juce::ComboBox& box, bool isInput)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        box.clear (juce::dontSendNotification);
        if (type == nullptr)
        {
            box.setTextWhenNothingSelected ("(no devices found)");
            return;
        }

        const auto names = type->getDeviceNames (isInput);
        box.setTextWhenNothingSelected (names.isEmpty() ? "(no devices found)" : "(none)");
        for (int i = 0; i < names.size(); ++i)
            box.addItem (names[i], i + 1);

        const auto setup = deviceManager.getAudioDeviceSetup();
        const auto current = isInput ? setup.inputDeviceName : setup.outputDeviceName;
        const int idx = names.indexOf (current);
        box.setSelectedId (idx >= 0 ? idx + 1 : 0, juce::dontSendNotification);
    }

    void fillMonoChannelBox (juce::ComboBox& box, bool isInput)
    {
        box.clear (juce::dontSendNotification);
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr)
            return;

        const auto names = isInput ? device->getInputChannelNames()
                                   : device->getOutputChannelNames();
        for (int i = 0; i < names.size(); ++i)
            box.addItem (names[i], i + 1);

        const auto setup = deviceManager.getAudioDeviceSetup();
        const auto& bits = isInput ? setup.inputChannels : setup.outputChannels;
        const int first = bits.findNextSetBit (0);
        const int validIdx = (first >= 0 && first < names.size()) ? first : 0;
        box.setSelectedId (names.isEmpty() ? 0 : validIdx + 1, juce::dontSendNotification);
    }

    void fillRateAndBuffer()
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        rateBox.clear (juce::dontSendNotification);
        bufferBox.clear (juce::dontSendNotification);
        if (device == nullptr)
            return;

        for (auto rate : device->getAvailableSampleRates())
        {
            const int intRate = juce::roundToInt (rate);
            rateBox.addItem (juce::String (intRate) + " Hz", intRate);
        }
        rateBox.setSelectedId (juce::roundToInt (device->getCurrentSampleRate()),
                               juce::dontSendNotification);

        const double currentRate = device->getCurrentSampleRate() > 0.0
                                       ? device->getCurrentSampleRate() : 48000.0;
        for (auto bs : device->getAvailableBufferSizes())
            bufferBox.addItem (juce::String (bs) + " samples ("
                                   + juce::String (bs * 1000.0 / currentRate, 1) + " ms)",
                               bs);
        bufferBox.setSelectedId (device->getCurrentBufferSizeSamples(),
                                 juce::dontSendNotification);
    }

    int contentHeight() const
    {
        int y = 12;
        auto add = [&] (int h) { y += h + kGap; };

        if (holder.getProcessorHasPotentialFeedbackLoop())
            add (kItemH);

        if (hasMultipleDeviceTypes())
            add (kItemH);

        add (kItemH); // mono

        const bool separateIO = isSeparateIO();
        const bool showActions = showControlPanelBtn() || showResetBtn();

        if (separateIO)
        {
            add (kItemH); // input device
            if (mono)
                add (kItemH);
            else
                add (inputPairs != nullptr ? inputPairs->getBestHeight() : kItemH * 2);

            add (kItemH); // output device
            if (showActions)
                add (kItemH);
            if (mono)
                add (kItemH);
            else
                add (outputPairs != nullptr ? outputPairs->getBestHeight() : kItemH * 2);
        }
        else
        {
            add (kItemH); // shared device (e.g. ASIO)
            if (showActions)
                add (kItemH);
            if (mono)
                add (kItemH);
            else
                add (inputPairs != nullptr ? inputPairs->getBestHeight() : kItemH * 2);
            if (mono)
                add (kItemH);
            else
                add (outputPairs != nullptr ? outputPairs->getBestHeight() : kItemH * 2);
        }

        y += kGap;
        add (kItemH); // rate
        add (kItemH); // buffer
        return y + 12;
    }

    void placeControls()
    {
        auto r = getLocalBounds().reduced (12);
        const int labelCol = juce::roundToInt ((float) getWidth() * 0.35f);
        auto controls = r.withTrimmedLeft (labelCol - 12);

        auto placeRow = [&] (juce::Component& c, int height = kItemH)
        {
            c.setBounds (controls.removeFromTop (height));
            controls.removeFromTop (kGap);
        };

        auto placeOutputRow = [&]
        {
            auto outRow = controls.removeFromTop (kItemH);
            testButton.changeWidthToFitText (kItemH);
            testButton.setBounds (outRow.removeFromRight (testButton.getWidth()));
            outRow.removeFromRight (kGap);
            outputDeviceBox.setBounds (outRow);
            controls.removeFromTop (kGap);
        };

        const bool showCP = showControlPanelBtn();
        const bool showReset = showResetBtn();
        const bool showActions = showCP || showReset;
        controlPanelButton.setVisible (showCP);
        resetDeviceButton.setVisible (showReset);

        auto placeActionsRow = [&]
        {
            if (! showActions)
            {
                controlPanelButton.setBounds ({});
                resetDeviceButton.setBounds ({});
                return;
            }
            auto actRow = controls.removeFromTop (kItemH);
            if (showCP)
            {
                controlPanelButton.changeWidthToFitText (kItemH);
                controlPanelButton.setBounds (actRow.removeFromLeft (controlPanelButton.getWidth()));
                if (showReset)
                    actRow.removeFromLeft (kGap);
            }
            else
            {
                controlPanelButton.setBounds ({});
            }
            if (showReset)
            {
                resetDeviceButton.changeWidthToFitText (kItemH);
                resetDeviceButton.setBounds (actRow.removeFromLeft (resetDeviceButton.getWidth()));
            }
            else
            {
                resetDeviceButton.setBounds ({});
            }
            controls.removeFromTop (kGap);
        };

        if (holder.getProcessorHasPotentialFeedbackLoop())
            placeRow (muteButton);
        else
            muteButton.setBounds ({});

        const bool multiType = hasMultipleDeviceTypes();
        deviceTypeBox.setVisible (multiType);
        deviceTypeLabel.setVisible (multiType);
        if (multiType)
            placeRow (deviceTypeBox);
        else
            deviceTypeBox.setBounds ({});

        placeRow (monoButton);

        const bool separateIO = isSeparateIO();
        inputDeviceBox.setVisible (separateIO);
        inputLabel.setVisible (separateIO);

        const bool showMonoPickers = mono;
        inputChanBox.setVisible (showMonoPickers);
        outputChanBox.setVisible (showMonoPickers);
        inputChanLabel.setVisible (showMonoPickers);
        outputChanLabel.setVisible (showMonoPickers);
        inputPairs->setVisible (! showMonoPickers);
        outputPairs->setVisible (! showMonoPickers);
        inputPairLabel.setVisible (! showMonoPickers);
        outputPairLabel.setVisible (! showMonoPickers);

        auto placeInputChannels = [&]
        {
            if (showMonoPickers)
                placeRow (inputChanBox);
            else
            {
                const int h = inputPairs->getBestHeight();
                inputPairs->setBounds (controls.removeFromTop (h));
                inputPairLabel.setBounds (12, inputPairs->getBounds().getCentreY() - kItemH / 2,
                                          labelCol - 24, kItemH);
                controls.removeFromTop (kGap);
            }
        };

        auto placeOutputChannels = [&]
        {
            if (showMonoPickers)
                placeRow (outputChanBox);
            else
            {
                const int h = outputPairs->getBestHeight();
                outputPairs->setBounds (controls.removeFromTop (h));
                outputPairLabel.setBounds (12, outputPairs->getBounds().getCentreY() - kItemH / 2,
                                           labelCol - 24, kItemH);
                controls.removeFromTop (kGap);
            }
        };

        if (separateIO)
        {
            placeRow (inputDeviceBox);
            placeInputChannels();
            placeOutputRow();
            placeActionsRow();
            placeOutputChannels();
        }
        else
        {
            inputDeviceBox.setBounds ({});
            placeOutputRow();
            placeActionsRow();
            placeInputChannels();
            placeOutputChannels();
        }

        controls.removeFromTop (kGap);
        placeRow (rateBox);
        placeRow (bufferBox);
    }

    juce::StandalonePluginHolder& holder;
    juce::AudioDeviceManager& deviceManager;
    bool mono = false;
    bool applying = false;

    juce::Label muteLabel, deviceTypeLabel, monoLabel, inputLabel, outputLabel;
    juce::Label inputChanLabel, outputChanLabel, inputPairLabel, outputPairLabel;
    juce::Label rateLabel, bufferLabel;
    juce::ToggleButton muteButton, monoButton;
    juce::ComboBox deviceTypeBox, inputDeviceBox, outputDeviceBox, inputChanBox, outputChanBox;
    juce::ComboBox rateBox, bufferBox;
    juce::TextButton testButton, controlPanelButton, resetDeviceButton;
    std::unique_ptr<PairTickList> inputPairs, outputPairs;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StandaloneAudioSettingsPanel)
};
} // namespace

std::atomic<bool> mkc::OperatorDeviceIntent::flag { false };

bool loadSavedStandaloneSetup (juce::StandalonePluginHolder& holder,
                               juce::AudioDeviceManager::AudioDeviceSetup& out)
{
    auto* props = holder.settings.get();
    if (props == nullptr)
        return false;

    auto xml = props->getXmlValue ("audioSetup");
    if (xml == nullptr || ! xml->hasTagName ("DEVICESETUP"))
        return false;

    // Mirror JUCE's AudioDeviceManager::initialiseFromXML attribute names so
    // the pin matches exactly what the operator last saved.
    out = {};
    out.inputDeviceName  = xml->getStringAttribute ("audioInputDeviceName");
    out.outputDeviceName = xml->getStringAttribute ("audioOutputDeviceName");

    if (const auto shared = xml->getStringAttribute ("audioDeviceName"); shared.isNotEmpty())
    {
        out.inputDeviceName  = shared;
        out.outputDeviceName = shared;
    }

    out.bufferSize = xml->getIntAttribute ("audioDeviceBufferSize", out.bufferSize);
    out.sampleRate = xml->getDoubleAttribute ("audioDeviceRate", out.sampleRate);
    out.inputChannels .parseString (xml->getStringAttribute ("audioDeviceInChans",  "11"), 2);
    out.outputChannels.parseString (xml->getStringAttribute ("audioDeviceOutChans", "11"), 2);
    out.useDefaultInputChannels  = ! xml->hasAttribute ("audioDeviceInChans");
    out.useDefaultOutputChannels = ! xml->hasAttribute ("audioDeviceOutChans");
    return true;
}

void launchStandaloneAudioSettings (juce::StandalonePluginHolder& holder)
{
    juce::DialogWindow::LaunchOptions o;
    auto content = std::make_unique<StandaloneAudioSettingsPanel> (holder);
    o.content.setOwned (content.release());
    o.dialogTitle = "Audio/MIDI Settings";
    o.dialogBackgroundColour = o.content->getLookAndFeel()
                                   .findColour (juce::ResizableWindow::backgroundColourId);
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    o.launchAsync();
}

void reconcileStandaloneChannelMode (juce::StandalonePluginHolder& holder)
{
    bool mono = false;
    if (auto* props = holder.settings.get())
        mono = props->getBoolValue (kMonoIOKey, false);

    auto& deviceManager = holder.deviceManager;
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return;

    // Only sides with explicitly restored masks are touched — a default-channel
    // side is already the device's first channels and stays on the default flag.
    auto setup = deviceManager.getAudioDeviceSetup();
    bool changed = false;
    if (! setup.useDefaultInputChannels)
        changed = reconcileSide (setup.inputChannels, mono, numDeviceChannels (device, true)) || changed;
    if (! setup.useDefaultOutputChannels)
        changed = reconcileSide (setup.outputChannels, mono, numDeviceChannels (device, false)) || changed;

    if (changed)
        deviceManager.setAudioDeviceSetup (setup, true);
}
} // namespace mkc
