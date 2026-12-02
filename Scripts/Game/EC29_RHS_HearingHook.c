//! RHS Status Quo's hearing model is switched off (HQ decision); it kept rewriting the SFX bus the
//! earplugs own. Needs RHS Status Quo 0.17+ (dependency 595F2BF2F44836FB), which adds the classes.
modded class RHS_HearingManager
{
	//------------------------------------------------------------------------------------------------
	//! The only place RHS creates the manager. With none, nothing in the model runs or writes audio,
	//! and every RHS caller stops at its null check. Vanilla tinnitus follows the player's setting.
	override static void Start()
	{
	}
}

//! The hearing-protection level entries on worn headsets: hidden from the action and radial menus.
modded class RHS_HearingProtectionSetLevelAction
{
	//------------------------------------------------------------------------------------------------
	override bool IsIgnoreInRadial()
	{
		return true;
	}

	//------------------------------------------------------------------------------------------------
	override bool CanBeShownScript(IEntity user)
	{
		return false;
	}

	//------------------------------------------------------------------------------------------------
	override bool CanBePerformedScript(IEntity user)
	{
		return false;
	}

	//------------------------------------------------------------------------------------------------
	override protected void PerformActionInternal(SCR_InventoryStorageManagerComponent manager, IEntity pOwnerEntity, IEntity pUserEntity)
	{
	}
}

//! Gates the "Cycle hearing protection" control hint: treated as no hearing protection ever worn.
//! Config class: the attribute is repeated on the modded class, as shipped condition mods do.
[BaseContainerProps()]
modded class RHS_CharacterHasHearingProtectionCondition
{
	//------------------------------------------------------------------------------------------------
	override bool IsAvailable(notnull SCR_AvailableActionsConditionData data)
	{
		return GetReturnResult(false);
	}
}
