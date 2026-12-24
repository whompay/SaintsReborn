// SPDX-License-Identifier: MIT
//! Keeping Setup itself current, and the branch an install follows.
//!
//! The source names the Setup it is built with (`installer/Cargo.toml`). When
//! an update brings a source that needs a newer Setup than the one running,
//! Setup fetches the newest release's Setup, puts it in the install folder in
//! its own place and runs it with the same arguments, so "Update Saints
//! Reborn" keeps working across changes to how the game is built.

use crate::config;
use crate::fsx;
use crate::platform::EXE;
use crate::report::{self, Reporter, capture};
use anyhow::{Context, Result, bail};
use std::fs;
use std::path::{Path, PathBuf};

/// Where an install remembers the branch it follows (--branch); absent = main.
const BRANCH_FILE: &str = "setup-branch.txt";

/// The Setup version the source in `dir` is made for, from its
/// `installer/Cargo.toml` ([package] version).
fn source_setup_version(dir: &Path) -> Option<String> {
    let text = fs::read_to_string(dir.join("installer").join("Cargo.toml")).ok()?;
    let mut in_package = false;
    for line in text.lines() {
        let l = line.trim();
        if l.starts_with('[') {
            in_package = l == "[package]";
        } else if in_package && let Some(rest) = l.strip_prefix("version") {
            let v = rest
                .trim_start()
                .strip_prefix('=')?
                .trim()
                .trim_matches('"');
            return Some(v.to_string());
        }
    }
    None
}

/// "2.10.0" -> [2, 10, 0]; anything that is not a number counts as 0.
fn parts(v: &str) -> Vec<u64> {
    v.split(['.', '-', '+'])
        .take(3)
        .map(|p| p.parse().unwrap_or(0))
        .collect()
}

fn older(have: &str, want: &str) -> bool {
    parts(have) < parts(want)
}

/// The copy of Setup that "Update Saints Reborn" runs.
fn install_copy(dir: &Path) -> PathBuf {
    dir.join(format!("SaintsReborn-Setup{EXE}"))
}

fn replaced_name(exe: &Path) -> PathBuf {
    exe.with_file_name(format!("SaintsReborn-Setup.old{EXE}"))
}

/// Removes the Setup a self-update replaced (it could not be deleted while it
/// ran). Called at start.
pub fn remove_replaced_setup() {
    if let Ok(me) = std::env::current_exe() {
        let old = replaced_name(&me);
        if old != me {
            let _ = fs::remove_file(old);
        }
    }
}

/// After the source is updated: when it needs a newer Setup, gets the newest
/// release's Setup, puts it in place of the install folder's copy and runs it
/// with the same arguments; this process then ends (from the command line it
/// waits for the new one and ends with its exit code). Returns when the
/// running Setup is new enough.
pub fn ensure_current_setup(r: &Reporter, dir: &Path, downloads: &Path, cli: bool) -> Result<()> {
    let Some(want) = source_setup_version(dir) else {
        return Ok(());
    };
    if !older(config::APP_VERSION, &want) {
        return Ok(());
    }
    r.status("Getting the newer Setup this update needs");
    r.log(format!(
        "This update is built with Setup {want}; this is Setup {}. Getting the newest Setup.",
        config::APP_VERSION
    ));
    let new_exe = downloads.join(format!("SaintsReborn-Setup.new{EXE}"));
    let _ = fs::remove_file(&new_exe);
    // The release asset comes from the same place as the first download of
    // Setup (GitHub over HTTPS); it is checked by the version it reports.
    report::download(r, config::SETUP_DOWNLOAD_URL, &new_exe, None)
        .context("Could not download the newer Setup.")?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(&new_exe, fs::Permissions::from_mode(0o755))?;
    }
    let got = capture(std::process::Command::new(&new_exe).arg("--version")).unwrap_or_default();
    if got.is_empty() || older(&got, &want) {
        bail!(
            "This update needs Setup {want} or newer, and the newest Setup released is {}. \
             Try again once the new Setup is released ({}/releases).",
            if got.is_empty() {
                "unknown"
            } else {
                got.as_str()
            },
            config::REPO_PAGE
        );
    }
    // Put it in the install folder's place. A running program can be renamed
    // but not overwritten on Windows, so the running copy steps aside first.
    let target = install_copy(dir);
    let me = std::env::current_exe().ok();
    if target.exists() {
        let old = replaced_name(&target);
        let _ = fs::remove_file(&old);
        fs::rename(&target, &old)
            .with_context(|| format!("could not replace {}", target.display()))?;
    }
    fs::copy(&new_exe, &target).with_context(|| format!("could not write {}", target.display()))?;
    let _ = fs::remove_file(&new_exe);
    r.log(format!(
        "Setup {got} is in {}; it continues the update.",
        target.display()
    ));
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut cmd = std::process::Command::new(&target);
    cmd.args(&args).current_dir(dir);
    if me.as_deref() != Some(target.as_path()) && !args.iter().any(|a| a == "--dir") {
        cmd.arg("--dir").arg(dir);
    }
    r.close_log();
    if cli {
        let code = cmd.status().map(|s| s.code().unwrap_or(1)).unwrap_or(1);
        std::process::exit(code);
    }
    cmd.spawn()
        .with_context(|| format!("could not start {}", target.display()))?;
    std::process::exit(0);
}

/// The branch to build: `--branch` (remembered for later updates; `main`
/// forgets it), else the install's remembered one, else main.
pub fn branch(dir: &Path, asked: Option<&str>) -> Result<String> {
    if let Some(b) = asked {
        let b = b.trim();
        let ok = !b.is_empty()
            && !b.starts_with('-')
            && !b.contains("..")
            && b.chars()
                .all(|c| c.is_ascii_alphanumeric() || "._-/".contains(c));
        if !ok {
            bail!("--branch: \"{b}\" is not a branch name.");
        }
        return Ok(b.to_string());
    }
    Ok(fsx::read_text(&dir.join(BRANCH_FILE))
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| config::BRANCH.to_string()))
}

/// Remembers the branch for the install's later updates (main: forgets it).
pub fn remember_branch(dir: &Path, branch: &str) {
    let file = dir.join(BRANCH_FILE);
    if branch == config::BRANCH {
        let _ = fs::remove_file(file);
    } else {
        let _ = fsx::write_text(&file, branch);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn versions_compare_by_number() {
        assert!(older("2.0.0", "2.1.0"));
        assert!(older("2.9.0", "2.10.0"));
        assert!(!older("2.1.0", "2.1.0"));
        assert!(!older("3.0.0", "2.10.0"));
    }

    #[test]
    fn branch_names_are_checked() {
        let d = std::env::temp_dir();
        assert!(branch(&d, Some("v015-beta")).is_ok());
        assert!(branch(&d, Some("feature/x")).is_ok());
        assert!(branch(&d, Some("--upload-pack=x")).is_err());
        assert!(branch(&d, Some("a..b")).is_err());
        assert!(branch(&d, Some("a b")).is_err());
    }
}
