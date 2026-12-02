//! RHS Status Quo's hearing model is switched off (HQ decision): no ringing, no muffled hearing and
//! no volume change from worn hearing protection. It kept rewriting the SFX master bus the earplugs
//! own. Vanilla tinnitus follows each player's audio setting again (RHS no longer holds it off).
//! Needs RHS Status Quo 0.17 or later loaded (addon.gproj dependency 595F2BF2F44836FB); earlier
//! versions have no RHS_HearingManager and this file would not compile.
modded class RHS_HearingManager
{
	//------------------------------------------------------------------------------------------------
	//! RHS creates its one manager here, for the local player, each time the controlled entity
	//! changes; Start is the only place it is created. With no instance nothing in the model runs:
	//! no per-frame update, no audio writes, and ReportShot, the protection HUD and the level actions
	//! all stop at their null checks. The level actions and the cycle keybind stay visible but do
	//! nothing (accepted 2026-12-02).
	override static void Start()
	{
	}
}
