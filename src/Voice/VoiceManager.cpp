//
//  VoiceManager.mm
//
//  Created by Eric Kampman on 4/13/25.
//

#include "pm_midi.h"
#include "pm_addresses.h"
#include "VoiceManager.hpp"
#include <algorithm>

bool VoiceManager::loggingEnabled = false;

VoiceManager::VoiceManager(double sampleRate, uint32_t blockSize)
{
	moduleFactory = std::make_unique<ModuleFactory>(sampleRate, blockSize);
	initialize(sampleRate);
}

void VoiceManager::initialize(double sampleRate) {
//    LOG_VM("VoiceManager::initialize entrypoint");
    fadeOut.setSampleRate(sampleRate);
    referenceVoice = std::make_unique<Voice>(sampleRate);
	voices.reserve(MaxVoices);
	for (size_t i = 0; i < MaxVoices; ++i) {
		auto voice = std::make_unique<Voice>(sampleRate);
		voice->id = static_cast<uint32_t>(voiceIdCounter++);
		// Optional: attach oscillator/envelope here via ModuleFactory
		voices.push_back(std::move(voice));
	}
	initializeVoices(&pitchConverter);
}

void VoiceManager::initializeVoices(PitchConverter *pitchConverter)
{
    referenceVoice->initializeModules(moduleFactory.get(), pitchConverter, &sharedStateRegistry);
    buildDefaultPatch(*referenceVoice);
    
	for (auto& voice : voices) {
		voice->initializeModules(moduleFactory.get(), pitchConverter, &sharedStateRegistry);
		buildDefaultPatch(*voice);
	}
}

void VoiceManager::reset() {
    sustainPedalActive = false;
    pedalSustainedVoiceIDs.clear();
    allNotesOff();
    for (auto& voice : voices) {
        fadeOutVoice(*voice);
        voice->voiceStateManager.silence();   // also drops a note still waiting for a stolen voice
        voice->reset();
    }
    sharedStateRegistry.reset();   // soft reset: clears state, keeps objects alive
}

