modded class SCR_VehicleFactionAffiliationComponent
{
	//------------------------------------------------------------------------------------------------
	override protected void OnFactionChanged(Faction previous, Faction current)
	{
		super.OnFactionChanged(previous, current);

		EC29_KeyRadiosToFaction(current);
	}

	//------------------------------------------------------------------------------------------------
	protected void EC29_KeyRadiosToFaction(Faction faction)
	{
		if (!faction || !Replication.IsServer())
			return;

		string key = faction.GetFactionRadioEncryptionKey();
		if (key.IsEmpty())
			return;

		array<Managed> components = {};
		GetOwner().FindComponents(BaseRadioComponent, components);
		foreach (Managed component : components)
		{
			BaseRadioComponent radio = BaseRadioComponent.Cast(component);
			if (!radio || radio.GetEncryptionKey() == key)
				continue;

			radio.SetEncryptionKey(key);

			if (EC29_Debug.VERBOSE)
				PrintFormat("[EC29-DBG][VehicleRadio] %1 keyed to %2 (%3)", GetOwner(), faction.GetFactionKey(), key);
		}
	}
}
