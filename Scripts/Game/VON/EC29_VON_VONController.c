modded class SCR_VONController
{
    const string EC29_SOUND_CYCLE = "{19696BC8C5ECE170}Sounds/VON/EC29_FX/RadioCycle.wav";
    const string EC29_SOUND_LOCAL_OFF = "{AFA775D58D24308A}Sounds/VON/EC29_FX/RadioLocalOff.wav";
    const string EC29_SOUND_LOCAL_ON = "{E21F58D501028C63}Sounds/VON/EC29_FX/RadioLocalOn.wav";
    const string EC29_SOUND_ERROR = "{7065D8DD8ADFA3DE}Sounds/EC29_Sound/errorbeep.wav";

    //! Key-up rate limit: a token bucket sized for normal PTT traffic; an empty
    //! bucket refuses transmission and answers with the deny tone - like a
    //! trunked system rejecting the channel until it drains.
    protected static const float EC29_KEY_BUCKET_CAPACITY = 4;
    protected static const float EC29_KEY_BUCKET_WINDOW_MS = 4000;

    protected AudioHandle m_AudioHandleCycle;
    protected AudioHandle m_AudioHandleLocalOn;
    protected AudioHandle m_AudioHandleLocalOff;
    protected bool m_bAlternatePTTActive = false;
    protected SCR_VONEntry m_SavedPrimaryEntry;
    protected int m_iEC29_KeyedFrequency = -1;
    protected ref EC29_TokenBucket m_EC29_KeyBucket = new EC29_TokenBucket(EC29_KEY_BUCKET_CAPACITY, EC29_KEY_BUCKET_WINDOW_MS);
    protected AudioHandle m_AudioHandleError;
    protected bool m_bEC29_RadioCheckPlayed = false;
    //! Set only while ActivateVON is keying a radio - see SetActiveTransmit for why.
    protected bool m_bEC29_KeyingRadio = false;

    protected const string EC29_ACTION_VOICE_RANGE_CYCLE = "EC29_VONVoiceRangeCycle";

    //! A voice mode chosen while a push-to-talk was held. -1 = nothing pending. Applied by
    //! DeactivateVON once the key is up, so a transmission keeps the range it started with
    //! (Nathan, 2026-09-12: "for mid press keying I'm fine with keeping the first volume").
    protected int m_iEC29_PendingTier = -1;

    //! The player's latest F3 choice until the server's replicated mode confirms it. -1 = none.
    //! Made during a held push-to-talk it is NOT sent until key-up (m_bEC29_RequestSent false), so
    //! the mode everyone else sees (labels, icons) never names a range the speaker is not
    //! transmitting at. Kept after sending until confirmed, so the own icon and the next F3 step
    //! never fall back to the old mode for a round trip, and an older value replicating late
    //! cannot pull the tier back. Only input ever sends it - a replicated value is never sent
    //! back, which is what keeps client and server from echoing each other.
    protected int m_iEC29_PendingRequest = -1;
    protected bool m_bEC29_RequestSent;

    //! The last mode sent to the server until a replicated value matches it, or -1. Kept apart from
    //! the choice above: a newer choice held until key-up must not hide what was already sent, which
    //! is what the transmit tier switched to (EC29_GetSentVoiceChoice).
    protected int m_iEC29_SentRequest = -1;

    //------------------------------------------------------------------------------------------------
    override protected void Init(IEntity owner)
    {
        super.Init(owner);

        if (m_InputManager)
        {
            m_InputManager.AddActionListener(EC29_ACTION_VOICE_RANGE_CYCLE, EActionTrigger.DOWN, EC29_ActionVoiceRangeCycle);
            if (EC29_Debug.VERBOSE)
                Print("[EC29-DBG][VONCtrl] Listener registered for 'EC29_VONVoiceRangeCycle' (F3). Radio actions are frame-polled (original bind behavior).", LogLevel.NORMAL);
        }
        else
        {
            Print("[EC29-DBG][VONCtrl] m_InputManager NULL at Init - voice/radio keys will not work", LogLevel.WARNING);
        }
    }

    //------------------------------------------------------------------------------------------------
    //! Every radio VON entry passes through here on client and server; hand the
    //! radio to the receive-health tracker (RX heartbeat - see
    //! EC29_RadioSystemGuard.c).
    override void AddEntry(SCR_VONEntry entry)
    {
        super.AddEntry(entry);

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(entry);
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        EC29_RadioState.GetInstance().ReceiverGuard().OnRadioEntryAdded(transceiver);
    }

    //------------------------------------------------------------------------------------------------
    override protected void Cleanup()
    {
        if (m_InputManager)
            m_InputManager.RemoveActionListener(EC29_ACTION_VOICE_RANGE_CYCLE, EActionTrigger.DOWN, EC29_ActionVoiceRangeCycle);

        super.Cleanup();
    }

    //------------------------------------------------------------------------------------------------
    protected void EC29_ActionVoiceRangeCycle(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        if (EC29_Debug.VERBOSE)
            Print("[EC29-DBG][VONCtrl] F3 keybind FIRED (EC29_VONVoiceRangeCycle action works)", LogLevel.NORMAL);

        // Coexistence: a known conflicting mod also cycles voice range on F3; firing both would double-cycle.
        if (EC29_CoexistenceGuard.ShouldYieldVoiceRange())
            return;

        // Spectator block: a spectator's direct speech is locked, so cycling its range writes
        // replicated VoN state for nothing - pointless at best, confusing telemetry at worst.
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        // Unconscious players are pinned to whisper (see OnLifeStateChanged).
        if (EC29_IsIncapacitatedVoice())
        {
            EC29_PlayErrorBeep();
            return;
        }

        // The mode lives on the STOCK component, not on whichever tier is transmitting.
        SCR_VoNComponent stock = EC29_LocalStockVoN();
        if (!stock)
        {
            PrintFormat("[EC29_VON] Cycle pressed but no SCR_VoNComponent on controlled entity", level: LogLevel.WARNING);
            return;
        }

        // The latest choice, sent or not, beats the replicated value until the server confirms it:
        // F3 twice while holding a key steps twice, and so does F3 right after key-up.
        EC29_EVoiceRange current = stock.EC29_GetVoiceRange();
        if (m_iEC29_PendingRequest >= 0)
            current = m_iEC29_PendingRequest;

        EC29_EVoiceRange next;
        switch (current)
        {
            case EC29_EVoiceRange.WHISPER: next = EC29_EVoiceRange.NORMAL;  break;
            case EC29_EVoiceRange.NORMAL:  next = EC29_EVoiceRange.YELL;    break;
            case EC29_EVoiceRange.YELL:    next = EC29_EVoiceRange.WHISPER; break;
            default:                      next = EC29_EVoiceRange.NORMAL;  break;
        }

        // During a held transmission the tier waits for key-up (EC29_ApplyVoiceTier), so the
        // replicated mode waits with it: the labels others see name the range they really hear.
        m_iEC29_PendingRequest = next;
        m_bEC29_RequestSent = !EC29_DefersTierSwap();
        if (!m_bEC29_RequestSent)
        {
            if (EC29_Debug.VERBOSE)
                PrintFormat("[EC29-DBG][VONCtrl] voice range %1 held until key-up", typename.EnumToString(EC29_EVoiceRange, next));
        }
        else
        {
            if (EC29_Debug.VERBOSE)
                PrintFormat("[EC29-DBG][VONCtrl] Requesting voice range change: %1 -> %2", typename.EnumToString(EC29_EVoiceRange, current), typename.EnumToString(EC29_EVoiceRange, next));
            EC29_SendVoiceRange(stock, next);
        }

        // THE TRANSMIT TIER SWITCHES HERE, LOCALLY, before the request has even reached the
        // server: the speaking range is a property of which component captures, decided on
        // this machine. The replicated enum only feeds labels and icons.
        EC29_ApplyVoiceTier(next);

        // Refresh the VoN overlay label immediately for the local outgoing transmission.
        // The RplProp callback handles remote receivers, but the authority does not always
        // fire its own onRplName for its own writes - this guarantees local UI snaps to the
        // new mode the same frame the input is pressed.
        SCR_VonDisplay display = stock.GetDisplay();
        if (display)
            display.EC29_ForceRefreshAllTransmissions();
    }

    //! ------------------------------------------------------------------------------------------
    //! DIRECT-SPEECH TIERS (see EC29_VoiceTiers.c for the why).
    //!
    //! Every assignment of a transmit component funnels through SetVONComponent - vanilla's
    //! controlled-entity change, AssignVONComponent, the editor manager handing the character
    //! back on close, and EC29's own spectator service. Overriding it is the one choke point
    //! that guarantees a character never transmits direct speech from its stock component: the
    //! stock one is the ear, and its ACP carries the full 40 m hearing range.
    //! ------------------------------------------------------------------------------------------

    //! The stock (exact-type) VoN component of the locally controlled entity, or null.
    protected SCR_VoNComponent EC29_LocalStockVoN()
    {
        PlayerController pc = GetGame().GetPlayerController();
        if (!pc)
            return null;

        return EC29_VoiceTiers.StockVoN(pc.GetControlledEntity());
    }

    //! The controlled character's STOCK component becomes the tier for its current voice mode.
    //! Anything else - a tier already, an editor manager's component, a spectator ear, some
    //! other entity's component, null - passes through untouched, so every other system's
    //! selection is exactly what it asked for. Engine components expose no owner to script, so
    //! "the controlled character's stock component" is matched from the entity's side; that is
    //! also the only entity a transmit tier is ever wanted for.
    protected SCR_VoNComponent EC29_ResolveTransmitTier(SCR_VoNComponent comp)
    {
        if (!comp || comp.Type() != SCR_VoNComponent)
            return comp;

        PlayerController pc = PlayerController.Cast(GetOwner());
        if (!pc)
            return comp;

        IEntity owner = pc.GetControlledEntity();
        if (!ChimeraCharacter.Cast(owner) || EC29_VoiceTiers.StockVoN(owner) != comp)
            return comp;

        // A mode already sent beats the replicated one a round trip behind: the editor closing (or
        // any other re-selection) between an F3 and its confirmation must not pick the old range.
        EC29_EVoiceRange mode = comp.EC29_GetVoiceRange();
        if (EC29_GetSentVoiceChoice() >= 0)
            mode = EC29_GetSentVoiceChoice();

        SCR_VoNComponent tier = EC29_VoiceTiers.FindTier(owner, EC29_EffectiveVoiceMode(mode));
        if (!tier)
        {
            // A character prefab outside EC29's Character_Base override: no tiers, so the stock
            // component transmits at its own (full) range - the pre-tier behaviour, minus the
            // gain variable. Logged once per such entity class would be nicer; VERBOSE will do.
            if (EC29_Debug.VERBOSE)
                PrintFormat("[EC29-DBG][VONCtrl] %1 carries no direct-speech tiers - transmitting from the stock component", owner.Type());
            return comp;
        }

        return tier;
    }

    override void SetVONComponent(SCR_VoNComponent VONComp)
    {
        super.SetVONComponent(EC29_ResolveTransmitTier(VONComp));
    }

    //! True while a tier swap would cut a transmission, so it waits for key-up: any held
    //! push-to-talk, including a radio keyed while direct-speech toggle is on (the swap would
    //! deactivate the radio and lose the toggle - EC29_SelectVonComponent only re-arms a
    //! DIRECT transmission). Direct toggle alone swaps immediately: it can stay on for minutes.
    protected bool EC29_DefersTierSwap()
    {
        return m_bIsActive && (!m_bIsToggledDirect || m_eVONType != EVONTransmitType.DIRECT);
    }

    //! The local player's replicated mode arrived (EC29_VON_VoNComponent.c). An unconfirmed F3
    //! choice is newer than anything the server can send back, so only the value that confirms it
    //! gets through; an older one replicating late would pull the tier back.
    //! A sent value can go unconfirmed: the server ignores a mode it already has, and changes close
    //! together can reach this client merged into one. Harmless, because only this player's own
    //! requests (F3 and EC29_ForceWhisper, which both record their value here) ever change that
    //! mode, so the server always ends on the last value sent.
    void EC29_OnVoiceRangeReplicated(EC29_EVoiceRange mode)
    {
        if (mode == m_iEC29_SentRequest)
            m_iEC29_SentRequest = -1;

        if (m_iEC29_PendingRequest >= 0)
        {
            if (!m_bEC29_RequestSent || mode != m_iEC29_PendingRequest)
                return;

            EC29_ClearVoiceChoice();
        }

        EC29_ApplyVoiceTier(mode);
    }

    //! The F3 choice the server has not confirmed yet, or -1. The speaker's own HUD icon shows it,
    //! so F3 visibly answers while the replicated mode waits for key-up or for the round trip.
    int EC29_GetUnconfirmedVoiceChoice()
    {
        return m_iEC29_PendingRequest;
    }

    //! The last mode sent but not yet confirmed, or -1. The tier switched when it was sent, so the
    //! own overlay label and any re-selection of the tier name it rather than the replicated mode a
    //! round trip behind - also while a newer choice waits for key-up.
    int EC29_GetSentVoiceChoice()
    {
        return m_iEC29_SentRequest;
    }

    //! Sends a mode to the server and records it as sent. Recorded BEFORE sending: on a
    //! listen-server host the request runs the server handler, and the confirmation with it,
    //! before this returns.
    protected void EC29_SendVoiceRange(notnull SCR_VoNComponent stock, EC29_EVoiceRange mode)
    {
        m_iEC29_SentRequest = mode;
        stock.EC29_RequestSetVoiceRange(mode);
    }

    //! Drops the F3 choice, sent or not.
    protected void EC29_ClearVoiceChoice()
    {
        m_iEC29_PendingRequest = -1;
        m_bEC29_RequestSent = false;
        m_iEC29_SentRequest = -1;
    }

    //! True when the controller transmits through this component.
    bool EC29_IsVoiceOn(SCR_VoNComponent comp)
    {
        return comp && m_VONComp == comp;
    }

    //! Moves the voice back to the controlled character when it is still on the editor's component
    //! after the editor finished closing (EC29_EditorManagerEntity.EC29_OnClosedOwner). A no-op
    //! after a close this client ran itself, which already handed it back.
    void EC29_ReturnVoiceFromEditor(notnull SCR_VoNComponent editorVon)
    {
        if (m_VONComp != editorVon || EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        SCR_VoNComponent stock = EC29_LocalStockVoN();
        if (!stock)
            return;

        if (!EC29_SelectVonComponent(stock))
            PrintFormat("[EC29_VON] voice did not return from the closed editor - vanilla's protected VON members changed?", level: LogLevel.WARNING);
        else if (EC29_Debug.VERBOSE)
            PrintFormat("[EC29-DBG][VONCtrl] editor closed by the server - voice back on %1", m_VONComp.Type());
    }

    //! True when the voice comes from the controlled character - one of its tiers, or its stock
    //! component on a character without tiers - and not from an editor camera or a spectator ear.
    //! Settles the moment the transmit component is swapped; the editor's opened state only does
    //! after its open/close transition and a server round trip.
    bool EC29_IsTransmittingFromBody()
    {
        if (!m_VONComp)
            return false;

        if (EC29_VoiceTiers.IsTier(m_VONComp))
            return true;

        PlayerController pc = GetGame().GetPlayerController();
        return pc && m_VONComp == SCR_VoNComponent.EC29_GetVoNForPlayer(pc.GetPlayerId());
    }

    //! Re-points transmission at the tier for a mode. Immediate when nothing is keyed, or when
    //! direct-speech TOGGLE is on (EC29_SelectVonComponent stops the toggle's capture, swaps, and
    //! re-arms it - a gap of one call, and the toggle can stay on for minutes so waiting is not an
    //! option). Deferred to key-up during a HELD transmission of any kind (EC29_DefersTierSwap),
    //! so the range a sentence started with is the range it ends with.
    void EC29_ApplyVoiceTier(EC29_EVoiceRange mode)
    {
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        // An open editor owns the transmit component (vanilla OnControlledEntityChanged skips the
        // same swap); closing it goes through SetVONComponent, which resolves the tier then.
        // Judged by the transmit component alone, never IsLocalActiveEditor: the editor's opened
        // state lags the component swap by a server round trip plus its transition
        // (SCR_EditorManagerEntity.Close hands the body back at once). Gating on it would block
        // the swap to the body tier right after closing, and the voice would stay on the old range.
        if (m_VONComp && !EC29_IsTransmittingFromBody())
            return;

        mode = EC29_EffectiveVoiceMode(mode);

        PlayerController pc = GetGame().GetPlayerController();
        if (!pc)
            return;

        SCR_VoNComponent tier = EC29_VoiceTiers.FindTier(pc.GetControlledEntity(), mode);
        if (!tier)
            return;

        if (EC29_DefersTierSwap())
        {
            m_iEC29_PendingTier = mode;
            if (EC29_Debug.VERBOSE)
                PrintFormat("[EC29-DBG][VONCtrl] tier %1 pending until key-up (transmission in progress keeps its range)", typename.EnumToString(EC29_EVoiceRange, mode));
            return;
        }

        m_iEC29_PendingTier = -1;
        if (!EC29_SelectVonComponent(tier))
            PrintFormat("[EC29_VON] transmit tier %1 did not take - vanilla's protected VON members changed?", tier.Type(), level: LogLevel.WARNING);
        else if (EC29_Debug.VERBOSE)
            PrintFormat("[EC29-DBG][VONCtrl] transmit tier -> %1", tier.Type());
    }

    //! Applies a tier deferred by EC29_ApplyVoiceTier once the transmission that deferred it has
    //! ended. Runs after vanilla's deactivation so m_bIsActive is already down - unless the direct
    //! toggle re-armed capture inside super, in which case the swap happens through the toggle
    //! path (EC29_SelectVonComponent re-arms it).
    //! The held F3 choice goes to the server first, whether or not a tier swap is waiting (an
    //! open editor or a character without tiers defers no swap but still holds the choice). It
    //! stays as the unconfirmed choice until the server's mode matches it.
    //! Nothing happens while a transmission is still held: vanilla ignores a DeactivateVON of the
    //! wrong type (releasing direct while a radio stays keyed), and this runs after it anyway.
    protected void EC29_ApplyPendingTier()
    {
        if (EC29_DefersTierSwap())
            return;

        if (m_iEC29_PendingRequest >= 0 && !m_bEC29_RequestSent)
        {
            // Copied first: on a listen-server host the request runs the server handler, and with
            // it the confirmation that clears the choice, before this call returns.
            EC29_EVoiceRange request = m_iEC29_PendingRequest;
            m_bEC29_RequestSent = true;

            SCR_VoNComponent stock = EC29_LocalStockVoN();
            if (stock)
                EC29_SendVoiceRange(stock, request);

            // Same reason as the F3 handler: the authority may not fire its own RplProp callback.
            SCR_VonDisplay display = GetDisplay();
            if (display)
                display.EC29_ForceRefreshAllTransmissions();

            // No swap was deferred (F3 came with the editor open, or the character has no tiers):
            // if the voice is back on the body by now, its tier follows the mode just sent, at once
            // rather than a round trip later, and also when the server already had that mode and so
            // never confirms it. On a listen-server host the confirmation inside the request has
            // usually done it already; EC29_SelectVonComponent then returns without a change.
            if (m_iEC29_PendingTier < 0)
                EC29_ApplyVoiceTier(request);
        }

        if (m_iEC29_PendingTier < 0)
            return;

        EC29_EVoiceRange mode = m_iEC29_PendingTier;
        m_iEC29_PendingTier = -1;
        EC29_ApplyVoiceTier(mode);
    }

    //! Vanilla re-resolves the transmit component here (through SetVONComponent, so the tier
    //! substitution still applies); a tier deferred for the previous body is meaningless now.
    //! After vanilla is done the tier is applied once more from the new body's mode: a no-op
    //! when SetVONComponent already resolved it, and the correction if vanilla's
    //! FindComponent(SCR_VoNComponent) ever hands back a tier instead of the stock component
    //! (component order is by class name and the tiers sort after - see EC29_VoiceTiers.c - but
    //! this does not have to trust that). Nothing is keyed right after a body change, so it
    //! applies immediately; while spectating it defers to the service, which re-asserts.
    override protected void OnControlledEntityChanged(IEntity from, IEntity to)
    {
        m_iEC29_PendingTier = -1;
        EC29_ClearVoiceChoice();
        super.OnControlledEntityChanged(from, to);

        SCR_VoNComponent stock = EC29_VoiceTiers.StockVoN(to);
        if (stock)
            EC29_ApplyVoiceTier(stock.EC29_GetVoiceRange());
    }

    //! Unconscious players whisper, never radio (owner ruling 2026-12-16). Only where the game
    //! mode permits unconscious VON (Game Master, Conflict, Plain prefabs do); otherwise vanilla
    //! keeps them muted. Vanilla's ActivateVON already refuses non-direct transmits while
    //! incapacitated. No restore on waking. Docs/DirectSpeechTiers.md has the behaviour.
    override protected void OnLifeStateChanged(ECharacterLifeState previousLifeState, ECharacterLifeState newLifeState)
    {
        // Before super: vanilla deactivates a keyed radio in there, and that key-up would apply a
        // held F3 choice and its tier (EC29_ApplyPendingTier) to a player going down - a louder
        // mode replicated just ahead of the forced whisper, or, where unconscious players are
        // muted, a tier that nothing restores on waking.
        if (newLifeState != ECharacterLifeState.ALIVE)
        {
            EC29_ClearVoiceChoice();
            m_iEC29_PendingTier = -1;
        }

        super.OnLifeStateChanged(previousLifeState, newLifeState);

        // Muted (setting off) or not incapacitated: vanilla's handling stands.
        if (newLifeState != ECharacterLifeState.INCAPACITATED || m_bIsUnconscious)
            return;

        EC29_ForceWhisper();
    }

    //! True while the controlled character is unconscious (vanilla keeps m_eLifeState in step with
    //! the controlled character, seeded on every body change).
    protected bool EC29_IsIncapacitatedVoice()
    {
        return m_eLifeState == ECharacterLifeState.INCAPACITATED;
    }

    //! The mode a transmit tier is picked for: whisper while unconscious, whatever was asked
    //! otherwise. Applied at both tier choke points, so a stale replicated mode (the server
    //! round trip after EC29_ForceWhisper) can never put an unconscious player back on a louder
    //! tier. Only where unconscious players may talk (vanilla's m_bIsUnconscious is false then):
    //! where they are muted no whisper is ever replicated, so a pinned tier would outlive the
    //! faint and disagree with the mode everyone sees.
    protected EC29_EVoiceRange EC29_EffectiveVoiceMode(EC29_EVoiceRange mode)
    {
        if (EC29_IsIncapacitatedVoice() && !m_bIsUnconscious)
            return EC29_EVoiceRange.WHISPER;

        return mode;
    }

    //! Stops whatever is keyed, drops a deferred F3 choice, moves transmission to the whisper tier
    //! and replicates whisper as the player's mode.
    protected void EC29_ForceWhisper()
    {
        m_iEC29_PendingTier = -1;
        EC29_ClearVoiceChoice();

        if (m_bIsToggledDirect)
            SetVONProximityToggle(false);

        if (m_bIsActive)
            DeactivateVON();

        // Sent even when the local mode already reads whisper: an F3 request may still be in
        // flight, and the server ignores an unchanged value.
        // Recorded as the unconfirmed choice, so the own icon reads whisper at once and a louder
        // value from an earlier F3, replicating late, is ignored rather than shown. Recorded
        // BEFORE sending: on a listen-server host the confirmation runs inside the request.
        SCR_VoNComponent stock = EC29_LocalStockVoN();
        if (stock)
        {
            m_iEC29_PendingRequest = EC29_EVoiceRange.WHISPER;
            m_bEC29_RequestSent = true;
            EC29_SendVoiceRange(stock, EC29_EVoiceRange.WHISPER);
        }

        EC29_ApplyVoiceTier(EC29_EVoiceRange.WHISPER);

        if (EC29_Debug.VERBOSE)
            Print("[EC29-DBG][VONCtrl] incapacitated - radio refused, voice pinned to whisper", LogLevel.NORMAL);
    }

    override void OnPostInit(IEntity owner)
    {
        super.OnPostInit(owner);
        AudioSystem.PlayEventInitialize(EC29_RadioBeepHelper.BEEP_CONFIG);
        EC29_RFPropagationSettings.GetInstance();
    }

    protected void PlayBeepStart(BaseTransceiver transceiver)
    {
        EC29_RadioBeepHelper.PlayTxStart(transceiver);
    }

    protected void PlayBeepEnd(BaseTransceiver transceiver)
    {
        EC29_RadioBeepHelper.PlayTxEnd(transceiver);
    }

    //! Vanilla's transmit gate silently reroutes to direct speech when the
    //! active entry is flagged unusable. Entry usability is a snapshot of the
    //! radio's power state taken at entry init or menu refresh - a refresh
    //! landing while the radio was momentarily off latches the entry unusable
    //! after it is powered again and receiving: dead TX, working RX, no
    //! feedback (2026-08-23 field case, then caused by the since-removed repair
    //! cycle; a manual off/on with a menu refresh in between produces the same
    //! stale snapshot). Re-sync the flag from the actual power state at the
    //! moment of use, so a stale snapshot can never eat a key-up.
    override protected void SetVONBroadcast(bool activate, EVONTransmitType transmitType = EVONTransmitType.CHANNEL)
    {
        if (activate && m_ActiveEntry && !m_ActiveEntry.IsUsable() && !EC29_CoexistenceGuard.ShouldYieldRadio())
        {
            SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(m_ActiveEntry);
            if (radioEntry)
            {
                BaseTransceiver transceiver = radioEntry.GetTransceiver();
                if (transceiver)
                {
                    BaseRadioComponent radio = transceiver.GetRadio();
                    if (radio && radio.IsPowered())
                    {
                        radioEntry.SetUsable(true);
                        PrintFormat("[EC29-DBG][RadioTX] Active entry (freq %1 kHz) was flagged unusable while its radio is powered - re-synced so this key-up transmits (stale usability snapshot)", transceiver.GetFrequency(), level: LogLevel.WARNING);
                    }
                    else if (EC29_Debug.VERBOSE)
                    {
                        PrintFormat("[EC29-DBG][RadioTX] Key-up falling back to direct speech: active entry (freq %1 kHz) unusable and radio is unpowered", transceiver.GetFrequency());
                    }
                }
            }
        }

        super.SetVONBroadcast(activate, transmitType);
    }

    //! The one place a radio key-up actually starts. The rate limit lives here, before vanilla,
    //! so a denied key-up returns false with capture untouched - refusing inside
    //! SetActiveTransmit (the old spot) still let vanilla open the mic afterwards.
    override protected bool ActivateVON(notnull SCR_VONEntry entry, EVONTransmitType transmitType = EVONTransmitType.NONE)
    {
        bool radioKey = SCR_VONEntryRadio.Cast(entry) && transmitType != EVONTransmitType.DIRECT && !EC29_CoexistenceGuard.ShouldYieldRadio();

        // Vanilla refuses every non-direct transmit while incapacitated too; refusing first keeps
        // an unconscious player's radio presses from spending rate tokens or sounding the deny tone.
        if (radioKey && EC29_IsIncapacitatedVoice())
            return false;

        if (radioKey && EC29_IsKeySpamLocked())
        {
            EC29_PlayErrorBeep();
            return false;
        }

        m_bEC29_KeyingRadio = radioKey;
        bool activated = super.ActivateVON(entry, transmitType);
        m_bEC29_KeyingRadio = false;
        return activated;
    }

    //! Vanilla calls this for TWO jobs: keying a radio (from ActivateVON) and merely selecting
    //! one (SetVONLongRange, on Ctrl+Caps or whenever the active radio swaps between a short- and
    //! a long-range set). Only the first is a key-up. Treating both as one sent a key-start with
    //! no matching stop on every swap, so a leader carrying two powered radios left a phantom
    //! dead key open on the net for every receiver (up to the 120 s squelch failsafe), plus a
    //! stray TX beep and a spent rate token. The flag is consumed on first use so a nested
    //! vanilla re-entry can never key twice.
    override void SetActiveTransmit(notnull SCR_VONEntry entry)
    {
        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(entry);
        if (radioEntry && m_bEC29_KeyingRadio)
        {
            m_bEC29_KeyingRadio = false;

            // 1.8 can wedge the player's voice capture so every radio transmit
            // is silently dead until it clears - per-player, survives switching
            // radios (community-documented; the Exilados fix mod carries the
            // same guard). Clearing before keying makes a wedged state
            // self-heal on the next PTT press.
            if (m_VONComp)
                m_VONComp.SetCapture(false);

            BaseTransceiver transceiver = radioEntry.GetTransceiver();
            if (transceiver)
            {
                PlayBeepStart(transceiver);
                EC29_NotifyKeyStart(transceiver);
            }
        }

        super.SetActiveTransmit(entry);
    }

    //! Consumes one key-up token; an empty bucket means the lockout is engaged.
    protected bool EC29_IsKeySpamLocked()
    {
        BaseWorld world = GetGame().GetWorld();
        if (!world)
            return false;

        float nowMs = world.GetWorldTime();

        if (m_EC29_KeyBucket.TryConsume(nowMs))
            return false;

        if (EC29_Debug.VERBOSE)
            Print("[EC29-DBG][RadioKey] Key-up denied - rate bucket empty", LogLevel.NORMAL);
        return true;
    }

    protected void EC29_PlayErrorBeep()
    {
        if (m_AudioHandleError != 0 && AudioSystem.IsSoundPlayed(m_AudioHandleError))
            AudioSystem.TerminateSound(m_AudioHandleError);

        m_AudioHandleError = AudioSystem.PlaySound(EC29_SOUND_ERROR);
    }

    //! One-time radio check on first spawn: confirms the voice systems are up
    //! with a roger beep + chat line. The VON controller instance lives exactly one
    //! server session on the client, so the flag resets naturally on reconnect
    //! and never replays on respawn.
    protected void EC29_TryPlayRadioCheck()
    {
        PlayerController playerController = GetGame().GetPlayerController();
        if (!playerController)
            return;

        IEntity controlledEntity = playerController.GetControlledEntity();
        if (!controlledEntity)
            return;

        if (!SCR_ChimeraCharacter.Cast(controlledEntity))
            return;

        m_bEC29_RadioCheckPlayed = true;

        SCR_ChatComponent chatComponent = SCR_ChatComponent.Cast(playerController.FindComponent(SCR_ChatComponent));

        string conflictNotice = EC29_CoexistenceGuard.GetConflictNotice();
        if (!conflictNotice.IsEmpty())
        {
            if (chatComponent)
                chatComponent.ShowMessage(conflictNotice);
            return;
        }

        // Spawn-in confirmation is chat-only; the audible roger beep on every
        // spawn was noise (removed by request).
        if (chatComponent)
            chatComponent.ShowMessage("***EC29 VOICE SYSTEMS INITIALIZED***");
    }

    override void DeactivateVON(EVONTransmitType transmitType = EVONTransmitType.NONE)
    {
        if (m_bIsActive && transmitType != EVONTransmitType.DIRECT && !EC29_CoexistenceGuard.ShouldYieldRadio())
        {
            SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(m_ActiveEntry);
            if (radioEntry)
            {
                BaseTransceiver transceiver = radioEntry.GetTransceiver();
                if (transceiver)
                    PlayBeepEnd(transceiver);
            }

            EC29_NotifyKeyStop();
        }

        super.DeactivateVON(transmitType);

        EC29_ApplyPendingTier();
    }

    //! Tell the server this client keyed a radio so receivers can squelch even
    //! when no voice packets flow (dead key). Tracks the keyed frequency
    //! locally so start/stop RPCs always pair up, including active-entry swaps
    //! mid-key (alternate channel PTT).
    protected void EC29_NotifyKeyStart(BaseTransceiver transceiver)
    {
        int frequency = transceiver.GetFrequency();
        if (m_iEC29_KeyedFrequency == frequency)
            return;

        if (m_iEC29_KeyedFrequency >= 0)
            Rpc(RpcAsk_EC29_KeyState, m_iEC29_KeyedFrequency, 0.0, false);

        m_iEC29_KeyedFrequency = frequency;
        Rpc(RpcAsk_EC29_KeyState, frequency, transceiver.GetRange(), true);
    }

    protected void EC29_NotifyKeyStop()
    {
        if (m_iEC29_KeyedFrequency < 0)
            return;

        Rpc(RpcAsk_EC29_KeyState, m_iEC29_KeyedFrequency, 0.0, false);
        m_iEC29_KeyedFrequency = -1;
    }

    [RplRpc(RplChannel.Reliable, RplRcver.Server)]
    protected void RpcAsk_EC29_KeyState(int frequency, float range, bool keyed)
    {
        PlayerController playerController = PlayerController.Cast(GetOwner());
        if (!playerController)
            return;

        EC29_RFPropagationNetworkComponent net = EC29_RFPropagationNetworkComponent.GetInstance();
        if (net)
            net.EC29_RelayKeyState(playerController.GetPlayerId(), frequency, range, keyed);
    }

    SCR_VONEntryRadio EC29_FindRadioEntryByFrequency(int frequency)
    {
        return FindEntryByFrequency(frequency);
    }

    //! ------------------------------------------------------------------------------------------
    //! Spectator voice primitives (consumed by EC29_SpectatorVonService).
    //!
    //! Both exist because the vanilla members they touch are PROTECTED with no public accessor -
    //! a modded class inherits access, ordinary script does not. Absorbed from the spectator
    //! mod's controller layer together with their reasoning.
    //! ------------------------------------------------------------------------------------------

    //! True restores normal local speech; false makes local direct-speech transmission
    //! IMPOSSIBLE rather than merely quiet. Vanilla gates both direct-speech transmit paths
    //! (SetVONProximity / SetVONProximityToggle) on m_DirectSpeechEntry.IsUsable(), so clearing
    //! usability beats a zero speech range: no attenuation curve to tune, no distance at which
    //! it leaks anyway. Receiving is untouched - usability is consulted only on the transmit
    //! path - which is what leaves a spectator able to hear everything while saying nothing.
    //!
    //! SAFE FOR EC29'S OWN USABILITY MACHINERY, verified: EC29's usability re-sync site
    //! (SetVONBroadcast above) casts to SCR_VONEntryRadio before touching usability, so it can
    //! never re-arm the plain direct-speech entry this locks.
    //!
    //! MUST BE RESTORED ON THE WAY OUT. This controller lives on the player controller, which
    //! outlives any single life, so a spectator who is never re-enabled stays mute for the rest
    //! of the session. EC29_SpectatorVonService.ExitSpectate owns that restore, and its
    //! self-healing auto-exit covers a missed exit path. Safe to call repeatedly and safe before
    //! the entry exists - a controller mid-initialisation simply has nothing to set yet.
    void EC29_SetDirectSpeechTransmitLocked(bool locked)
    {
        if (m_DirectSpeechEntry)
            m_DirectSpeechEntry.SetUsable(!locked);
    }

    //! Selects which SCR_VoNComponent the controller transmits through - the spectator body's
    //! near-silent tier, in the service's case. LIVES HERE BECAUSE THE SEQUENCE IS PROTECTED,
    //! and because the switch must be ATOMIC.
    //!
    //! The obvious implementation - DeactivateVON(); SetVONProximityToggle(false);
    //! SetVONComponent() - does NOT reliably work (community-documented across several
    //! structurally different attempts: the audible range "kept sticking to whichever tier's
    //! component was first on the entity, regardless of which one actually captured"). The
    //! reason is visible in the vanilla source:
    //!   SetVONProximityToggle(bool activate)
    //!     if (!m_VONComp) return;
    //!     if (!m_DirectSpeechEntry.IsUsable()) return;   <- deliberately false while spectating
    //!     if (m_bIsToggledDirect == activate) return;
    //! Every early-return leaves m_bIsToggledDirect stale, and the middle one is guaranteed to
    //! fire while the direct-speech lock is on. So the setter cannot be used to clear the latch -
    //! the field is written directly instead, which a modded class may do and outside script may
    //! not.
    //!
    //! A character's stock component handed in here resolves to its transmit tier first (same
    //! rule as SetVONComponent), and the success check compares against that - so the spectator
    //! service's "give the character its voice back" lands on the right tier and still reports
    //! true.
    bool EC29_SelectVonComponent(SCR_VoNComponent comp)
    {
        SCR_VoNComponent requested = comp;
        comp = EC29_ResolveTransmitTier(requested);
        if (!comp)
            return false;

        if (m_VONComp == comp)
            return true;

        // Captured BEFORE anything is torn down, so a transmission in progress can be resumed
        // on the new component rather than silently dropped.
        bool wasDirectActive = (m_bIsActive && m_eVONType == EVONTransmitType.DIRECT);
        bool wasDirectToggled = m_bIsToggledDirect;

        m_bIsToggledDirect = false;

        if (m_bIsActive)
        {
            DeactivateVON(m_eVONType);

            // The key-up can send a held F3 choice (EC29_ApplyPendingTier), which changes the tier a
            // stock component resolves to.
            comp = EC29_ResolveTransmitTier(requested);
            if (!comp)
                return false;
        }

        SetVONComponent(comp);

        if (wasDirectActive && wasDirectToggled)
            SetVONProximityToggle(true);

        // Reports whether it actually took, rather than assuming - the whole point of this
        // method is that the naive version silently did not. A false return after a game update
        // is the tripwire that vanilla's protected members changed underneath us.
        return m_VONComp == comp;
    }

    //! ------------------------------------------------------------------------------------------
    //! VANILLA RADIO/DIRECT TRANSMIT IS REMOVED WHILE SPECTATING - the
    //! capability, not one key binding. A spectator has the service's own push-to-talk, which
    //! drives capture directly; vanilla's VON actions are a SECOND, parallel route to the same
    //! microphone and radio that the spectator system never asked for - it transmits on whatever
    //! entry vanilla picked, and double-tap could cycle radio nets straight past everything the
    //! service set up. ALL FIVE vanilla VON actions are blocked, not just the transmit ones: the
    //! two direct-speech blocks are belt and braces over the usability lock (concealment must
    //! not DEPEND on one mechanism holding), and the cycle/long-range blocks close the
    //! net-change route.
    //!
    //! The gate is DERIVED PER CALL from the service's own spectating state, never latched -
    //! see EC29_SpectatorVonService. It does not depend on what the player controls, which is
    //! nothing at all once a spectator system takes their entity away. For everyone else this is one check and
    //! then straight into vanilla; the blocks only ever SHORT-CIRCUIT, so whatever the rest of
    //! the modded chain does still happens exactly as it would have for living players.
    //! Signatures must match vanilla EXACTLY, including the default argument, or the override is
    //! rejected at compile time.
    //!
    //! NOTE the asymmetry with the service's own machinery: EC29_SelectVonComponent calls
    //! SetVONProximityToggle, which is a DIFFERENT method from ActionVONProximityToggle - the
    //! action is the input handler, the setter is the state change. Blocking the actions does
    //! not disturb the tier swap.
    //! ------------------------------------------------------------------------------------------
    override protected void ActionVONBroadcast(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        // The alternate-channel key is Left Ctrl + Caps Lock by default, and Caps Lock alone is
        // vanilla's radio push-to-talk - so the combo also raises this action. Only the START is
        // swallowed (the alternate poll in Update keys the alternate net instead); the release
        // always reaches vanilla, which never refuses to stop a transmission.
        if (reason != EActionTrigger.UP && EC29_IsAlternateKeyClaimed())
            return;

        super.ActionVONBroadcast(value, reason);
    }

    override protected void ActionVONLongRangeToggle(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        // Vanilla binds the long-range toggle to the same Left Ctrl + Caps Lock. While a player
        // has an alternate channel set, the combo belongs to alternate transmit; with none set it
        // is vanilla's toggle exactly as before.
        if (EC29_IsAlternateKeyClaimed())
            return;

        super.ActionVONLongRangeToggle(value, reason);
    }

    //! True while the alternate-transmit input is held AND there is an alternate channel for it
    //! to key. Derived from the action, not from raw keys, so it follows a player's rebind: move
    //! alternate transmit off Ctrl+Caps in the keybind menu and vanilla gets both keys back.
    protected bool EC29_IsAlternateKeyClaimed()
    {
        if (EC29_CoexistenceGuard.ShouldYieldRadio() || !m_InputManager)
            return false;

        if (m_InputManager.GetActionValue("EC29_AlternateChannel") <= 0)
            return false;

        return EC29_RadioState.GetInstance().EarSettings().GetAlternateFrequency() >= 0;
    }

    override protected void ActionVONProximity(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        super.ActionVONProximity(value, reason);
    }

    override protected void ActionVONProximityToggle(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        // Spectator block first - before the toggle beeps below, so a blocked press makes no
        // sound at all instead of beeping over a refused action.
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        // Chain hygiene: still forward to super when we have nothing to do, so a
        // third mod's override further down the modded chain keeps running.
        if (!m_VONComp)
        {
            super.ActionVONProximityToggle(value, reason);
            return;
        }

        bool wasToggled = m_bIsToggledDirect;

        super.ActionVONProximityToggle(value, reason);

        if (EC29_CoexistenceGuard.ShouldYieldRadio())
            return;

        if (m_bIsToggledDirect && !wasToggled)
        {
            if (m_AudioHandleLocalOn != 0 && AudioSystem.IsSoundPlayed(m_AudioHandleLocalOn))
                AudioSystem.TerminateSound(m_AudioHandleLocalOn);

            m_AudioHandleLocalOn = AudioSystem.PlaySound(EC29_SOUND_LOCAL_ON);
        }
        else if (!m_bIsToggledDirect && wasToggled)
        {
            if (m_AudioHandleLocalOff != 0 && AudioSystem.IsSoundPlayed(m_AudioHandleLocalOff))
                AudioSystem.TerminateSound(m_AudioHandleLocalOff);

            m_AudioHandleLocalOff = AudioSystem.PlaySound(EC29_SOUND_LOCAL_OFF);
        }
    }

    override protected void ActionVONTransceiverCycle(float value, EActionTrigger reason = EActionTrigger.UP)
    {
        // Spectator block first - before the cycle sound, so a blocked press does not play
        // feedback for an action that will not happen.
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        if (reason == EActionTrigger.DOWN && !EC29_CoexistenceGuard.ShouldYieldRadio())
        {
            if (m_AudioHandleCycle != 0 && AudioSystem.IsSoundPlayed(m_AudioHandleCycle))
                AudioSystem.TerminateSound(m_AudioHandleCycle);

            m_AudioHandleCycle = AudioSystem.PlaySound(EC29_SOUND_CYCLE);
        }

        super.ActionVONTransceiverCycle(value, reason);
    }

    override void Update(float timeSlice)
    {
        super.Update(timeSlice);

        if (!m_bEC29_RadioCheckPlayed)
            EC29_TryPlayRadioCheck();

        // Coexistence: a known conflicting VON mod polls the same default keys; ours yields.
        if (EC29_CoexistenceGuard.ShouldYieldRadio())
            return;

        // Original bind behavior: radio actions are frame-polled exactly as the
        // absorbed implementation did - PTT by action value, menu actions only
        // while the radial menu is open. Polling keeps these keys inert in every
        // other input situation, which is what keeps them conflict-free against
        // vanilla uses of the same physical keys.
        // Uses the member vanilla Init already resolved instead of re-fetching
        // the manager from the game every frame.
        InputManager inputMgr = m_InputManager;
        if (!inputMgr)
            return;

        // Spectator block placement is asymmetric ON PURPOSE. The alternate-PTT poll is an edge
        // detector over a latched state (m_bAlternatePTTActive), not a stateless action - and the
        // spectator gate, unlike the session-constant coexistence yield above, is derived per
        // frame and can flip TRUE mid-hold when a player enters spectate with the key down.
        // A whole-tail early-return here would strand the latch: the release edge would never be
        // seen, the saved primary entry never restored, and the transmitting-on-alternate flag
        // (and its CYAN HUD state) stuck for the entire spectate. So only the START edge is
        // gated - closing the documented action-block bypass - while the END edge always runs,
        // which is exactly the pre-absorption behavior (the poll ran through death and cleaned
        // the latch on release).
        float altValue = inputMgr.GetActionValue("EC29_AlternateChannel");
        if (altValue > 0 && !m_bAlternatePTTActive)
        {
            if (!EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions() && !EC29_IsIncapacitatedVoice())
                OnAlternatePTTStart();
        }
        else if (altValue <= 0 && m_bAlternatePTTActive)
        {
            OnAlternatePTTEnd();
        }

        // The radial-menu actions are stateless per-press handlers, so the blanket gate is safe
        // here - and while spectating they are all meaningless at best.
        if (EC29_SpectatorVonService.EC29_ShouldBlockVanillaVonActions())
            return;

        if (m_VONMenu && m_VONMenu.GetRadialMenu() && m_VONMenu.GetRadialMenu().IsOpened())
        {
            if (inputMgr.GetActionTriggered("EC29_VONRoutingAction"))
                OnEarRoutingToggle();

            if (inputMgr.GetActionTriggered("EC29_SetFrequencyAction"))
                OnSetFrequencyPressed();

            if (inputMgr.GetActionTriggered("EC29_VONBeepTypeAction"))
                OnBeepTypeToggle();

            if (inputMgr.GetActionTriggered("EC29_VolumeUp"))
                OnVolumeAdjust(1);

            if (inputMgr.GetActionTriggered("EC29_VolumeDown"))
                OnVolumeAdjust(-1);

            if (inputMgr.GetActionTriggered("EC29_AlternateChannelAction"))
                OnAlternateChannelToggle();
        }
    }

    protected void OnEarRoutingToggle()
    {
        SCR_RadialMenu radialMenu = m_VONMenu.GetRadialMenu();
        if (!radialMenu)
            return;

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(radialMenu.GetSelectionEntry());
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();
        settings.CycleRouting(transceiver);

        radialMenu.UpdateEntries();
    }

    protected void OnBeepTypeToggle()
    {
        SCR_RadialMenu radialMenu = m_VONMenu.GetRadialMenu();
        if (!radialMenu)
            return;

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(radialMenu.GetSelectionEntry());
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();
        EC29_EBeepType next = settings.CycleBeepType(transceiver);

        // With the master switch ON, the preview tone plus the radial label are
        // the confirmation - no popup. Master OFF previews as silence, so the
        // popup carries the state and points at the switch (the original
        // "K does nothing" fail-safe, now only where it is still needed).
        EC29_RadioBeepHelper.PlayPreview(transceiver);

        if (!EC29_RadioBeepHelper.EC29_AreBeepsEnabled())
        {
            string styleText = settings.GetBeepTypeDisplayText(next);
            SCR_PopUpNotification.GetInstance().PopupMsg("Radio beep style: " + styleText, 4, "Radio beeps are OFF - enable them in Settings > Audio > 29th ID");
        }

        radialMenu.UpdateEntries();
    }

    protected void OnSetFrequencyPressed()
    {
        SCR_RadialMenu radialMenu = m_VONMenu.GetRadialMenu();
        if (!radialMenu)
            return;

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(radialMenu.GetSelectionEntry());
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        // Never retune another system's net (the spectator net, an admin-only net) - a changed
        // frequency breaks that system until its owner rebuilds it.
        if (EC29_CoexistenceGuard.EC29_IsSpecialNet(transceiver))
            return;

        EC29_FrequencyDialog.OpenFor(transceiver, radioEntry);
    }

    protected void OnVolumeAdjust(float value)
    {
        SCR_RadialMenu radialMenu = m_VONMenu.GetRadialMenu();
        if (!radialMenu)
            return;

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(radialMenu.GetSelectionEntry());
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();

        float delta;
        if (value > 0)
            delta = 0.1;
        else
            delta = -0.1;

        settings.AdjustVolume(transceiver, delta);
        radialMenu.UpdateEntries();
    }

    protected void OnAlternateChannelToggle()
    {
        SCR_RadialMenu radialMenu = m_VONMenu.GetRadialMenu();
        if (!radialMenu)
            return;

        SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(radialMenu.GetSelectionEntry());
        if (!radioEntry)
            return;

        BaseTransceiver transceiver = radioEntry.GetTransceiver();
        if (!transceiver)
            return;

        // The alternate-PTT poll bypasses other mods' action-level transmit
        // blocks, so marking a special net as alternate would hand spectators
        // a transmit route their own mod deliberately removed.
        if (EC29_CoexistenceGuard.EC29_IsSpecialNet(transceiver))
            return;

        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();
        settings.ToggleAlternate(transceiver);
        radialMenu.UpdateEntries();
    }

    protected void OnAlternatePTTStart()
    {
        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();
        int altFrequency = settings.GetAlternateFrequency();

        if (altFrequency < 0)
            return;

        SCR_VONEntryRadio altEntry = FindEntryByFrequency(altFrequency);
        if (!altEntry)
            return;

        // Belt-and-braces with the toggle-side gate: never key a special net.
        if (EC29_CoexistenceGuard.EC29_IsSpecialNet(altEntry.GetTransceiver()))
            return;

        m_bAlternatePTTActive = true;
        settings.SetTransmittingOnAlternate(true);
        if (EC29_Debug.VERBOSE)
            PrintFormat("[EC29-DBG][RadioAlt] Alternate PTT START on freq %1 (primary entry saved)", altFrequency);

        m_SavedPrimaryEntry = m_ActiveEntry;
        m_ActiveEntry = altEntry;
        ActivateVON(EVONTransmitType.CHANNEL);
    }

    protected void OnAlternatePTTEnd()
    {
        if (!m_bAlternatePTTActive)
            return;

        EC29_RadioEarSettings settings = EC29_RadioState.GetInstance().EarSettings();
        settings.SetTransmittingOnAlternate(false);
        m_bAlternatePTTActive = false;
        if (EC29_Debug.VERBOSE)
            Print("[EC29-DBG][RadioAlt] Alternate PTT END (primary entry restored)");

        DeactivateVON(EVONTransmitType.CHANNEL);

        if (m_SavedPrimaryEntry)
        {
            m_ActiveEntry = m_SavedPrimaryEntry;
            m_SavedPrimaryEntry = null;
        }
    }

    protected SCR_VONEntryRadio FindEntryByFrequency(int frequency)
    {
        if (frequency < 0)
            return null;

        array<ref SCR_VONEntry> entries = {};
        GetVONEntries(entries);

        foreach (SCR_VONEntry entry : entries)
        {
            SCR_VONEntryRadio radioEntry = SCR_VONEntryRadio.Cast(entry);
            if (radioEntry)
            {
                BaseTransceiver transceiver = radioEntry.GetTransceiver();
                if (transceiver && transceiver.GetFrequency() == frequency)
                    return radioEntry;
            }
        }

        return null;
    }
}