// This occurs at a bad time in initialization. I want to defer this until
// later, with default patches.
#define HAS_DEFAULT_PATCH   1
void VoiceManager::buildDefaultPatch(Voice& voice)
{
#if HAS_DEFAULT_PATCH
	// sinOsc1Address
	// combine1Address
	// finalAddress
    Module* pitchConverterModule = voice.getModule(pitchConverter1Address);
    Module* slewModule = voice.getModule(slew1Address);
    // Two oscillators: the Sine (master) and the IFS (slave, hard-synced to the sine).
    Module* sinOscModule = voice.getModule(sinOsc1Address);
    Module* ifsOscModule = voice.getModule(ifsOsc1Address);
    // IFSEnv is the active amplitude envelope. ADSR stays instantiated (module specs) but is
    // left unconnected here.
    Module* envModule = voice.getModule(ifsEnv1Address);
    // 24 dB/oct LPF after the osc mixer, before the VCA.
    Module* lpfModule = voice.getModule(lpf1Address);
    Module* sinLevelModule = voice.getModule(level1Address);  // scales the audible sine
    Module* oscMixModule = voice.getModule(combine2Address); // osc mixer (Add): sine + IFS
	Module* combineModule = voice.getModule(combine1Address);
	Module* finalModule = voice.getModule(finalAddress);

	// No real reason to have to do it in this order...
	//					 upstream    -> downstream   (downstream param)
    ++(finalModule->activeCount);
	voice.connectModules(combineModule, finalModule, finalInputAddress);
    // Osc mixer: (SinOsc → Level(sineLevel)) + (IFSOsc × ifsLevel) → LPF → VCA. The sine's audible
    // level is a Level stage, NOT its raw output, so the raw sine still drives IFS sync at level 0.
    voice.connectModules(sinOscModule, sinLevelModule, level1InputAddress);
    voice.connectModules(sinLevelModule, oscMixModule, combine2Input1Address);
    voice.connectModules(ifsOscModule, oscMixModule, combine2Input2Address);
    voice.connectModules(oscMixModule, lpfModule, lpf1InputAddress);
	voice.connectModules(lpfModule, combineModule, combine1Input1Address);
	voice.connectModules(envModule, combineModule, combine1Input2Address);
    // Velocity → loudness: the VCA's third factor. At the Velocity dropdown's Off it is a constant 1.
    voice.connectModules(voice.getModule(velocity1Address), combineModule, combine1Input3Address);
    // Both oscillators track the note pitch (via the shared Slew).
    voice.connectModules(slewModule, ifsOscModule, ifsOsc1PitchInputAddress);
    voice.connectModules(slewModule, sinOscModule, sinOsc1PitchInputAddress);
    voice.connectModules(pitchConverterModule, slewModule, slew1InputAddress);
    // Pitch bend (channel + MIDI 2.0 per-note) into both oscillators' SECOND pitch input, after the
    // glide rather than through it: a bend must track the controller, not the portamento time. The
    // oscillators' first pitch-mod inputs belong to the routing dropdowns. The LPF key tracking
    // follows the Slew only, so a bend does not move the cutoff.
    Module* pitchBendModule = voice.getModule(pitchBend1Address);
    voice.connectModules(pitchBendModule, ifsOscModule, ifsOsc1PitchMod2InputAddress);
    voice.connectModules(pitchBendModule, sinOscModule, sinOsc1PitchMod2InputAddress);
    voice.setParameter(sinOsc1PitchMod2LevelAddress, 1.0f);   // octaves in, octaves out
    // Hard sync: the (detuned) sine master drives the IFS osc's sync input; per-channel
    // zero-crossings reset the IFS phase, preserving the L/R detune.
    voice.connectModules(sinOscModule, ifsOscModule, ifsOsc1SyncInputAddress);
    // The osc mixer sums (rather than the default multiply).
    voice.setParameter(combine2TypeAddress, static_cast<float>(ParamItemCombineType_Add));
    // Key tracking: the same note-pitch signal feeds the LPF's 2nd freq-mod input; the Key Track
    // knob (LPFParamItemFreqModLevel2) scales how much the cutoff follows the note (1 = 1:1).
    voice.connectModules(slewModule, lpfModule, lpf1KeyTrackInputAddress);

    // CV mixer inputs: LFO1+Env1 → mixer 1, LFO2+Env2 → mixer 2. Env1 fans out (it also drives
    // the VCA). The mixers' outputs aren't patched to destinations yet, so nothing is pulled
    // through them and the mod sources stay dormant until the destination mod-inputs exist.
    Module* lfo1Module = voice.getModule(ifsLFO1Address);
    Module* lfo2Module = voice.getModule(ifsLFO2Address);
    Module* env2Module = voice.getModule(ifsEnv2Address);
    Module* cvMixer1Module = voice.getModule(cvMixer1Address);
    Module* cvMixer2Module = voice.getModule(cvMixer2Address);
    voice.connectModules(lfo1Module, cvMixer1Module, cvMixer1LFOInputAddress);
    voice.connectModules(envModule,  cvMixer1Module, cvMixer1EnvInputAddress);
    voice.connectModules(lfo2Module, cvMixer2Module, cvMixer2LFOInputAddress);
    voice.connectModules(env2Module, cvMixer2Module, cvMixer2EnvInputAddress);

    // The Pressure and Timbre sources have to keep receiving MIDI even while no dropdown selects them:
    // their activeCount is what gates MIDI dispatch (see Voice::handleMIDIMessage), and they would
    // otherwise miss the pressure and timbre a note was played with. Timbre is CC74 in Per Note mode:
    // per channel, overridden by MIDI 2.0 per-note controller #74 (and CLAP Brightness, which arrives
    // as it).
    ++(voice.getModule(channelPressure1Address)->activeCount);
    ++(voice.getModule(timbre1Address)->activeCount);
    voice.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindControlChangeConverter, ModuleInstance1, CCParamItemNumber),
                       float(kTimbreCC));
    voice.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindControlChangeConverter, ModuleInstance1, CCParamItemPerNote),
                       1.0f);
#else
    // do nothing
#endif
}

