//! Drops RHS's "Cycle hearing protection" entry from the key binding menus: the hearing model is
//! off (EC29_RHS_HearingHook.c), so the key does nothing. Needs RHS Status Quo 0.17+.
class EC29_RHS_HearingKeybinds
{
	static const string CYCLE_ACTION = "RHS_HearingProtectionCycle";

	//------------------------------------------------------------------------------------------------
	//! Each menu tab creates a fresh config instance, so this runs on every tab open.
	static void RemoveCycleEntry(SCR_KeyBindingMenuConfig config)
	{
		if (!config || !config.m_KeyBindingCategories)
			return;

		foreach (SCR_KeyBindingCategory category : config.m_KeyBindingCategories)
		{
			if (!category || !category.m_KeyBindingEntries)
				continue;

			for (int i = category.m_KeyBindingEntries.Count() - 1; i >= 0; i--)
			{
				SCR_KeyBindingEntry entry = category.m_KeyBindingEntries[i];
				if (entry && entry.m_sActionName == CYCLE_ACTION)
					category.m_KeyBindingEntries.RemoveOrdered(i);	// Remove(i) swaps in the last entry
			}
		}
	}
}

modded class SCR_KeybindSetting
{
	//------------------------------------------------------------------------------------------------
	override protected void InsertCategoriesToComboBox()
	{
		EC29_RHS_HearingKeybinds.RemoveCycleEntry(m_KeybindConfig);
		super.InsertCategoriesToComboBox();
	}
}

modded class SCR_JoystickBindSettingsSubMenu
{
	//------------------------------------------------------------------------------------------------
	override protected void InsertCategoriesToComboBox()
	{
		EC29_RHS_HearingKeybinds.RemoveCycleEntry(m_KeybindConfig);
		super.InsertCategoriesToComboBox();
	}
}
