//------------------------------------------------------------------------------------------------
//! The spectator-voice flag lives on the manager entity: other players' controllers do not exist
//! on a client, but every manager does (RplComponent, streaming disabled). The server sets it
//! (EC29_SpectatorVoiceController); SCR_VoNComponent.IsEntityActiveEditor reads it on any machine.
//------------------------------------------------------------------------------------------------
modded class SCR_EditorManagerEntity
{
	[RplProp()]
	protected bool m_bEC29_SpectatorVoice;

	//! This client's own Open() has moved the voice onto this manager's component and the open has
	//! not finished yet (EC29_OnOpenedOwner clears it). EC29_OnClosedOwner leaves the voice alone
	//! meanwhile: a close finishing then belongs to an earlier close, not to this open.
	protected bool m_bEC29_LocalOpenPending;

	//! EC29_OnOpenedOwner / EC29_OnClosedOwner are registered (owner only, once - see Open).
	protected bool m_bEC29_OwnerEventsHooked;

	//! How long a local open may stay unanswered before EC29_OnOpenTimeout gives up on it. Far
	//! beyond a round trip: the server either opens the editor or never answers (it ignores an
	//! open for an editor it already reads open, and refuses one it may not open).
	protected static const int EC29_OPEN_PENDING_TIMEOUT_MS = 10000;

	//------------------------------------------------------------------------------------------------
	bool EC29_IsSpectatorVoice()
	{
		return m_bEC29_SpectatorVoice;
	}

	//------------------------------------------------------------------------------------------------
	//! Server only.
	void EC29_SetSpectatorVoice(bool enable)
	{
		if (m_bEC29_SpectatorVoice == enable)
			return;

		m_bEC29_SpectatorVoice = enable;
		Replication.BumpMe();
	}

	//------------------------------------------------------------------------------------------------
	//! A GAME MASTER GETS THE SPECTATOR TRANSCEIVER IN THEIR VOICE MENU whether we like it or not:
	//! vanilla's Open() walks every transceiver on the manager radio and builds a VON entry for each.
	//! That is harmless now - the transceiver is PARKED on 28000 unless this player is spectating
	//! (EC29_SpectatorVonService), so the entry is a channel with nobody on it.
	//!
	//! The mute stays as a second line, for the case where a park was missed. It is receive-side and
	//! restored on Close. Skipped while this player is spectating - the service owns that state then.
	//!
	//! On the owner, an open that vanilla goes through with (same checks: not opened, CanOpen) also
	//! hooks the owner events and marks the open pending (m_bEC29_LocalOpenPending). Open is the
	//! only place vanilla puts the voice on the editor's component, so hooking here covers every
	//! case where there is a voice to give back. Marked BEFORE super: re-opening while a close is
	//! still running makes vanilla finish that close - and invoke its OnClosed - inside Open, after
	//! the voice has already moved. Unmarked afterwards if the voice did not move after all.
	override void Open(bool showErrorNotification = true)
	{
		SCR_VONController vonController;
		SCR_VoNComponent editorVon;
		if (GetInstance() == this && !EC29_IsOpenedState() && CanOpen())
		{
			vonController = EC29_LocalVonController();
			editorVon = SCR_VoNComponent.Cast(FindComponent(SCR_VoNComponent));
			if (vonController && editorVon)
			{
				EC29_HookOwnerEvents();
				EC29_SetLocalOpenPending(true);
			}
		}

		super.Open(showErrorNotification);

		if (vonController && editorVon && !vonController.EC29_IsVoiceOn(editorVon))
			EC29_SetLocalOpenPending(false);

		if (!IsOpened() || EC29_RadioState.GetInstance().SpectatorVon().IsSpectating())
			return;

		EC29_SetSpectatorNetMuted(true);
	}

	//------------------------------------------------------------------------------------------------
	override void Close(bool showErrorNotification = true, bool restoreCamera = true)
	{
		bool wasOpened = IsOpened();
		super.Close(showErrorNotification, restoreCamera);

		if (wasOpened && !IsOpened() && !EC29_RadioState.GetInstance().SpectatorVon().IsSpectating())
			EC29_SetSpectatorNetMuted(false);
	}

	//------------------------------------------------------------------------------------------------
	//! Not in EOnInit: nothing enables the INIT event for this entity. The invokers live on this
	//! entity, so nothing has to be removed later.
	protected void EC29_HookOwnerEvents()
	{
		if (m_bEC29_OwnerEventsHooked)
			return;

		m_bEC29_OwnerEventsHooked = true;
		GetOnOpened().Insert(EC29_OnOpenedOwner);
		GetOnClosed().Insert(EC29_OnClosedOwner);
	}

	//------------------------------------------------------------------------------------------------
	//! Vanilla's own opened flag, which Open and Toggle check. IsOpened reports the target state
	//! while a transition runs, and the flag itself is private.
	protected bool EC29_IsOpenedState()
	{
		if (IsInTransition())
			return !IsOpened();

		return IsOpened();
	}

	//------------------------------------------------------------------------------------------------
	//! Marks or clears a local open in flight. Marking arms EC29_OnOpenTimeout, so an open the
	//! server never answers cannot keep the flag - and the voice on the editor - for good.
	protected void EC29_SetLocalOpenPending(bool pending)
	{
		m_bEC29_LocalOpenPending = pending;
		GetGame().GetCallqueue().Remove(EC29_OnOpenTimeout);
		if (pending)
			GetGame().GetCallqueue().CallLater(EC29_OnOpenTimeout, EC29_OPEN_PENDING_TIMEOUT_MS, false);
	}

	//------------------------------------------------------------------------------------------------
	//! The server never answered a local open: the editor stays closed with the voice still on its
	//! component (vanilla Open moves it before asking). Gives it back. An operation still running
	//! may yet open the editor, so that waits for another round.
	protected void EC29_OnOpenTimeout()
	{
		if (!m_bEC29_LocalOpenPending || GetInstance() != this)
			return;

		if (IsInTransition())
		{
			GetGame().GetCallqueue().CallLater(EC29_OnOpenTimeout, EC29_OPEN_PENDING_TIMEOUT_MS, false);
			return;
		}

		m_bEC29_LocalOpenPending = false;
		if (EC29_IsOpenedState())
			return;

		SCR_VoNComponent editorVon = SCR_VoNComponent.Cast(FindComponent(SCR_VoNComponent));
		SCR_VONController vonController = EC29_LocalVonController();
		if (editorVon && vonController)
			vonController.EC29_ReturnVoiceFromEditor(editorVon);
	}

	//------------------------------------------------------------------------------------------------
	void ~SCR_EditorManagerEntity()
	{
		if (GetGame())
			GetGame().GetCallqueue().Remove(EC29_OnOpenTimeout);
	}

	//------------------------------------------------------------------------------------------------
	protected void EC29_OnOpenedOwner()
	{
		EC29_SetLocalOpenPending(false);
	}

	//------------------------------------------------------------------------------------------------
	//! Close() hands the voice back to the character only on the machine that runs it. When the
	//! SERVER closes this editor (a Game Master taking control of an AI, the last mode removed),
	//! this client only gets the close itself, and vanilla's possession handler skips its own
	//! hand-back while the editor still reads opened - the voice would stay on this manager's
	//! component for good. Runs when the close has finished on this client, however it started.
	//! An open arriving from the server while a close still runs makes vanilla finish that close
	//! (this call, with the opened flag already set) and then close again: the pending open is
	//! over, and the hand-back is left to the close that follows.
	protected void EC29_OnClosedOwner()
	{
		if (GetInstance() != this)
			return;

		if (EC29_IsOpenedState())
		{
			EC29_SetLocalOpenPending(false);
			return;
		}

		if (m_bEC29_LocalOpenPending)
			return;

		SCR_VoNComponent editorVon = SCR_VoNComponent.Cast(FindComponent(SCR_VoNComponent));
		SCR_VONController vonController = EC29_LocalVonController();
		if (editorVon && vonController)
			vonController.EC29_ReturnVoiceFromEditor(editorVon);
	}

	//------------------------------------------------------------------------------------------------
	protected SCR_VONController EC29_LocalVonController()
	{
		PlayerController pc = GetGame().GetPlayerController();
		if (!pc)
			return null;

		return SCR_VONController.Cast(pc.FindComponent(SCR_VONController));
	}

	//------------------------------------------------------------------------------------------------
	protected void EC29_SetSpectatorNetMuted(bool muted)
	{
		BaseRadioComponent radio = BaseRadioComponent.Cast(FindComponent(BaseRadioComponent));
		BaseTransceiver net = EC29_SpectatorVonService.SpectatorTransceiver(radio);
		if (net && net.IsMuted() != muted)
			net.SetMuteState(muted);
	}
}
