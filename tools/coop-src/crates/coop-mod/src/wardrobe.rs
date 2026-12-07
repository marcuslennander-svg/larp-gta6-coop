use crate::natives::{id, Entity, NativeTable};
use coop_proto::hash::{CHAR_JASON, CHAR_LUCIA};
use coop_proto::packet::OutfitSync;

// Verified GTA VI Xbox Series 1.0.2.1 wardrobe inventory tree hashes (Kerosene/src/wardrobe.cpp)
const K_CHARACTER_ITEM: u32 = 0x4F31_C2D3;
const K_WARDROBE_ITEM: u32 = 0x350B_CC77;
const K_WARDROBE_SLOT: u32 = 0x3DAB_BFA7;

#[repr(C, align(16))]
#[derive(Clone, Copy, Default)]
struct GuidBuf([u64; 4]);

#[repr(C, align(16))]
#[derive(Clone, Copy)]
struct InvRec([u8; 128]);

impl Default for InvRec {
    fn default() -> Self {
        Self([0u8; 128])
    }
}

impl InvRec {
    fn guid(&self) -> [u64; 2] {
        let a = u64::from_le_bytes(self.0[0..8].try_into().unwrap());
        let b = u64::from_le_bytes(self.0[8..16].try_into().unwrap());
        [a, b]
    }
    fn item_id(&self) -> u32 {
        u32::from_le_bytes(self.0[0x10..0x14].try_into().unwrap())
    }
    fn slot(&self) -> u32 {
        u32::from_le_bytes(self.0[0x24..0x28].try_into().unwrap())
    }
    fn worn(&self) -> bool {
        self.0[0x28] != 0
    }
    fn child_count(&self) -> u32 {
        u32::from_le_bytes(self.0[0x38..0x3C].try_into().unwrap())
    }
}

#[derive(Debug, Clone)]
pub struct WardrobeEntry {
    pub item_id: u32,
    pub slot: u32,
    pub guid: [u64; 2],
    pub worn: bool,
}

/// Detects whether `ped` is currently the persistent story Jason (`0x072B3FF4`) or Lucia (`0xD058819F`).
pub fn detect_story_char(natives: &NativeTable, ped: Entity) -> u32 {
    if !ped.is_valid() {
        return 0;
    }
    for &ch in &[CHAR_JASON, CHAR_LUCIA] {
        let pc = natives.create_persistent_character(ch);
        if natives.is_persistent_character_valid(pc) {
            let p = natives.get_perschar_ped_index(pc);
            if p == ped {
                return ch;
            }
        }
    }
    0
}

#[inline]
pub fn is_valid_inv_id(inv: i32) -> bool {
    // Verified in game_scarlett_master.exe RVA 0x3E8A2D0 -> 0x3EA8150:
    // Failure returns -1 (0xFFFF_FFFF); valid RAGE 9 inventory handles often have bit 31 set
    // (e.g. 0xC000_0003 = -1073741821i32), so `inv <= 0` rejected valid inventories!
    inv != 0 && inv != -1
}