void VoiceManager::handleMIDIMessage(const pm::UmpMessage& message) {
	// Note on (and maybe off) require special handling, for
	// Voice allocation.
    if (VoiceManager::loggingEnabled) {
        std::string descStr = pm::toString(message);
        LOG_VM("VoiceManager::handleMIDIMessage %s ", descStr.c_str());
    }
    
    if (pm::isChannelMessage(message)) {
        uint32_t channel = uint32_t(voiceManagerParamByEnum(MIDIParamItemChannelFilterValue));
        if (channel) {
            channel -= 1;
            if (channel != message.channel) {
                return;
            }
        }
    }
    
    uint32_t group = uint32_t(voiceManagerParamByEnum(MIDIParamItemGroupFilterValue));
    if (group) {
        group -= 1;
        if (message.group != group) {
            return;
        }
    }
    
	if (message.messageType == pm::kUmpTypeChannelVoice2) {
		switch (message.status) {
		case pm::kStatusNoteOn:
			noteOn(message);
            return;
        case pm::kStatusNoteOff:
            noteOff(message);
            return;
        case pm::kStatusControlChange:
            // Intercept CC 64 (sustain pedal) for voice-lifecycle management.
            // Fall through so CCConverter modules also receive it.
            if (message.ccIndex == 64) {
                bool newState = message.ccData >= (UINT32_MAX / 2u + 1u);
                handleSustainPedalChange(newState);
            }
            // Channel mode messages: handled here, not passed on to the modules.
            if (message.ccIndex == 123) { allNotesOffOnChannel(message.group, message.channel); return; }
            if (message.ccIndex == 120) { allSoundOffOnChannel(message.group, message.channel); return; }
            break;
		default:
			break;
		}
	}

	for (auto& voice : voices) {
		if (voice->wantsMIDIMessage(message, voice->id)) {
			voice->handleMIDIMessage(message);
		}
	}
}

bool VoiceManager::freeRunning() {
    AUValue freeRun = voiceManagerParamByEnum(MIDIParamItemFreeRun);
    AUValue voiceCount = voiceManagerParamByEnum(MIDIParamItemVoiceCount);
    return (freeRun >= 0.5f && voiceCount == 1);
}

void VoiceManager::noteOn(const pm::UmpMessage& msg) {
    LOG_VM("VoiceManager::noteOn entrypoint");

    // needed?
    if (freeRunning()) {
        Voice* voice = voices[0].get();
        // Optionally: voice->copyParamsFrom(*referenceVoice); if needed
        voice->handleMIDIMessage(msg);  // retune / retrigger as you see fit
        return;
    }

    // Legato mode: when in mono (1 voice), skip the steal path and route
    // the NoteOn directly to the voice that is still SOUNDING — Active (a note
    // is held) OR Deactivating (the previous note was released but its envelope
    // is still ringing out).  Routing a detached-but-still-ringing note here
    // (instead of letting it fall through to the steal path) is what keeps the
    // oscillator on the same voice so it can retune without a phase-reset click
    // (see Voice::handleMIDIMessage / Module::legatoContinuation). The ADSR/
    // IFS Env modules decide independently (via their own legato param) whether
    // to retrigger the envelope or let it continue. A fully Inactive voice is
    // silent, so a fresh note there resets phase harmlessly — fall through to
    // normal allocation for that case.
    uint32_t legatoMode = uint32_t(voiceManagerParamByEnum(MIDIParamItemLegato));
    if (legatoMode > 0) {
        for (auto& v : voices) {
            if (v && (v->voiceState() == VoiceState::Active
                   || v->voiceState() == VoiceState::Deactivating)) {
                v->handleMIDIMessage(msg);
                return;
            }
        }
        // No sounding voice: fall through to normal allocation below.
    }

    Voice* voice = findVoiceForMessage(msg);
    bool stolen = false;
    if (!voice) {
        voice = findFreeVoice();
    }
	if (!voice) {
		voice = stealVoice(msg); // implement envelope-aware stealing
		if (!voice) voice = longestWaitingVoice();   // every voice is being stolen: the newest note wins
		if (!voice) return;   // out of voices
        stolen = true;
	}
    if (stolen) {
        // If this voice was pedal-sustained, cancel the deferred NoteOff —
        // startSteal() also clears pedalSustained on the VoiceStateManager.
        auto it = std::find(pedalSustainedVoiceIDs.begin(), pedalSustainedVoiceIDs.end(), voice->id);
        if (it != pedalSustainedVoiceIDs.end()) {
            pedalSustainedVoiceIDs.erase(it);
        }
        voice->startSteal(msg);
    }
    voice->copyParamsFrom(*referenceVoice);
	voice->handleMIDIMessage(msg);
}

