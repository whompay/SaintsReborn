//! Online play over Epic comes as a separate "online pack" from the GitHub
//! release "online-pack": SaintsRebornOnline.dll (the Epic part of the online
//! layer, next to saintsrow.exe), the Epic co-op DLL, the Epic DLL and
//! eos.ini (scripts/make_online_pack.ps1 makes it). It is installed only when
//! it was built from exactly the source that was just built; the stamp is the
//! same one scripts/online_stamp.ps1 computes.

use crate::config;
use crate::fsx;
use crate::report::{self, Reporter};
use anyhow::{Context, Result, bail};
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};

/// Every .patch file under `dir` (the SDK patch series), at any depth.
fn add_patches(dir: &Path, rel: &str, files: &mut Vec<(String, PathBuf)>) -> Result<()> {
    for e in fs::read_dir(dir).with_context(|| format!("could not read {}", dir.display()))? {
        let e = e?;
        let name = e.file_name().to_string_lossy().to_lowercase();
        if e.file_type()?.is_dir() {
            add_patches(&e.path(), &format!("{rel}{name}\\"), files)?;
        } else if name.ends_with(".patch") {
            files.push((format!("{rel}{name}"), e.path()));
        }
    }
    Ok(())
}

pub fn stamp(root: &Path, sdk_commit: &str) -> Result<String> {
    let mut files: Vec<(String, PathBuf)> = Vec::new();
    add_patches(
        &root.join("patches").join("rexglue-sdk"),
        "\\patches\\rexglue-sdk\\",
        &mut files,
    )?;
    for (dir, rel, exts) in [
        (
            root.join("core").join("WhompaysCoop"),
            "\\core\\whompayscoop\\",
            &["cpp", "h"][..],
        ),
        (
            root.join("modding").join("include"),
            "\\modding\\include\\",
            &["h"][..],
        ),
        (
            root.join("project").join("src").join("online"),
            "\\project\\src\\online\\",
            &["cpp", "h"][..],
        ),
    ] {
        for e in fs::read_dir(&dir).with_context(|| format!("could not read {}", dir.display()))? {
            let e = e?;
            if !e.file_type()?.is_file() {
                continue;
            }
            let p = e.path();
            let ext = p
                .extension()
                .map(|x| x.to_string_lossy().to_ascii_lowercase())
                .unwrap_or_default();
            if exts.contains(&ext.as_str()) {
                let name = e.file_name().to_string_lossy().to_lowercase();
                files.push((format!("{rel}{name}"), p));
            }
        }
    }
    // By character code, as scripts/online_stamp.ps1 sorts (ordinal).
    files.sort();
    let mut text: Vec<u8> = format!("sdk {sdk_commit}\n").into_bytes();
    for (key, path) in &files {
        let rel = key.trim_start_matches('\\').replace('\\', "/");
        text.extend_from_slice(format!("== {rel} ==\n").as_bytes());
        let bytes = fs::read(path).with_context(|| format!("could not read {}", path.display()))?;
        text.extend(bytes.into_iter().filter(|&b| b != b'\r'));
    }
    Ok(report::hex(&Sha256::digest(&text)))
}

/// Ok(true) installed, Ok(false) the pack is for another version.
pub fn install(
    r: &Reporter,
    root: &Path,
    dist: &Path,
    sdk_commit: &str,
    downloads: &Path,
) -> Result<bool> {
    let wanted = stamp(root, sdk_commit)?;
    fsx::write_text(&dist.join("online_pack_wanted.txt"), &wanted)?;
    let installed = dist.join("online_pack.txt");
    let eos_dll = dist
        .join("core")
        .join("WhompaysCoop")
        .join("eos")
        .join("EOSSDK-Win64-Shipping.dll");
    // The Epic part of the online layer, which saintsrow.exe loads from its
    // own folder.
    let online_dll = dist.join("SaintsRebornOnline.dll");
    if fsx::read_text(&installed).as_deref() == Some(wanted.as_str())
        && eos_dll.exists()
        && online_dll.exists()
    {
        r.log("Online play: on (online pack already installed).");
        return Ok(true);
    }
    // The files of a pack for another version (an older install, or a pack
    // that no longer matches this source): gone before the new pack is
    // fetched, so a refused or failed download leaves online play off, not
    // half on (a v0.10 game counted the Epic DLL alone as online play
    // installed; an online DLL from other sources doesn't fit this exe).
    let coop = dist.join("core").join("WhompaysCoop");
    let _ = fsx::remove_dir(&coop.join("eos"));
    let _ = fs::remove_file(coop.join("eos.ini"));
    let _ = fs::remove_file(&online_dll);
    let zip_path = downloads.join("SaintsReborn-Online.zip");
    let _ = fs::remove_file(&zip_path);
    report::download(r, config::ONLINE_PACK_URL, &zip_path, None)?;
    let mut zip = zip::ZipArchive::new(File::open(&zip_path)?)?;
    let have = {
        let mut e = zip
            .by_name("stamp.txt")
            .context("the online pack has no stamp.txt")?;
        let mut s = String::new();
        e.read_to_string(&mut s)?;
        s.trim().to_string()
    };
    if have != wanted {
        r.log(
            "Online play: the online pack is for another version of the source, so online play stays off \
             for now (System Link on a LAN and co-op by IP still work).",
        );
        let _ = fs::remove_file(&zip_path);
        return Ok(false);
    }
    for i in 0..zip.len() {
        let mut e = zip.by_index(i)?;
        let name = e.name().replace('\\', "/");
        if e.is_dir() || name == "stamp.txt" {
            continue;
        }
        let Some(rel) = fsx::safe_relative(&name) else {
            bail!("bad path in the online pack: {name}")
        };
        let dest = dist.join(rel);
        if let Some(p) = dest.parent() {
            fs::create_dir_all(p)?;
        }
        let mut f = File::create(&dest)?;
        io::copy(&mut e, &mut f)?;
    }
    if !eos_dll.exists() {
        bail!("the Epic DLL is missing after installing the online pack");
    }
    if !online_dll.exists() {
        bail!("SaintsRebornOnline.dll is missing after installing the online pack");
    }
    fsx::write_text(&installed, &wanted)?;
    let _ = fs::remove_file(&zip_path);
    r.log("Online play: on (online pack installed).");
    Ok(true)
}
