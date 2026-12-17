//------------------------------------------------------------------------------------------------
//! Modded SCR_VonDisplay that
//!  - hides incoming direct VoN transmission entries based on faction (friendly /
//!    enemy filtering),
//!  - hides incoming direct entries based on the speaker's voice mode + distance
//!    so the UI stays consistent with audibility (whisper out of range -> no
//!    "INCOMING" indicator that would leak position),
//!  - optionally suppresses the (Role) text in brackets next to each transmission,
//!  - optionally rewrites enemy names / colors them by faction.
//!
//! All toggles are server-driven via EC29_VONSettingsComponent (which mirrors the
//! mission header). No per-prefab Attributes — single source of truth.
modded class SCR_VonDisplay
{
	// The mission's own m_bShowEnemyNames, captured before we ever touch it - see OnReceive.
	protected bool m_bEC29_StockShowEnemyNames;
	protected bool m_bEC29_StockEnemyNamesCaptured;

	//! Whether the own voice came from the body at the last capture - see OnCapture.
	protected bool m_bEC29_OwnVoiceFromBody;

	//------------------------------------------------------------------------------------------------
	//! The own outgoing label shows only while the voice comes from the body (EC29_IsOwnVoiceFromBody).
	//! Vanilla re-updates the outgoing entry only on activation, device or frequency change, so a
	//! switch to or from the editor camera mid-entry is caught here, on the next captured packet.
	override event void OnCapture(BaseTransceiver transmitter)
	{
		bool fromBody = EC29_IsOwnVoiceFromBody();
		if (fromBody != m_bEC29_OwnVoiceFromBody)
		{
			m_bEC29_OwnVoiceFromBody = fromBody;
			if (m_OutTransmission)
				m_OutTransmission.m_bForceUpdate = true;
		}

		super.OnCapture(transmitter);
	}

	//------------------------------------------------------------------------------------------------
	//! True when the own voice comes from the controlled character, not from an editor camera or a
	//! spectator ear: only then does the own voice level name a range anyone hears.
	protected bool EC29_IsOwnVoiceFromBody()
	{
		return m_VONController && m_VONController.EC29_IsTransmittingFromBody();
	}

	//------------------------------------------------------------------------------------------------
	//! The mode the own labels name: a choice already sent to the server (the tier switched with it)
	//! until its replicated confirmation arrives, otherwise the replicated mode.
	protected EC29_EVoiceRange EC29_OwnLabelMode(notnull SCR_VoNComponent ownVon)
	{
		if (m_VONController && m_VONController.EC29_GetSentVoiceChoice() >= 0)
			return m_VONController.EC29_GetSentVoiceChoice();

		return ownVon.EC29_GetVoiceRange();
	}

	//------------------------------------------------------------------------------------------------
	//------------------------------------------------------------------------------------------------
	//! Mark every active transmission for re-update so UpdateTransmission re-runs and
	//! refreshes the WHISPER / YELLING channel label. Called when any player's voice
	//! mode changes (replicated via SCR_VoNComponent's RplProp).
	void EC29_ForceRefreshAllTransmissions()
	{
		if (EC29_Debug.VERBOSE)
			Print("[EC29-DBG][VonOverlay] Refreshing transmission labels after voice-mode change", LogLevel.NORMAL);
		if (m_OutTransmission)
			m_OutTransmission.m_bForceUpdate = true;

		if (!m_aTransmissionMap)
			return;

		foreach (int playerId, TransmissionData data : m_aTransmissionMap)
		{
			if (data)
				data.m_bForceUpdate = true;
		}
	}

	//------------------------------------------------------------------------------------------------
	override event void OnReceive(int playerId, bool isSenderEditor, BaseTransceiver receiver, int frequency, float quality)
	{
		if (!m_wRoot || m_bIsVONUIDisabled)
			return;

		// SPECTATORS ONLY, and it has to reach vanilla's own flag. With m_bShowEnemyNames off (a
		// player-controller prefab override in the field) vanilla drops enemy DIRECT transmissions
		// from the overlay before UpdateTransmission returns, so the name refresh below never gets
		// a chance and a spectator - who has no faction and is meant to see everyone - loses the
		// whole entry.
		//
		// TRACKED, NEVER LATCHED. The mission's own value is captured once and restored the moment
		// spectating ends: a living player's overlay must show exactly what the mission configured,
		// so this cannot become a way for the spectator feature to change what the living see.
		if (!m_bEC29_StockEnemyNamesCaptured)
		{
			m_bEC29_StockEnemyNamesCaptured = true;
			m_bEC29_StockShowEnemyNames = m_bShowEnemyNames;
		}

		m_bShowEnemyNames = m_bEC29_StockShowEnemyNames || SCR_VoNComponent.EC29_IsSpectatingListener();

		// Only direct (proximity) transmissions get the faction / range filtering;
		// radio messages should display normally regardless of distance.
		// A spectating listener is exempt like an opened editor: it has no faction stance to
		// filter by and its hearing is not where its controlled entity is.
		if (!receiver && !isSenderEditor && !IsLocalEditorOpened_C() && !SCR_VoNComponent.EC29_IsSpectatingListener())
		{
			if (ShouldHideDirectIncoming_C(playerId) || EC29_ShouldHideOutOfRange(playerId))
			{
				if (m_aTransmissionMap)
				{
					TransmissionData existing = m_aTransmissionMap.Get(playerId);
					if (existing)
						existing.HideTransmission();
				}

				return;
			}
		}

		super.OnReceive(playerId, isSenderEditor, receiver, frequency, quality);

		// Vanilla's incoming OnReceive only re-runs UpdateTransmission on device / freq /
		// active changes - it ignores m_bForceUpdate (only the outgoing path checks that).
		// We need force-update on incoming so the WHISPER / YELLING label refreshes when
		// the speaker cycles modes mid-transmission.
		if (m_aTransmissionMap)
		{
			TransmissionData data = m_aTransmissionMap.Get(playerId);

			// Labels are re-decided every packet, because what they depend on moves mid-entry without
			// vanilla refreshing anything. Only entries vanilla kept active this packet: a filtered
			// (hidden) entry never stores the decision, so refreshing it would re-run
			// UpdateTransmission every packet.
			if (data && !data.m_bIsAdditional && data.m_bIsActive)
				EC29_RefreshIncomingEntry(data, isSenderEditor);

			if (data && data.m_bForceUpdate)
			{
				// Mirror vanilla OnReceive: a transmission UpdateTransmission filters out
				// must be hidden, not left half-updated on screen.
				if (!UpdateTransmission(data, receiver, frequency, true))
					data.HideTransmission();
			}
		}
	}

	//------------------------------------------------------------------------------------------------
	override protected bool UpdateTransmission(TransmissionData data, BaseTransceiver radioTransceiver, int frequency, bool IsReceiving)
	{
		bool result = super.UpdateTransmission(data, radioTransceiver, frequency, IsReceiving);
		if (!result)
			return false;

		// Radio overlay: outgoing entries show CYAN frequency while the alternate
		// channel is keyed, WHITE otherwise (the reset un-cyans after alt-PTT release).
		// EC29 never colors m_wFrequency, so this owns that widget exclusively.
		// Coexistence: when a known conflicting VON mod is co-loaded its display
		// logic owns this widget - our WHITE reset would erase its indicator.
		if (!IsReceiving && radioTransceiver && !EC29_CoexistenceGuard.ShouldYieldRadio() && data && data.m_Widgets && data.m_Widgets.m_wFrequency)
		{
			EC29_RadioEarSettings earSettings = EC29_RadioState.GetInstance().EarSettings();
			if (earSettings.IsTransmittingOnAlternate())
				data.m_Widgets.m_wFrequency.SetColor(Color.FromInt(Color.CYAN));
			else
				data.m_Widgets.m_wFrequency.SetColor(Color.FromInt(Color.WHITE));
		}

		if (!data || data.m_bIsAdditional)
			return result;

		EC29_VONSettingsComponent settings = EC29_VONSettingsComponent.GetInstance();
		if (!settings)
			return result;

		// Customizations that only apply to incoming transmissions (other people's audio).
		if (IsReceiving)
		{
			// Hide the "(Role)" bracket text entirely if configured.
			if (settings.GetHideRoleInVonOverlay() && data.m_Widgets && data.m_Widgets.m_wRole)
			{
				data.m_Widgets.m_wRole.SetText(string.Empty);
				data.m_Widgets.m_wRole.SetVisible(false);
			}

			if (settings.GetAlwaysShowEnemyNames())
				UpdateTransmissionName_C(data);

			if (settings.GetEnableVonFactionNameColoring())
				ApplyFactionColorToName_C(data);
		}

		// Voice-mode label in the channel slot. Applies to BOTH directions when sending
		// direct (radioTransceiver == null): the local speaker sees their own mode the
		// same way they see PLATOON when broadcasting on platoon frequency, and listeners
		// see the speaker's mode for incoming direct audio.
		if (settings.GetShowVoiceModeInOverlay() && !radioTransceiver)
			ApplyVoiceModeLabel_C(data, IsReceiving);

		// Radio: only the transmitter sees their own voice level (the tier still decides how far
		// bystanders hear them while they key). Incoming radio entries are left alone, so nobody
		// else learns it.
		if (settings.GetShowVoiceModeInOverlay() && radioTransceiver && !IsReceiving)
			EC29_ApplyRadioVoiceModeLabel(data);

		return result;
	}

	//------------------------------------------------------------------------------------------------
	//! Asks for a re-update of an incoming entry when its voice-level label should change.
	//! \param isSenderEditor this packet's flag; vanilla refreshes the entry's copy only when the entry
	//!                       starts or its radio / frequency changes, and a Game Master moving between
	//!                       body and editor changes neither - their label would follow the wrong
	//!                       voice until the entry faded.
	protected void EC29_RefreshIncomingEntry(TransmissionData data, bool isSenderEditor)
	{
		if (data.m_bIsSenderEditor != isSenderEditor)
		{
			data.m_bIsSenderEditor = isSenderEditor;
			data.m_bForceUpdate = true;
		}
	}

	//------------------------------------------------------------------------------------------------
	//! Show the speaker's voice mode in the channel slot for direct (proximity) transmissions.
	//! All three levels are tagged, NORMAL included.
	//! \param IsReceiving true for incoming - resolve speaker via data.m_iPlayerID;
	//!                    false for outgoing - resolve speaker via the local PlayerController.
	protected void ApplyVoiceModeLabel_C(TransmissionData data, bool IsReceiving)
	{
		if (!data || !data.m_Widgets || !data.m_Widgets.m_wChannelText || !data.m_Widgets.m_wChannelFrame)
			return;

		// A voice from the editor camera (a Game Master, or a spectator) is on no tier: the body's
		// mode would name a range nobody hears it at. Covers the speaker's own entry and listeners'.
		bool fromEditor;
		if (IsReceiving)
			fromEditor = data.m_bIsSenderEditor;
		else
			fromEditor = !EC29_IsOwnVoiceFromBody();

		if (fromEditor)
		{
			data.m_Widgets.m_wChannelFrame.SetVisible(false);
			return;
		}

		SCR_VoNComponent senderVon;
		if (IsReceiving)
		{
			senderVon = SCR_VoNComponent.EC29_GetVoNForPlayer(data.m_iPlayerID);
		}
		else
		{
			// The stock component carries the mode; the transmitting one is a tier (EC29_VoiceTiers.c).
			PlayerController localPc = GetGame().GetPlayerController();
			if (localPc)
				senderVon = EC29_VoiceTiers.StockVoN(localPc.GetControlledEntity());
		}

		if (!senderVon)
		{
			data.m_Widgets.m_wChannelFrame.SetVisible(false);
			return;
		}

		EC29_EVoiceRange mode;
		if (IsReceiving)
			mode = senderVon.EC29_GetVoiceRange();
		else
			mode = EC29_OwnLabelMode(senderVon);

		string label;
		switch (mode)
		{
			case EC29_EVoiceRange.WHISPER: label = "#EC29-VON_Mode_Whisper"; break;
			case EC29_EVoiceRange.NORMAL:  label = "#EC29-VON_Mode_Normal"; break;
			case EC29_EVoiceRange.YELL:    label = "#EC29-VON_Mode_Yelling"; break;
		}

		if (label.IsEmpty())
		{
			data.m_Widgets.m_wChannelFrame.SetVisible(false);
			return;
		}

		data.m_Widgets.m_wChannelText.SetText(label);
		data.m_Widgets.m_wChannelFrame.SetVisible(true);
	}

	//------------------------------------------------------------------------------------------------
	//! Outgoing radio entry: show the local speaker's voice level in the channel slot. All three
	//! levels are named here, NORMAL included - on the radio there is no quiet default to infer.
	//! Vanilla may already have put a channel name there (PLATOON, a task name); the level is
	//! appended to it. super.UpdateTransmission rewrites the slot on every refresh, so the text
	//! never accumulates.
	protected void EC29_ApplyRadioVoiceModeLabel(TransmissionData data)
	{
		if (!data || !data.m_Widgets || !data.m_Widgets.m_wChannelText || !data.m_Widgets.m_wChannelFrame)
			return;

		// Talking from the editor camera: no tier, so the body's mode would lie. Vanilla's own
		// channel text stays.
		if (!EC29_IsOwnVoiceFromBody())
			return;

		PlayerController localPc = GetGame().GetPlayerController();
		if (!localPc)
			return;

		// The stock component carries the mode; the transmitting one is a tier (EC29_VoiceTiers.c).
		SCR_VoNComponent senderVon = EC29_VoiceTiers.StockVoN(localPc.GetControlledEntity());
		if (!senderVon)
			return;

		string label;
		switch (EC29_OwnLabelMode(senderVon))
		{
			case EC29_EVoiceRange.WHISPER: label = "#EC29-VON_Mode_Whisper"; break;
			case EC29_EVoiceRange.NORMAL:  label = "#EC29-VON_Mode_Normal"; break;
			case EC29_EVoiceRange.YELL:    label = "#EC29-VON_Mode_Yelling"; break;
		}

		if (label.IsEmpty())
			return;

		if (data.m_Widgets.m_wChannelFrame.IsVisible())
			data.m_Widgets.m_wChannelText.SetTextFormat("%1 - %2", data.m_Widgets.m_wChannelText.GetText(), label);
		else
			data.m_Widgets.m_wChannelText.SetText(label);

		data.m_Widgets.m_wChannelFrame.SetVisible(true);
	}

	//------------------------------------------------------------------------------------------------
	//! Hide the overlay entry when the speaker is outside the outer range of the tier they are
	//! transmitting on - the same visual gate the nametag uses (EC29_VONSettingsComponent).
	protected bool EC29_ShouldHideOutOfRange(int senderPlayerId)
	{
		EC29_VONSettingsComponent settings = EC29_VONSettingsComponent.GetInstance();
		if (!settings)
			return false;

		PlayerController localPc = GetGame().GetPlayerController();
		if (!localPc)
			return false;

		IEntity listener = localPc.GetControlledEntity();
		if (!listener)
			return false;

		return !settings.IsAudibleForListener(senderPlayerId, listener);
	}

	//------------------------------------------------------------------------------------------------
	protected bool ShouldHideDirectIncoming_C(int senderPlayerId)
	{
		EC29_VONSettingsComponent settings = EC29_VONSettingsComponent.GetInstance();
		if (!settings)
			return false;

		bool hideFriendly = settings.GetHideFriendlyDirectIncoming();
		bool hideEnemy    = settings.GetHideEnemyDirectIncoming();

		if (!hideFriendly && !hideEnemy)
			return false;

		if (m_bIsVONDirectDisabled)
			return true;

		SCR_FactionManager factionMgr = SCR_FactionManager.Cast(GetGame().GetFactionManager());
		if (!factionMgr)
			return false;

		PlayerController controller = GetGame().GetPlayerController();
		if (!controller)
			return false;

		int controlledId = controller.GetPlayerId();
		if (!controlledId)
			return false;

		Faction localFaction = factionMgr.SGetPlayerFaction(controlledId);
		Faction senderFaction = factionMgr.SGetPlayerFaction(senderPlayerId);

		if (!localFaction || !senderFaction)
			return false;

		bool isEnemy = localFaction.IsFactionEnemy(senderFaction);

		if (isEnemy)
			return hideEnemy;

		return hideFriendly;
	}

	//------------------------------------------------------------------------------------------------
	protected bool IsLocalEditorOpened_C()
	{
		SCR_EditorManagerCore editorCore = SCR_EditorManagerCore.Cast(SCR_EditorManagerCore.GetInstance(SCR_EditorManagerCore));
		if (!editorCore)
			return false;

		SCR_EditorManagerEntity editor = editorCore.GetEditorManager();
		if (!editor)
			return false;

		return editor.IsOpened();
	}

	//------------------------------------------------------------------------------------------------
	protected void ApplyFactionColorToName_C(TransmissionData data)
	{
		if (!data || !data.m_Widgets || !data.m_Widgets.m_wName)
			return;

		SCR_Faction faction = SCR_Faction.Cast(data.m_Faction);
		if (!faction)
			return;

		data.m_Widgets.m_wName.SetColor(Color.FromInt(faction.GetFactionColor().PackToInt()));
	}

	//------------------------------------------------------------------------------------------------
	protected void UpdateTransmissionName_C(TransmissionData data)
	{
		if (!data || !data.m_Widgets || !data.m_Widgets.m_wName)
			return;

		data.m_Entity = GetGame().GetPlayerManager().GetPlayerControlledEntity(data.m_iPlayerID);

		SCR_PossessingManagerComponent possMgr = SCR_PossessingManagerComponent.GetInstance();
		if (data.m_Entity && possMgr && possMgr.IsPossessing(data.m_iPlayerID))
		{
			SCR_CharacterIdentityComponent scrCharIdentity = SCR_CharacterIdentityComponent.Cast(
				data.m_Entity.FindComponent(SCR_CharacterIdentityComponent)
			);

			if (scrCharIdentity)
			{
				string name;
				array<string> nameParams = {};
				scrCharIdentity.GetFormattedFullName(name, nameParams);

				if (nameParams && nameParams.Count() >= 3)
					data.m_Widgets.m_wName.SetTextFormat(name, nameParams[0], nameParams[1], nameParams[2]);
				else
					data.m_Widgets.m_wName.SetText(name);
			}
			else
			{
				CharacterIdentityComponent charIdentity = CharacterIdentityComponent.Cast(
					data.m_Entity.FindComponent(CharacterIdentityComponent)
				);

				if (charIdentity && charIdentity.GetIdentity())
					data.m_Widgets.m_wName.SetText(charIdentity.GetIdentity().GetName());
				else
					data.m_Widgets.m_wName.SetText(SCR_PlayerNamesFilterCache.GetInstance().GetPlayerDisplayName(data.m_iPlayerID));
			}
		}
		else
		{
			data.m_Widgets.m_wName.SetText(SCR_PlayerNamesFilterCache.GetInstance().GetPlayerDisplayName(data.m_iPlayerID));
		}

		data.m_Widgets.m_wName.SetVisible(true);
	}
}