void VoiceManager::noteOff(const pm::UmpMessage& msg) {
    LOG_VM("VoiceManager::noteOff entrypoint");

    // FreeRun and legato modes bypass sustain pedal logic:
    // FreeRun ignores note lifecycle entirely; legato has its own held-note stack.
    bool bypass = freeRunning() ||
                  (uint32_t(voiceManagerParamByEnum(MIDIParamItemLegato)) > 0);

    for (auto& voice : voices) {
        if (!voice->wantsMIDIMessage(msg, voice->id)) continue;

        if (!bypass && sustainPedalActive) {
            // Pedal held — defer the NoteOff. Only add to list if not already there
            // (guards against duplicate entries if multiple buffers send the same NoteOff).
            if (!voice->voiceStateManager.isPedalSustained()) {
                voice->voiceStateManager.setPedalSustained(true);
                voice->syncNoteReleased();   // pedal-held counts as released (MPE §3.3.3)
                pedalSustainedVoiceIDs.push_back(voice->id);
            }
        } else {
            voice->handleMIDIMessage(msg);
        }
    }
}

void VoiceManager::handleSustainPedalChange(bool newState) {
    if (newState == sustainPedalActive) return;
    sustainPedalActive = newState;

    if (!newState && !pedalSustainedVoiceIDs.empty()) {
        // Pedal released — dispatch deferred NoteOffs to all sustained voices.
        for (uint32_t voiceID : pedalSustainedVoiceIDs) {
            for (auto& voice : voices) {
                if (voice->id == voiceID && voice->voiceStateManager.isPedalSustained()) {
                    voice->voiceStateManager.setPedalSustained(false);
                    // Built from the voice's own note-on so it carries that note's channel and group,
                    // which note-off matching requires.
                    const auto& current = voice->voiceStateManager.currentNote();
                    if (auto noteOff = current ? pm::makeNoteOffMsgFromOnMsg(*current) : std::nullopt) {
                        voice->handleMIDIMessage(*noteOff);
                    }
                }
            }
        }
        pedalSustainedVoiceIDs.clear();
    }
}

// Release every note a voice holds: the mono stack's silent notes first, then the sounding one, so
// releasing the sounding note never retriggers a stacked note. Note-offs are built from the
// note-ons themselves because note-off matching includes channel and group.
void VoiceManager::releaseAllNotes(Voice& voice) {
    std::vector<pm::UmpMessage> notes = voice.voiceStateManager.heldNotes();   // copy: mutated below
    const std::optional<pm::UmpMessage> current = voice.voiceStateManager.currentNote();
    if (current) {
        notes.erase(std::remove_if(notes.begin(), notes.end(),
                        [&current](const pm::UmpMessage& m) { return pm::isSameNote(m, *current); }),
                    notes.end());
        notes.push_back(*current);
    }
    for (const pm::UmpMessage& on : notes) {
        if (auto noteOff = pm::makeNoteOffMsgFromOnMsg(on)) voice.handleMIDIMessage(*noteOff);
    }
}

// Take a voice out of the sustain pedal's deferred list, so pedal-up does not send it a note-off for
// a note it no longer has.
void VoiceManager::dropPedalSustain(Voice& voice) {
    if (!voice.voiceStateManager.isPedalSustained()) return;
    voice.voiceStateManager.setPedalSustained(false);
    pedalSustainedVoiceIDs.erase(std::remove(pedalSustainedVoiceIDs.begin(), pedalSustainedVoiceIDs.end(), voice.id),
                                 pedalSustainedVoiceIDs.end());
}

// releaseAllNotes, limited to the notes played on one group/channel. A mono voice can hold notes
// from several channels; only this channel's leave the stack, and the sounding note is released
// last so it does not retrigger one of them.
void VoiceManager::releaseNotesOnChannel(Voice& voice, uint8_t group, uint8_t channel) {
    auto onChannel = [group, channel](const pm::UmpMessage& m) { return m.group == group && m.channel == channel; };
    std::vector<pm::UmpMessage> notes;
    const std::optional<pm::UmpMessage> current = voice.voiceStateManager.currentNote();
    for (const pm::UmpMessage& held : voice.voiceStateManager.heldNotes())
        if (onChannel(held) && !(current && pm::isSameNote(held, *current))) notes.push_back(held);
    if (current && onChannel(*current)) {
        dropPedalSustain(voice);   // the pedal was holding this very note
        notes.push_back(*current);
    }
    for (const pm::UmpMessage& on : notes) {
        if (auto noteOff = pm::makeNoteOffMsgFromOnMsg(on)) voice.handleMIDIMessage(*noteOff);
    }
}

