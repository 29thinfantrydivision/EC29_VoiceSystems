//! RHS Status Quo's hearing model is switched off (HQ decision): no tinnitus and no loss of volume,
//! with or without hearing protection worn. Needs RHS Status Quo loaded (addon.gproj dependency
//! 595F2BF2F44836FB).
modded class RHS_HearingManager
{
	//------------------------------------------------------------------------------------------------
	//! Replaces the RHS per-frame update, which is the one place every hearing effect is decided.
	//! Kept from RHS: the clock and the worn-protection refresh (the level UI reads them) and the
	//! dynamic range of powered protection. Removed: noise exposure, the ringing tone, the muffled
	//! hearing ramp, passive attenuation and the limiter. The vanilla explosion tinnitus is held off
	//! in both cases; RHS itself only did that while protection was worn.
	override protected void Update()
	{
		int tick = System.GetTickCount();
		float timeSlice = Math.Clamp((tick - m_iLastTick) * 0.001, 0, 0.25);
		m_iLastTick = tick;
		m_fTime += timeSlice;

		m_fRefreshTimer -= timeSlice;
		if (m_fRefreshTimer <= 0)
		{
			m_fRefreshTimer = 0.5;
			RefreshProtection();
		}

		// Shots and blasts are still reported to RHS; nothing is done with them.
		m_aPendingTimes.Clear();
		m_aPendingLevels.Clear();
		m_fPeakDb = 0;
		m_fExposure = 0;
		m_fLimiterGain = 1;
		m_fMuffle = 0;
		m_fMuffleTarget = 0;

		SuppressTinnitus(true);

		RHS_HearingProtectionComponentClass data;
		if (m_Protection && m_Protection.GetLevel() > 0)
			data = m_Protection.GetData();

		if (data)
			OverrideDynamicRange(true, data.GetDynamicRange());
		else
			OverrideDynamicRange(false, 0);

		ApplyVolume(1);
	}

	//------------------------------------------------------------------------------------------------
	//! Backup for the above. Every RHS write to the SFX master bus goes through here; if one ever
	//! lands (the destructor restoring 1, or a future RHS path), the earplugs take the value and
	//! re-apply the plug factor in the same call, so the bus never holds an un-plugged value.
	override protected void ApplyVolume(float volume)
	{
		// super is cache-gated: it only writes the bus when its applied value changes.
		float before = m_fAppliedVolume;
		super.ApplyVolume(volume);
		if (m_fAppliedVolume == before)
			return;

		EC29_Earplugs_System earplugs = EC29_Earplugs_System.Instance;
		if (earplugs)
			earplugs.OnExternalSFXWrite(volume);
	}
}
