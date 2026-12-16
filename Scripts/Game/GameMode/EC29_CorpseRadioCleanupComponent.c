[ComponentEditorProps(category: "GameScripted/GameMode/Components", description: "Server: deletes handheld radios from dead characters.")]
class EC29_CorpseRadioCleanupComponentClass : SCR_BaseGameModeComponentClass {}

//------------------------------------------------------------------------------------------------
//! Server only: a dying character's HANDHELD radios are deleted one frame later; manpacks stay
//! (friendlies may take them, enemies leave them by honor code). Vanilla never powers a corpse's
//! radio off, and every powered transceiver near a talker feeds the engine's route rebuild
//! (O(K^2) over all frequencies - read from a 1.9.0.42 disassembly, not measured).
class EC29_CorpseRadioCleanupComponent : SCR_BaseGameModeComponent
{
	//! Corpse and radio ids, index-paired. Ids, not entity refs: the batch is resolved a frame later
	//! and either entity may be gone by then (garbage system, a player looting the radio away).
	protected ref array<EntityID> m_aPendingCorpseIds = {};
	protected ref array<EntityID> m_aPendingRadioIds = {};
	protected bool m_bFlushQueued;

	//------------------------------------------------------------------------------------------------
	//! Every storage on the corpse, nested ones included, plus the gadget in hand: the hand-held
	//! gadget is being dropped or stowed by vanilla's own death handling at about this moment, so
	//! it may be in no storage at all.
	protected void CollectHandheldRadios(notnull ChimeraCharacter victim, notnull array<IEntity> outRadios)
	{
		InventoryStorageManagerComponent inventory = InventoryStorageManagerComponent.Cast(victim.FindComponent(InventoryStorageManagerComponent));
		if (inventory)
		{
			array<IEntity> items = {};
			inventory.FindItemsWithComponents(items, {SCR_RadioComponent}, EStoragePurpose.PURPOSE_ANY);
			foreach (IEntity item : items)
			{
				AddIfHandheld(item, outRadios);
			}
		}

		CharacterControllerComponent controller = victim.GetCharacterController();
		if (controller)
			AddIfHandheld(controller.GetAttachedGadgetAtLeftHandSlot(), outRadios);
	}

	//------------------------------------------------------------------------------------------------
	protected void AddIfHandheld(IEntity item, notnull array<IEntity> outRadios)
	{
		if (!item)
			return;

		SCR_RadioComponent radio = SCR_RadioComponent.Cast(item.FindComponent(SCR_RadioComponent));
		if (!radio || radio.GetType() != EGadgetType.RADIO)
			return;

		if (!outRadios.Contains(item))
			outRadios.Insert(item);
	}

	//------------------------------------------------------------------------------------------------
	protected void FlushPendingDeletes()
	{
		m_bFlushQueued = false;

		BaseWorld world = GetGame().GetWorld();
		if (world)
		{
			for (int i = 0, count = m_aPendingRadioIds.Count(); i < count; i++)
			{
				IEntity radio = world.FindEntityByID(m_aPendingRadioIds[i]);
				if (radio)
					DeleteRadio(radio, world.FindEntityByID(m_aPendingCorpseIds[i]));
			}
		}

		m_aPendingCorpseIds.Clear();
		m_aPendingRadioIds.Clear();
	}

	//------------------------------------------------------------------------------------------------
	//! Inventory route first, so the storage holding it updates cleanly. It fails when the radio is no
	//! longer in the corpse's inventory (dropped to the ground by the death drop); then it is a world
	//! entity and is deleted through replication directly.
	protected void DeleteRadio(notnull IEntity radio, IEntity corpse)
	{
		if (corpse)
		{
			InventoryStorageManagerComponent inventory = InventoryStorageManagerComponent.Cast(corpse.FindComponent(InventoryStorageManagerComponent));
			if (inventory && inventory.Contains(radio) && inventory.TryDeleteItem(radio))
				return;
		}

		RplComponent.DeleteRplEntity(radio, false);
	}

	//------------------------------------------------------------------------------------------------
	override void OnControllableDestroyed(notnull SCR_InstigatorContextData instigatorContextData)
	{
		super.OnControllableDestroyed(instigatorContextData);

		if (!Replication.IsServer())
			return;

		ChimeraCharacter victim = ChimeraCharacter.Cast(instigatorContextData.GetVictimEntity());
		if (!victim)
			return;

		array<IEntity> radios = {};
		CollectHandheldRadios(victim, radios);
		if (radios.IsEmpty())
			return;

		EntityID corpseId = victim.GetID();
		foreach (IEntity radio : radios)
		{
			m_aPendingCorpseIds.Insert(corpseId);
			m_aPendingRadioIds.Insert(radio.GetID());
		}

		if (EC29_Debug.VERBOSE)
			PrintFormat("[EC29-DBG][CorpseRadio] %1 died carrying %2 handheld radio(s) - deleting next frame", victim, radios.Count());

		// Next frame, not now: vanilla is still inside its death handling (hand-gadget drop, gadget
		// manager VON entries) and deleting an entity it is about to touch is asking for a crash.
		if (m_bFlushQueued)
			return;

		m_bFlushQueued = true;
		GetGame().GetCallqueue().CallLater(FlushPendingDeletes, 0, false);
	}

	//------------------------------------------------------------------------------------------------
	override void OnDelete(IEntity owner)
	{
		if (m_bFlushQueued)
			GetGame().GetCallqueue().Remove(FlushPendingDeletes);

		super.OnDelete(owner);
	}
}