// CC 123. Releases the channel's notes, the sustain pedal's included (hosts and senders use it to
// clear everything). The notes go into their release, as after any note-off.
void VoiceManager::allNotesOffOnChannel(uint8_t group, uint8_t channel) {
    for (auto& voice : voices) {
        if (voice->voiceStateManager.holdsNoteOnChannel(group, channel))
            releaseNotesOnChannel(*voice, group, channel);
    }
}

// The voice is about to be silenced mid-wave: its last output slides to zero instead of jumping there.
void VoiceManager::fadeOutVoice(Voice& voice) {
    fadeOut.start(voice.lastLeft, voice.lastRight);
    voice.lastLeft = voice.lastRight = 0.0f;
}

// Clears what a voice's last note left behind in the modules that make or hold sound, and nothing else:
// a full Voice::reset() would also clear the glide and the voice's per-channel controller memory.
void VoiceManager::resetSoundModules(Voice& voice) {
    static constexpr AUParameterAddress kSoundModules[] = {
        ifsEnv1Address, ifsEnv2Address, adsr1Address, ifsOsc1Address, sinOsc1Address,
        lpf1Address, finalAddress };
    for (const AUParameterAddress address : kSoundModules)
        if (Module* module = voice.getModule(address)) module->reset();
}

// CC 120. Silences the channel's voices at once, release tails included: the voice goes Inactive
// (an Inactive voice outputs nothing) and its envelopes, oscillators, filter and output stage are
// reset so the next note starts clean. A full Voice::reset() would also clear the per-channel bend and pressure memory,
// which belongs to every channel, not just this one.
void VoiceManager::allSoundOffOnChannel(uint8_t group, uint8_t channel) {
    for (auto& voice : voices) {
        if (!voice->voiceStateManager.holdsNoteOnChannel(group, channel)) continue;
        dropPedalSustain(*voice);
        fadeOutVoice(*voice);
        voice->voiceStateManager.silence();
        resetSoundModules(*voice);
    }
}

int VoiceManager::keyForNoteId(int32_t noteId) {
    if (noteId < 0) return -1;
    for (auto& voice : voices) {
        const auto& current = voice->voiceStateManager.currentNote();
        if (current && current->noteId == noteId) return current->note;
    }
    return -1;
}

bool VoiceManager::holdsNote(const pm::UmpMessage& noteOn) {
    for (auto& voice : voices)
        if (voice->voiceStateManager.holdsNote(noteOn)) return true;
    return false;
}

void VoiceManager::allNotesOff() {
    // Clear pedal state so no deferred NoteOffs linger after all-notes-off.
    sustainPedalActive = false;
    pedalSustainedVoiceIDs.clear();

	for (auto& voice : voices) {
        voice->voiceStateManager.setPedalSustained(false);
		if (voice->isActive()) {
            releaseAllNotes(*voice);
		}
	}
}

void VoiceManager::panic() {
    // Every voice, whatever the Group/Channel filter says: handleMIDIMessage()'s filter is bypassed
    // by talking to the voices directly.
    sustainPedalActive = false;
    pedalSustainedVoiceIDs.clear();
    for (auto& voice : voices) {
        voice->voiceStateManager.setPedalSustained(false);
        releaseAllNotes(*voice);
    }
}

void VoiceManager::drainCommandQueue()
{
    VoiceCommand cmd;
    while (commandQueue.pop(cmd)) {
        switch (cmd.type) {

        case VoiceCommandType::Connect: {
            for (auto& voice : voices) {
                Module *up = voice->getModule(cmd.upstreamID);
                Module *dn = voice->getModule(cmd.downstreamID);
                voice->connectModules(up, dn, cmd.inputAddress);
            }
            break;
        }

        case VoiceCommandType::ClearInput: {
            uint64_t baseAddr = MODULE_BASE_ADDRESS(cmd.inputAddress);
            uint8_t inputID   = static_cast<uint8_t>(MODULE_ITEM_FROM_ADDRESS(cmd.inputAddress));
            for (auto& voice : voices) {
                Module *mod = voice->getModule(baseAddr);
                if (mod) {
                    // Decrement upstream's activeCount before clearing the slot,
                    // completing the compound op that connectModules started.
                    Module* upstream = mod->inputs[inputID].upstream;
                    if (upstream && upstream->activeCount > 0) {
                        --(upstream->activeCount);
                    }
                    mod->removeInput(inputID);
                }
            }
            break;
        }
        }
    }
}