/// Scans a ped's GTA VI wardrobe inventory tree and returns owned clothing/hair/accessory entries.
pub fn scan_wardrobe(natives: &NativeTable, ped: Entity) -> (i32, Vec<WardrobeEntry>) {
    let mut entries = Vec::new();
    if !ped.is_valid() {
        return (0, entries);
    }
    let inv = natives
        .call(id::INVENTORY_GET_INVENTORY_ID_FROM_PED, &[ped.a, ped.b])
        .map(|r| r[0] as i32)
        .unwrap_or(-1);
    if !is_valid_inv_id(inv) {
        return (0, entries);
    }

    let zero_guid = GuidBuf::default();
    let mut char_guid = GuidBuf::default();
    let ok_char = natives
        .call(
            id::INVENTORY_GET_GUID_FROM_ITEMID,
            &[
                inv as u32 as u64,
                &zero_guid as *const GuidBuf as usize as u64,
                K_CHARACTER_ITEM as u64,
                0,
                &mut char_guid as *mut GuidBuf as usize as u64,
            ],
        )
        .map(|r| (r[0] & 0xFF) != 0)
        .unwrap_or(false);
    if !ok_char {
        return (inv, entries);
    }

    let mut ward_guid = GuidBuf::default();
    let ok_ward = natives
        .call(
            id::INVENTORY_GET_GUID_FROM_ITEMID,
            &[
                inv as u32 as u64,
                &char_guid as *const GuidBuf as usize as u64,
                K_WARDROBE_ITEM as u64,
                K_WARDROBE_SLOT as u64,
                &mut ward_guid as *mut GuidBuf as usize as u64,
            ],
        )
        .map(|r| (r[0] & 0xFF) != 0)
        .unwrap_or(false);
    if !ok_ward {
        return (inv, entries);
    }

    let mut stack: Vec<([u64; 2], u8)> = vec![([ward_guid.0[0], ward_guid.0[1]], 0)];
    let mut visited = 0usize;

    while let Some((g, depth)) = stack.pop() {
        if visited >= 2048 || depth > 6 {
            break;
        }
        visited += 1;

        let g_buf = GuidBuf([g[0], g[1], 0, 0]);
        let mut rec = InvRec::default();
        let ok_rec = natives
            .call(
                id::INVENTORY_GET_INVENTORY_ITEM,
                &[
                    inv as u32 as u64,
                    &g_buf as *const GuidBuf as usize as u64,
                    &mut rec as *mut InvRec as usize as u64,
                    0,
                ],
            )
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false);
        if !ok_rec {
            continue;
        }

        let cc = rec.child_count().min(256);
        if depth > 0 && cc == 0 && rec.item_id() != 0 {
            entries.push(WardrobeEntry {
                item_id: rec.item_id(),
                slot: rec.slot(),
                guid: rec.guid(),
                worn: rec.worn(),
            });
            continue;
        }

        for idx in 0..cc {
            let mut child = InvRec::default();
            let ok_ch = natives
                .call(
                    id::INVENTORY_GET_INVENTORY_ITEM_CHILD,
                    &[
                        inv as u32 as u64,
                        &g_buf as *const GuidBuf as usize as u64,
                        idx as u64,
                        &mut child as *mut InvRec as usize as u64,
                    ],
                )
                .map(|r| (r[0] & 0xFF) != 0)
                .unwrap_or(false);
            if !ok_ch {
                continue;
            }
            let cg = child.guid();
            if cg[0] == 0 && cg[1] == 0 {
                continue;
            }
            if child.child_count() > 0 && depth < 5 {
                stack.push((cg, depth + 1));
            } else if child.item_id() != 0 {
                entries.push(WardrobeEntry {
                    item_id: child.item_id(),
                    slot: child.slot(),
                    guid: cg,
                    worn: child.worn(),
                });
            }
        }
    }

    entries.sort_by_key(|e| (e.slot, e.item_id));
    (inv, entries)
}

/// Explains where reading a ped's wardrobe stops, for the log when clothes sync finds nothing
/// (it only reads; nothing is changed).
pub fn diagnose(natives: &NativeTable, ped: Entity) -> String {
    if !ped.is_valid() {
        return "no ped".to_string();
    }
    let inv = natives
        .call(id::INVENTORY_GET_INVENTORY_ID_FROM_PED, &[ped.a, ped.b])
        .map(|r| r[0] as i32);
    let inv = match inv {
        None => return "inventory native missing from this game build".to_string(),
        Some(i) if !is_valid_inv_id(i) => return format!("ped has no inventory (id={})", i),
        Some(i) => i,
    };
    let zero_guid = GuidBuf::default();
    let mut char_guid = GuidBuf::default();
    let ok_char = natives
        .call(
            id::INVENTORY_GET_GUID_FROM_ITEMID,
            &[
                inv as u32 as u64,
                &zero_guid as *const GuidBuf as usize as u64,
                K_CHARACTER_ITEM as u64,
                0,
                &mut char_guid as *mut GuidBuf as usize as u64,
            ],
        )
        .map(|r| (r[0] & 0xFF) != 0)
        .unwrap_or(false);
    if !ok_char {
        return format!("inventory {} has no character item", inv);
    }
    let mut ward_guid = GuidBuf::default();
    let ok_ward = natives
        .call(
            id::INVENTORY_GET_GUID_FROM_ITEMID,
            &[
                inv as u32 as u64,
                &char_guid as *const GuidBuf as usize as u64,
                K_WARDROBE_ITEM as u64,
                K_WARDROBE_SLOT as u64,
                &mut ward_guid as *mut GuidBuf as usize as u64,
            ],
        )
        .map(|r| (r[0] & 0xFF) != 0)
        .unwrap_or(false);
    if !ok_ward {
        return format!("inventory {} has no wardrobe under the character item", inv);
    }
    let (_, entries) = scan_wardrobe(natives, ped);
    let worn = entries.iter().filter(|e| e.worn).count();
    format!(
        "inventory 0x{:08X} wardrobe ok: {} items, {} marked worn",
        inv as u32,
        entries.len(),
        worn
    )
}

