#![windows_subsystem = "windows"]

use std::env;
use std::fs;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;

const EMBED_LAUNCHER_PS1: &str = include_str!("../../../../../bin/gta6-launcher.ps1");
const EMBED_LAUNCH_COOP_PS1: &str = include_str!("../../../../../bin/launch-coop.ps1");
const EMBED_CLONE_SAVE_PS1: &str = include_str!("../../../../../bin/clone-save.ps1");
const EMBED_CLEANUP_PS1: &str = include_str!("../../../../../bin/cleanup-larp-folder.ps1");
const EMBED_PACK_PS1: &str = include_str!("../../../../../bin/build-release-packs.ps1");
const EMBED_MOD_SOURCE_INI: &str = include_str!("../../../../../mod-source.ini");
// Theme art the launcher script loads from bin\assets (it falls back to text when missing).
const EMBED_ASSETS: &[(&str, &[u8])] = &[
    ("vice-logo.png", include_bytes!("../../../../../bin/assets/vice-logo.png")),
    ("vice-duo.png", include_bytes!("../../../../../bin/assets/vice-duo.png")),
];

#[link(name = "user32")]
extern "system" {
    fn MessageBoxW(
        hwnd: *mut std::ffi::c_void,
        text: *const u16,
        caption: *const u16,
        u_type: u32,
    ) -> i32;
}

fn show_error_box(msg: &str) {
    let mut text: Vec<u16> = msg.encode_utf16().collect();
    text.push(0);
    let mut title: Vec<u16> = "GTA VI Co-op Launcher".encode_utf16().collect();
    title.push(0);
    unsafe {
        MessageBoxW(std::ptr::null_mut(), text.as_ptr(), title.as_ptr(), 0x10);
    }
}

fn fnv1a_64(parts: &[&[u8]]) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for part in parts {
        for &b in *part {
            h ^= b as u64;
            h = h.wrapping_mul(0x0100_0000_01b3);
        }
    }
    h
}

fn sanitize_mod_source_for_auto(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len() + 32);
    for line in raw.lines() {
        let trimmed = line.trim();
        if trimmed.to_ascii_lowercase().starts_with("larp_channel") && trimmed.contains('=') {
            out.push_str("larp_channel = auto\r\n");
        } else {
            out.push_str(line);
            out.push_str("\r\n");
        }
    }
    out
}

fn bootstrap_workspace(root: &Path) -> Result<PathBuf, String> {
    let bin_dir = root.join("bin");
    let mods_dir = root.join("mods");
    let logs_dir = root.join("logs");

    fs::create_dir_all(&bin_dir)
        .map_err(|e| format!("Failed to create {}: {}", bin_dir.display(), e))?;
    fs::create_dir_all(&mods_dir)
        .map_err(|e| format!("Failed to create {}: {}", mods_dir.display(), e))?;
    fs::create_dir_all(&logs_dir)
        .map_err(|e| format!("Failed to create {}: {}", logs_dir.display(), e))?;

    let mut stamp_parts: Vec<&[u8]> = vec![
        EMBED_LAUNCHER_PS1.as_bytes(),
        EMBED_LAUNCH_COOP_PS1.as_bytes(),
        EMBED_CLONE_SAVE_PS1.as_bytes(),
    ];
    for (_, bytes) in EMBED_ASSETS {
        stamp_parts.push(*bytes);
    }
    let embedded_stamp = format!("{:016x}", fnv1a_64(&stamp_parts));
    let stamp_path = bin_dir.join(".launcher-embedded-stamp");
    let prev_stamp = fs::read_to_string(&stamp_path).unwrap_or_default();
    let exe_upgraded = prev_stamp.trim() != embedded_stamp;

    let scripts: &[(&str, &str)] = &[
        ("gta6-launcher.ps1", EMBED_LAUNCHER_PS1),
        ("launch-coop.ps1", EMBED_LAUNCH_COOP_PS1),
        ("clone-save.ps1", EMBED_CLONE_SAVE_PS1),
        ("cleanup-larp-folder.ps1", EMBED_CLEANUP_PS1),
        ("build-release-packs.ps1", EMBED_PACK_PS1),
    ];

    for (name, content) in scripts {
        let dst = bin_dir.join(name);
        if !dst.exists() || exe_upgraded {
            fs::write(&dst, content)
                .map_err(|e| format!("Failed to write {}: {}", dst.display(), e))?;
        }
    }
    // Theme art: a missing picture only costs the look, so failures here are not fatal.
    let assets_dir = bin_dir.join("assets");
    let _ = fs::create_dir_all(&assets_dir);
    for (name, bytes) in EMBED_ASSETS {
        let dst = assets_dir.join(name);
        if !dst.exists() || exe_upgraded {
            let _ = fs::write(&dst, bytes);
        }
    }
    if exe_upgraded {
        let _ = fs::write(&stamp_path, &embedded_stamp);
    }

    // Seed mod-source.ini with baked-in live Google Drive URL if missing or still placeholder
    let mod_source_path = root.join("mod-source.ini");
    let need_source = match fs::read_to_string(&mod_source_path) {
        Ok(existing) => existing.contains("PASTE_GOOGLE_DRIVE") || existing.trim().is_empty(),
        Err(_) => true,
    };
    if need_source {
        let seeded = sanitize_mod_source_for_auto(EMBED_MOD_SOURCE_INI);
        fs::write(&mod_source_path, seeded)
            .map_err(|e| format!("Failed to write {}: {}", mod_source_path.display(), e))?;
    }

    Ok(bin_dir.join("gta6-launcher.ps1"))
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let bootstrap_only = args.iter().any(|a| a == "--bootstrap-only");

    let exe_path = match env::current_exe() {
        Ok(p) => p,
        Err(e) => {
            show_error_box(&format!("Unable to resolve launcher executable path:\n{}", e));
            return;
        }
    };
    let root = match exe_path.parent() {
        Some(p) => p.to_path_buf(),
        None => {
            show_error_box("Unable to resolve launcher folder.");
            return;
        }
    };

    let launcher_ps1 = match bootstrap_workspace(&root) {
        Ok(p) => p,
        Err(e) => {
            show_error_box(&e);
            return;
        }
    };

    if bootstrap_only {
        return;
    }

    let status = Command::new("powershell.exe")
        .arg("-NoProfile")
        .arg("-ExecutionPolicy")
        .arg("Bypass")
        .arg("-WindowStyle")
        .arg("Hidden")
        .arg("-File")
        .arg(&launcher_ps1)
        .arg("-Root")
        .arg(&root)
        // Lets the launcher's updater replace (and back up) the exe that started it.
        .env("LARP_COOP_LAUNCHER_EXE", &exe_path)
        .current_dir(&root)
        .creation_flags(CREATE_NO_WINDOW)
        .spawn();

    if let Err(e) = status {
        show_error_box(&format!(
            "Failed to start PowerShell UI for GTA VI Co-op Launcher:\n{}",
            e
        ));
    }
}