void VoiceManager::process(uint32_t frameCount, float *left, float *right)
{
    // Apply any pending connection changes before processing voices.
    drainCommandQueue();

    // necessary?
    std::fill_n(left, frameCount, 0.f);
    std::fill_n(right, frameCount, 0.f);

    // Split where a stolen voice's fade ends, so the note waiting for it starts on the very next
    // sample whatever the block size; and where a note let go while it waited is due its release.
    for (uint32_t done = 0; done < frameCount; ) {
        uint32_t frames = frameCount - done;
        for (auto& voice : voices) frames = std::min(frames, voice->voiceStateManager.framesToNextChange());
        processVoices(frames, left + done, right + done);
        done += frames;
        for (auto& voice : voices)
            while (voice->voiceStateManager.framesToNextChange() == 0) advanceSteal(*voice);
    }
    fadeOut.process(frameCount, left, right);
}

void VoiceManager::advanceSteal(Voice& voice) {
    VoiceStateManager& state = voice.voiceStateManager;
    if (voice.voiceState() == VoiceState::Stealing) {
        // The old note has faded to nothing: end it, clear what it left behind (an envelope's level,
        // a filter's or an object's ringing), and start the new one as on an unused voice.
        const VoiceStateManager::StealEnd steal = state.takeWaitingNote();
        if (auto noteOff = steal.oldNote ? pm::makeNoteOffMsgFromOnMsg(*steal.oldNote) : std::nullopt)
            voice.handleMIDIMessage(*noteOff);
        resetSoundModules(voice);
        if (steal.newNote) voice.handleMIDIMessage(*steal.newNote);
    } else if (const auto noteOff = state.takeDueRelease()) {
        voice.handleMIDIMessage(*noteOff);
    }
}

void VoiceManager::processVoices(uint32_t frameCount, float *left, float *right)
{
    // Advance any cross-voice per-chunk shared state exactly once, before the voices read it
    // (the IFS Osc's shared mip pyramid ticks its re-render cooldown here).
    sharedStateRegistry.beginBlock(activeCount(), frameCount);
    
    for (size_t i = 0; i < voices.size(); ++i) {
        auto& v = voices[i];
        if (!v) continue;
        
        bool active = false;
        
        if (freeRunning() && i == 0) {  // only voice[0] potentially is free-runnning
            active = true;
        } else {
            if (v->isActive()) { active = true; }
        }

        if (active) {
            v->process(frameCount, left, right);
        } else {
            v->lastLeft = v->lastRight = 0.0f;
        }
	}
}

//uint32_t VoiceManager::activeCount() {
//    uint32_t activeCount = 0;
//    for (auto& voice : voices) {
//        if (voice->isActive()) {
//            activeCount++;
//        }
//    }
//    return activeCount;
//}
uint32_t VoiceManager::activeCount()
{
    uint32_t activeCount = 0;
    bool freeRun = freeRunning();

    for (size_t i = 0; i < voices.size(); ++i) {
        const auto& v = voices[i];
        if (!v) {
            continue;
        }

        if (v->isActive()) {
            ++activeCount;
        } else if (freeRun && i == 0) {
            // Voice 0 is considered logically active in free-run mode
            ++activeCount;
        }
    }

    return activeCount;
}


Voice* VoiceManager::findFreeVoice() {
    uint32_t max = voiceManagerParamByEnum(MIDIParamItemVoiceCount);
    if (activeCount() < max) {
        for (auto& voice : voices) {
            if (!voice->isActive())
                return voice.get();
        }
    }
    return nullptr;
}