pub fn equip_guid(natives: &NativeTable, inv: i32, guid: [u64; 2], on: bool) -> bool {
    if !is_valid_inv_id(inv) {
        return false;
    }
    let g = GuidBuf([guid[0], guid[1], 0, 0]);
    natives
        .call(
            id::INVENTORY_EQUIP_ITEM_WITH_GUID,
            &[
                inv as u32 as u64,
                &g as *const GuidBuf as usize as u64,
                u64::from(on),
                0,
            ],
        )
        .is_some()
}

/// Captures a ped's complete live appearance (`OutfitSync`) for network replication.
pub fn capture_outfit(natives: &NativeTable, ped: Entity, char_hash: u32, model_key: u64) -> OutfitSync {
    let outfit_hash = if char_hash != 0 {
        natives.get_perschar_outfit(char_hash)
    } else {
        0
    };
    let (_, entries) = scan_wardrobe(natives, ped);
    let mut worn_items: Vec<u32> = entries
        .into_iter()
        .filter(|e| e.worn)
        .map(|e| e.item_id)
        .collect();
    worn_items.sort_unstable();
    worn_items.dedup();
    worn_items.truncate(48);

    OutfitSync {
        char_hash,
        model_key,
        outfit_hash,
        worn_items,
    }
}

/// Applies an `OutfitSync` onto a story character's wardrobe inventory.
/// Returns `(changed, matched_items, requested_items)` so callers know whether to rebuild the ped.
pub fn apply_outfit_to_inventory(
    natives: &NativeTable,
    ped: Entity,
    char_hash: u32,
    outfit: &OutfitSync,
) -> (bool, usize, usize) {
    if char_hash == 0 || !ped.is_valid() {
        return (false, 0, outfit.worn_items.len());
    }
    let mut changed = false;

    if !outfit.worn_items.is_empty() {
        let (inv, entries) = scan_wardrobe(natives, ped);
        if is_valid_inv_id(inv) {
            let matched = entries
                .iter()
                .filter(|e| outfit.worn_items.contains(&e.item_id))
                .count();
            if matched > 0 {
                if natives.get_perschar_outfit(char_hash) != 0 {
                    natives.set_perschar_outfit(char_hash, 0);
                    changed = true;
                }
                for e in &entries {
                    let want = outfit.worn_items.contains(&e.item_id);
                    if want != e.worn && equip_guid(natives, inv, e.guid, want) {
                        changed = true;
                    }
                }
                return (changed, matched, outfit.worn_items.len());
            }
        }
    }

    // Fallback to preset outfit_hash if worn_items was empty or none of the custom items were owned locally
    if outfit.outfit_hash != 0 && natives.get_perschar_outfit(char_hash) != outfit.outfit_hash {
        natives.set_perschar_outfit(char_hash, outfit.outfit_hash);
        changed = true;
    }
    (changed, 0, outfit.worn_items.len())
}

#[cfg(test)]
mod tests {
    use super::is_valid_inv_id;

    #[test]
    fn accepts_rage9_high_bit_inventory_handles() {
        // Real Jason handle observed in coop-mod.log: 0xC000_0003 == -1073741821i32
        assert!(is_valid_inv_id(0xC000_0003u32 as i32));
        assert!(is_valid_inv_id(1));
        assert!(!is_valid_inv_id(0));
        assert!(!is_valid_inv_id(-1));
    }
}
