//! Vanilla tinnitus forced off for everyone; RHS ringing is off in EC29_RHS_HearingHook.c.
modded class SCR_SoundManagerModule
{
	//------------------------------------------------------------------------------------------------
	//! Vanilla sets the "GTinnitus" audio signal from the player's setting; here it is always 0.
	//! The vanilla index field is private, so the signal is looked up by its public name.
	override protected void SetTinnitusSignalValue()
	{
		GameSignalsManager signals = GetGame().GetSignalsManager();
		if (!signals)
			return;

		signals.SetSignalValue(signals.AddOrFindSignal(G_TINNITUS_SIGNAL_NAME), 0);
	}
}