// TODO: implement more advanced stealing (e.g. quietest, oldest)
Voice* VoiceManager::stealVoice(const pm::UmpMessage& msg) {
    Voice *stolen = nullptr;
    
//    for (auto& voice : voices) {
//        if (voice->voiceStateManager.canBeStolen()) {
//            stolen = voice.get(); // safe to reuse
//            LOG_VM("VoiceManager::stealVoice canBeStolen id(%d)", voice->id);
//            break;
//        }
//    }
//    if (!stolen) {
        uint8_t algorithm = uint8_t(voiceManagerParamByEnum(MIDIParamItemVoiceStealAlgorithm));
        switch (algorithm) {
        case VoiceStealAlgorithmOldest:
            stolen = oldestVoice();
            break;
        case VoiceStealAlgorithmLowest:
            stolen = lowestVoice();
            break;
        case VoiceStealAlgorithmHighest:
            stolen = highestVoice();
            break;
        case VoiceStealAlgorithmClosest:
            stolen = closest(msg);
            break;
        case VoiceStealAlgorithmFurthest:
            stolen = furthest(msg);
            break;
        }
        if (stolen) {
            LOG_VM("VoiceManager::stealVoice voice id(%d)", stolen->id);
        }
//    }
    return stolen;
}


// Of the voices whose next note is still waiting for the old one to fade, the one stolen first.
Voice* VoiceManager::longestWaitingVoice() {
    Voice* longest = nullptr;
    for (auto& voice : voices)
        if (voice->voiceState() == VoiceState::Stealing && (!longest || voice->lastUsed < longest->lastUsed))
            longest = voice.get();
    return longest;
}

Voice* VoiceManager::oldestVoice() {
    Voice* oldestVoice = nullptr;
    TimePoint oldestTime = Clock::now();

    for (auto& voice : voices) {
        if (!voice->voiceStateManager.canBeStolen()) continue;

        if (voice->lastUsed < oldestTime) {
            oldestTime = voice->lastUsed;
            oldestVoice = voice.get();
        }
    }
    return oldestVoice;
}
Voice* VoiceManager::lowestVoice() {
    Voice* ret = nullptr;

    for (auto& voice : voices) {
        if (!voice->voiceStateManager.canBeStolen()) continue;

        if (!ret) {
            ret = voice.get();
        } else {
            uint8_t currentNote = voice->currentNoteNumber;
            if (currentNote) {
                if (voice->currentNoteNumber < ret->currentNoteNumber) {
                    ret = voice.get();
                }
            }
        }
    }
    return ret;
}
Voice* VoiceManager::highestVoice() {
    Voice* ret = nullptr;

    for (auto& voice : voices) {
        if (!voice->voiceStateManager.canBeStolen()) continue;

        if (!ret) {
            ret = voice.get();
        } else {
            uint8_t currentNote = voice->currentNoteNumber;
            if (currentNote) {
                if (voice->currentNoteNumber > ret->currentNoteNumber) {
                    ret = voice.get();
                }
            }
        }
    }
    return ret;
}

Voice* VoiceManager::closest(const pm::UmpMessage& msg) {
    Voice* ret = nullptr;

    if (!pm::isNoteOn(msg)) {
        return ret;
    }
    uint8_t msgNote = msg.note;
    
    for (auto& voice : voices) {
        if (!voice->voiceStateManager.canBeStolen()) continue;

        if (!ret) {
            ret = voice.get();
        } else {
            uint8_t currentNote = voice->currentNoteNumber;
            if (currentNote) {
                uint8_t newDist = abs(voice->currentNoteNumber - msgNote);
                uint8_t oldDist = abs(ret->currentNoteNumber - msgNote);
                
                if (newDist < oldDist) {
                    ret = voice.get();
                }
            }
        }
    }
    return ret;
}

Voice* VoiceManager::furthest(const pm::UmpMessage& msg) {
    Voice* ret = nullptr;

    if (!pm::isNoteOn(msg)) {
        return ret;
    }
    uint8_t msgNote = msg.note;
    
    for (auto& voice : voices) {
        if (!voice->voiceStateManager.canBeStolen()) continue;

        if (!ret) {
            ret = voice.get();
        } else {
            uint8_t currentNote = voice->currentNoteNumber;
            if (currentNote) {
                uint8_t newDist = abs(voice->currentNoteNumber - msgNote);
                uint8_t oldDist = abs(ret->currentNoteNumber - msgNote);
                
                if (newDist > oldDist) {
                    ret = voice.get();
                }
            }
        }
    }
    return ret;
}


// called from VoiceManagerBridge.
void VoiceManager::connectModules(uint64_t upstreamID, uint64_t downstreamID, AUParameterAddress inputAddress)
{
    // referenceVoice is only ever accessed from the main thread, so it is safe
    // to mutate its Module::inputs directly here.
    Module *upstreamModule = referenceVoice->getModule(upstreamID);
    Module *downstreamModule = referenceVoice->getModule(downstreamID);
    referenceVoice->connectModules(upstreamModule, downstreamModule, inputAddress);

    // Polyphonic voices are processed on the render thread, so we must not
    // mutate their Module::inputs here.  Post a command to the SPSC queue;
    // the render thread will drain it at the top of process().
    VoiceCommand cmd;
    cmd.type         = VoiceCommandType::Connect;
    cmd.upstreamID   = upstreamID;
    cmd.downstreamID = downstreamID;
    cmd.inputAddress = inputAddress;
    commandQueue.push(cmd);
}

Voice* VoiceManager::findVoiceForMessage(const pm::UmpMessage& msg) {
    
    if (pm::isNoteOn(msg)) {
        uint32_t max = voiceManagerParamByEnum(MIDIParamItemVoiceCount);
        if (activeCount() >= max) {
            return nullptr;
        }
    }
	for (auto& voice : voices) {
        if (voice->wantsMIDIMessage(msg, 9999)) {
            return voice.get();
        }
	}
	return nullptr;
}

// Parameters

AUValue VoiceManager::voiceManagerParamAtIndex(size_t index)
{
    return params[index];
//        return params_[index];
}

AUValue VoiceManager::voiceManagerParamByEnum(NSUInteger paramEnum) {
    size_t index = PARAM_ENUM_TO_INDEX(paramEnum);
    return voiceManagerParamAtIndex(index);
}

void VoiceManager::setVoiceManagerParameter(AUParameterAddress address, AUValue value) {
//    if (!isVoiceManagerModule(address)) {
//        return;
//    }
    uint8_t item = MODULE_ITEM_FROM_ADDRESS(address);
    params[item - 1] = value;
}

/*
    The below are params distributed to modules
 */

void VoiceManager::setParameter(AUParameterAddress address, AUValue value)
{
    referenceVoice->setParameter(address, value);
    for (auto& vp : voices) {
        vp->setParameter(address, value);
    }

}
AUValue VoiceManager::getParameter(AUParameterAddress address) {
    return referenceVoice->getParameter(address);
}

void VoiceManager::setModSource(AUParameterAddress destInput, AUParameterAddress source)
{
    clearInput(destInput);                 // disconnect current source (safe if none)
    if (source != 0)                        // 0 = None
        connectModules(source, MODULE_BASE_ADDRESS(destInput), destInput);
}

void VoiceManager::clearInput(AUParameterAddress address)
{
    uint64_t baseAddr = MODULE_BASE_ADDRESS(address);
    uint8_t inputID = static_cast<uint8_t>(MODULE_ITEM_FROM_ADDRESS(address));

    // referenceVoice is main-thread-only; mutate directly.
    Module *module = referenceVoice->getModule(baseAddr);
    if (module) {
        // Decrement the upstream module's activeCount before the slot is
        // cleared, mirroring what Voice::connectModules did on connect.
        // (Module::removeInput has this commented out as "Done in Voice".)
        Module* upstream = module->inputs[inputID].upstream;
        if (upstream && upstream->activeCount > 0) {
            --(upstream->activeCount);
        }
        module->removeInput(inputID);
    }

    // Zero the AUParameter value so the state is persisted correctly.
    setParameter(address, 0);

    // Defer the per-voice removeInput to the render thread via the command queue.
    VoiceCommand cmd;
    cmd.type         = VoiceCommandType::ClearInput;
    cmd.upstreamID   = 0;
    cmd.downstreamID = 0;
    cmd.inputAddress = address;
    commandQueue.push(cmd);
}

void VoiceManager::updateSampleRate(double newSampleRate) {
    moduleFactory->updateSampleRate(newSampleRate); // if needed

    fadeOut.setSampleRate(newSampleRate);
    referenceVoice->updateSampleRate(newSampleRate);
    for (auto& voice : voices) {
        voice->updateSampleRate(newSampleRate);
    }
}


//bool VoiceManager::isVoiceManagerModule(AUParameterAddress address) {
//    uint8_t moduleKind = MODULE_KIND_FROM_ADDRESS(address);
//    switch (moduleKind) {
//    case ModuleParamKindMIDI:
//        return true;
//    default:
//        return false;
//    }
//}
//
