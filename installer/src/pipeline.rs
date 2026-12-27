//! Install / update: get the source, the game files, build the ReXGlue SDK,
//! build the game (the game build recompiles default.xex first), then put
//! everything in dist.
//! Every step is skipped when its inputs have not changed, so pressing
//! Install again after a failure (or an update) only redoes what is needed.

use crate::config;
use crate::fsx;
use crate::online;
use crate::platform::{self, EXE};
use crate::report::{Reporter, capture, ninja_progress, run};
use crate::tools::{self, Toolchain};
use crate::update;
use anyhow::{Context, Result, bail};
use sha1::{Digest, Sha1};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq)]
pub enum GameSource {
    /// Game files already in dist/game (or the update case).
    None,
    Iso(PathBuf),
    /// A folder with default.xex and the packfiles in it.
    Folder(PathBuf),
}

#[derive(Clone, Debug)]
pub struct Options {
    pub dir: PathBuf,
    pub game: GameSource,
    pub update: bool,
    pub desktop_shortcut: bool,
    /// Start menu / application menu entries and remembering the folder.
    pub integrate: bool,
    pub accept_license: bool,
    /// Rebuild even when the source is unchanged.
    pub force: bool,
    /// Optional Epic Online Services folder (developers only).
    pub eos: Option<PathBuf>,
    /// The repository branch to build (--branch); None keeps the install's
    /// own choice (setup-branch.txt) or main.
    pub branch: Option<String>,
    /// Run from the command line: a newer Setup it fetches for itself runs in
    /// its place and this one waits for it.
    pub cli: bool,
}

pub fn is_install_folder(d: &Path) -> bool {
    d.join("scripts").join("setup.ps1").is_file()
        || d.join("setup.bat").is_file()
        || d.join("project").join("CMakeLists.txt").is_file()
}

fn has_other_files(d: &Path) -> bool {
    fs::read_dir(d)
        .map(|rd| {
            rd.flatten().any(|e| {
                let n = e.file_name().to_string_lossy().to_lowercase();
                n != "setup-installer.log" && n != ".download"
            })
        })
        .unwrap_or(false)
}

fn sha1_file(p: &Path) -> Result<String> {
    let bytes = fs::read(p).with_context(|| format!("could not read {}", p.display()))?;
    Ok(crate::report::hex(&Sha1::digest(&bytes)).to_uppercase())
}

struct Stamps(PathBuf);
impl Stamps {
    fn done(&self, name: &str, key: &str) -> bool {
        fsx::read_text(&self.0.join(name)).as_deref() == Some(key)
    }
    fn mark(&self, name: &str, key: &str) -> Result<()> {
        fsx::write_text(&self.0.join(name), key)
    }
    fn clear(&self, name: &str) {
        let _ = fs::remove_file(self.0.join(name));
    }
}

/// Checks done before anything starts; returns a message for the user.
pub fn validate(o: &Options) -> Result<()> {
    let dir = &o.dir;
    if !dir.is_absolute() {
        bail!(
            "Choose a full install folder path, for example {}.",
            platform::default_install_dir().display()
        );
    }
    if o.update && !is_install_folder(dir) {
        bail!(
            "That folder is not a Saints Reborn folder. Choose the folder that contains the dist folder."
        );
    }
    if !o.update && dir.exists() && !is_install_folder(dir) && has_other_files(dir) {
        bail!("The install folder already contains other files. Choose an empty or new folder.");
    }
    let game_there = dir.join("dist").join("game").join("default.xex").is_file();
    match &o.game {
        GameSource::Iso(p) if !p.is_file() => {
            bail!("The disc image was not found: {}", p.display())
        }
        GameSource::Folder(p) if !p.join("default.xex").is_file() => bail!(
            "That game folder has no default.xex in it. Choose the folder that contains default.xex \
             and the packfiles folder."
        ),
        GameSource::None if !game_there => {
            bail!(
                "Choose your Saints Row disc image (.iso) or the folder with your game files first."
            )
        }
        _ => {}
    }
    Ok(())
}

/// Returns a summary line for the end.
pub fn run_all(r: &Reporter, o: &Options) -> Result<String> {
    let dir = o.dir.clone();
    fs::create_dir_all(&dir).with_context(|| format!("could not create {}", dir.display()))?;
    r.open_log(&dir.join("setup-installer.log"));
    r.log(format!(
        "Saints Reborn Setup {} - install folder {}",
        config::APP_VERSION,
        dir.display()
    ));
    if let Some(free) = platform::free_gb(&dir) {
        r.log(format!("Free space on the install drive: {free} GB"));
        if free < config::MIN_FREE_GB {
            bail!(
                "Not enough free space on the drive of {}: {free} GB free. Setup needs about {} GB \
                 (build tools and the build). Free some space, or choose a folder on another drive.",
                dir.display(),
                config::NEEDED_FREE_GB
            );
        }
        if free < config::NEEDED_FREE_GB {
            r.log(format!(
                "Warning: only {free} GB free; a first build needs about {} GB.",
                config::NEEDED_FREE_GB
            ));
        }
    }
    r.progress(None);

    let tc = tools::ensure_all(r, o.accept_license, &dir)?;
    let downloads = tools::root_for(&dir).join("downloads");
    fs::create_dir_all(&downloads)?;
    #[cfg(windows)]
    platform::ensure_vc_runtime(r, &downloads)?;

    let branch = update::branch(&dir, o.branch.as_deref())?;
    get_source(r, &tc, &dir, &branch)?;
    update::remember_branch(&dir, &branch);
    update::ensure_current_setup(r, &dir, &downloads, o.cli)?;
    let dist = dir.join("dist");
    let build = dir.join("build");
    let stamps = Stamps(build.join("stamps"));
    let head = source_commit(&tc, &dir);
    if game_is_current(&dist, &stamps, &head) && !o.force && o.game == GameSource::None {
        r.status("Checking the online play files");
        let commit = sdk_commit(&dir);
        if let Err(e) = online::install(r, &dir, &dist, &commit, &downloads) {
            r.log(format!("Online play: could not be checked ({e})."));
        }
        finish(r, o, &dir);
        return Ok("Saints Reborn is already up to date.".into());
    }
    stamps.clear("built");
    build_game(r, &tc, o, &dir, &downloads)?;
    if !head.is_empty() {
        stamps.mark("built", &head)?;
    }
    finish(r, o, &dir);
    Ok(if o.update {
        "Saints Reborn is updated."
    } else {
        "Saints Reborn is installed."
    }
    .into())
}

/// The commit of the source in `dir`; empty when git can't tell.
fn source_commit(tc: &Toolchain, dir: &Path) -> String {
    let mut c = tc.env.command(&tc.git);
    c.arg("-C").arg(dir).args(["rev-parse", "HEAD"]);
    capture(&mut c).unwrap_or_default().trim().to_string()
}

/// True when the game in `dist` was built from the source commit `head`. The
/// source being the latest is not enough: a run that stopped after the
/// download (a failed build, or a Setup that handed over to a newer one,
/// update.rs) leaves the new source next to the old game. Installs from before
/// the "built" stamp are built once more, which only redoes what changed.
fn game_is_current(dist: &Path, stamps: &Stamps, head: &str) -> bool {
    !head.is_empty()
        && stamps.done("built", head)
        && stamps.done("toolchain", config::TOOLCHAIN_ID)
        && dist.join("saintsrow.exe").exists()
        && dist.join("WhompaysModLoader.exe").exists()
}

/// For CI: the toolchain, the SDK and the recompiler only (no game files
/// needed). `root` is a Saints Reborn source folder.
pub fn sdk_only(r: &Reporter, root: &Path, accept_license: bool) -> Result<String> {
    let tc = tools::ensure_all(r, accept_license, root)?;
    let build = root.join("build");
    let stamps = Stamps(build.join("stamps"));
    fs::create_dir_all(&stamps.0)?;
    let jobs = jobs().to_string();
    let (sdk_src, sdk_install) = (build.join("rexglue-sdk"), build.join("sdk"));
    build_sdk(r, &tc, root, &stamps, &sdk_src, &sdk_install, &jobs)?;
    let rexglue = host_rexglue(r, &tc, &sdk_src, &sdk_install, &build, &jobs)?;
    let mut c = tc.env.command(&rexglue);
    c.arg("--help");
    let _ = crate::report::run_code(r, &mut c, &mut |_: &str| {});
    for dll in ["rexkernel.dll", "rexxam.dll", "rexgpu-xenos-d3d12.dll"] {
        fsx::require(&sdk_install.join("bin").join(dll), dll)?;
    }
    Ok(format!("SDK and recompiler built: {}", rexglue.display()))
}

fn finish(r: &Reporter, o: &Options, dir: &Path) {
    if !o.integrate {
        r.progress(Some(1.0));
        return;
    }
    r.status("Creating shortcuts");
    let setup_copy = dir.join(format!("SaintsReborn-Setup{EXE}"));
    let copied = match std::env::current_exe() {
        Ok(me) if me != setup_copy => fs::copy(&me, &setup_copy).is_ok(),
        Ok(_) => true,
        Err(_) => false,
    };
    let _ = fs::remove_file(dir.join("SaintsRowPC-Setup.exe"));
    platform::create_shortcuts(
        r,
        dir,
        o.desktop_shortcut,
        copied.then_some(setup_copy.as_path()),
    );
    platform::remember_install_dir(dir);
    r.progress(Some(1.0));
}

/// Downloads the source (new install) or brings it to the branch's newest commit.
fn get_source(r: &Reporter, tc: &Toolchain, dir: &Path, branch: &str) -> Result<()> {
    let git = |args: &[&str]| {
        let mut c = tc.env.command(&tc.git);
        c.arg("-C").arg(dir).args(args);
        c
    };
    if is_install_folder(dir) {
        r.status("Downloading the latest Saints Reborn patches");
        if branch != config::BRANCH {
            r.log(format!(
                "Following the branch {branch} (--branch main goes back)."
            ));
        }
        let is_repo = dir.join(".git").is_dir();
        if is_repo {
            clear_git_locks(r, dir);
        }
        let before = if is_repo {
            capture(&mut git(&["rev-parse", "HEAD"])).unwrap_or_default()
        } else {
            String::new()
        };
        if !is_repo {
            run(
                r,
                git(&["init", "-q"]),
                "Preparing the folder for updates (git init)",
                |_| {},
            )?;
        }
        run(
            r,
            git(&["fetch", "--depth", "1", config::REPO_URL, branch]),
            "Downloading the update",
            |_| {},
        )
        .context("Check your internet connection.")?;
        let _ = capture(&mut git(&["config", "core.autocrlf", "false"]));
        let after = capture(&mut git(&["rev-parse", "FETCH_HEAD"])).unwrap_or_default();
        if is_repo && !after.is_empty() && after == before {
            r.log(format!(
                "Source code is already the latest version ({}).",
                short(&after)
            ));
            return Ok(());
        }
        run(
            r,
            git(&["checkout", "-f", "-B", branch, "FETCH_HEAD"]),
            "Applying the update",
            |_| {},
        )?;
        let _ = capture(&mut git(&["remote", "remove", "origin"]));
        let _ = capture(&mut git(&["remote", "add", "origin", config::REPO_URL]));
        r.log(format!(
            "Updated {} -> {}",
            if before.is_empty() {
                "download".into()
            } else {
                short(&before)
            },
            short(&after)
        ));
        return Ok(());
    }
    r.status("Downloading the Saints Reborn source code");
    let tmp = dir.join(".download");
    fsx::remove_dir(&tmp)?;
    let mut c = tc.env.command(&tc.git);
    c.args([
        "clone",
        "-c",
        "core.autocrlf=false",
        "--depth",
        "1",
        "--branch",
        branch,
        config::REPO_URL,
    ])
    .arg(&tmp);
    run(r, c, "Downloading the source code", |_| {}).context("Check your internet connection.")?;
    for e in fs::read_dir(&tmp)? {
        let e = e?;
        fs::rename(e.path(), dir.join(e.file_name()))?;
    }
    fsx::remove_dir(&tmp)?;
    Ok(())
}

fn short(sha: &str) -> String {
    sha.chars().take(7).collect()
}

/// The SDK commit the downloaded source wants (config/sdk_commit.txt, or the
/// line in scripts/setup.ps1).
pub fn sdk_commit(root: &Path) -> String {
    if let Some(c) = fsx::read_text(&root.join("config").join("sdk_commit.txt"))
        && c.len() == 40
    {
        return c;
    }
    if let Ok(s) = fs::read_to_string(root.join("scripts").join("setup.ps1")) {
        for l in s.lines() {
            if let Some(rest) = l.trim().strip_prefix("$SdkCommit = \"")
                && let Some(c) = rest.split('"').next()
                && c.len() == 40
            {
                return c.to_string();
            }
        }
    }
    config::SDK_COMMIT_FALLBACK.to_string()
}

fn jobs() -> u64 {
    let cpus = std::thread::available_parallelism()
        .map(|n| n.get() as u64)
        .unwrap_or(4);
    // The recompiled files are huge: at most one compile per ~2 GB of RAM.
    cpus.min(platform::ram_gb() / 2).max(1)
}

fn build_game(
    r: &Reporter,
    tc: &Toolchain,
    o: &Options,
    root: &Path,
    downloads: &Path,
) -> Result<()> {
    let build = root.join("build");
    let dist = root.join("dist");
    let game_dir = dist.join("game");
    let sdk_src = build.join("rexglue-sdk");
    let sdk_install = build.join("sdk");
    let game_build = build.join("game");
    fs::create_dir_all(&build)?;
    fs::create_dir_all(&dist)?;
    let stamps = Stamps(build.join("stamps"));
    fs::create_dir_all(&stamps.0)?;
    let jobs = jobs().to_string();
    let cpu = platform::cpu_level();
    r.log(format!(
        "Build: {jobs} parallel jobs, CPU level {cpu}, {} GB RAM",
        platform::ram_gb()
    ));

    // A different compiler: start the build folders over.
    if !stamps.done("toolchain", config::TOOLCHAIN_ID) {
        r.status("Preparing the build folders for the new build tools");
        fsx::remove_dir(&game_build)?;
        fsx::remove_dir(&sdk_src.join("out"))?;
        fsx::remove_dir(&sdk_install)?;
        fsx::remove_dir(&build.join("host"))?;
        // Recompiled code of SDK v0.10 (v0.15 writes it from the game build).
        fsx::remove_dir(&build.join("generated"))?;
        stamps.clear("sdk");
        stamps.clear("codegen");
        stamps.clear("game");
        stamps.mark("toolchain", config::TOOLCHAIN_ID)?;
    }

    // ---- game files
    get_game_files(r, tc, o, root, &game_dir)?;
    let xex = sha1_file(&game_dir.join("default.xex"))?;
    if xex != config::KNOWN_XEX_SHA1 {
        r.log(format!(
            "WARNING: your default.xex (SHA-1 {xex}) is not the version this port was made for. The build may \
             fail or the game may not run correctly."
        ));
    }

    // ---- ReXGlue SDK
    let commit = sdk_commit(root);
    let game_pgo = root.join("pgo").join("saintsrow.profdata");
    let eos = o
        .eos
        .clone()
        .filter(|e| e.join("SDK").join("Include").join("eos_sdk.h").is_file());
    let sdk_key = build_sdk(r, tc, root, &stamps, &sdk_src, &sdk_install, &jobs)?;

    // ---- the game. Its build recompiles default.xex first (rexglue codegen)
    // and redoes that by itself when the manifest or the game changes.
    // A new SDK: start the game build over, so the code is generated again by
    // the new recompiler and nothing built against the old SDK is kept.
    // (Marked at once: a build that stops half way goes on from there.)
    if !stamps.done("game", &sdk_key) {
        fsx::remove_dir(&game_build)?;
        stamps.mark("game", &sdk_key)?;
    }
    r.status("Building Saints Reborn (recompiles default.xex first; 10-60 minutes)");
    let mut c = tc.env.command(&tc.cmake);
    c.arg("-S")
        .arg(root.join("project"))
        .arg("-B")
        .arg(&game_build)
        .args(["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]);
    c.args(common_cmake_args(tc));
    c.arg(format!(
        "-Drexglue_DIR={}",
        cm(&sdk_install.join("lib").join("cmake").join("rexglue"))
    ));
    // Only this folder's SDK: never one another install registered with CMake.
    c.arg("-DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON");
    if cfg!(not(windows)) {
        // The SDK's rexglue is a Windows program here: codegen runs one built
        // for this PC.
        let rexglue = host_rexglue(r, tc, &sdk_src, &sdk_install, &build, &jobs)?;
        c.arg(format!("-DSR_REXGLUE_TOOL={}", cm(&rexglue)));
    }
    c.arg(format!("-DSR_CPU_LEVEL={cpu}"));
    if game_pgo.exists() && pgo_matches(root) {
        c.arg("-DSR_PGO=use")
            .arg(format!("-DSR_PGO_PROFILE={}", cm(&game_pgo)));
    }
    // Always set: a build folder configured with an Epic SDK once would
    // otherwise keep it.
    c.arg(format!(
        "-DSR_EOS={}",
        eos.as_deref().map(cm).unwrap_or_default()
    ));
    c.env("REXSDK", &sdk_install);
    run(r, c, "Configuring the game build", |_| {})?;
    let mut c = tc.env.command(&tc.cmake);
    c.arg("--build").arg(&game_build).args(["-j", &jobs]);
    c.env("REXSDK", &sdk_install);
    run(r, c, "Building the game", |l| progress_line(r, l))?;

    // ---- dist
    keep_v010(r, root, &dist);
    r.status("Copying the game to dist");
    copy_to_dist(r, root, &game_build, &sdk_install, &dist, eos.as_deref())
        .context("Could not copy the game to dist. If Saints Reborn is running, close it and press Install again")?;

    r.status("Making the keyboard/mouse button pictures");
    if let Err(e) = make_glyphs(r, tc, root, &game_build, &game_dir, &dist) {
        r.log(format!(
            "Warning: the keyboard/mouse button pictures could not be made ({e}); the game will show controller buttons."
        ));
    }

    r.status("Making the clothes fix");
    if let Err(e) = make_clothes(r, tc, root, &game_build, &game_dir, &dist) {
        r.log(format!(
            "Warning: the clothes fix could not be made ({e}); clothes stay as in the original game."
        ));
    }

    if eos.is_none() {
        r.status("Online play (Epic)");
        let _ = fs::remove_file(dist.join("online_pack.txt"));
        match online::install(r, root, &dist, &commit, downloads) {
            Ok(_) => {}
            Err(e) => r.log(format!(
                "Online play: the online pack could not be installed ({e}). System Link on a LAN and co-op by IP \
                 still work; starting the game from the mod loader tries again."
            )),
        }
    }
    if !dist.join("saintsrow.exe").exists() {
        bail!("The build finished but dist/saintsrow.exe is missing.");
    }
    Ok(())
}

#[allow(clippy::too_many_arguments)]
fn build_sdk(
    r: &Reporter,
    tc: &Toolchain,
    root: &Path,
    stamps: &Stamps,
    sdk_src: &Path,
    sdk_install: &Path,
    jobs: &str,
) -> Result<String> {
    let commit = sdk_commit(root);
    let series = sdk_patch_series(root)?;
    let gpu_pgo = root.join("pgo").join("rexgpu.profdata");
    let gpu_pgo = (gpu_pgo.exists() && pgo_matches(root)).then_some(gpu_pgo);
    let mut series_key = String::new();
    for (topic, patches) in &series {
        for p in patches {
            let name = p.file_name().unwrap_or_default().to_string_lossy();
            series_key += &format!("{topic}/{name} {}\n", sha1_file(p)?);
        }
    }
    let series_key = crate::report::hex(&Sha1::digest(series_key.as_bytes()));
    let mut sdk_key = format!("{commit} {series_key} {}", config::TOOLCHAIN_ID);
    if let Some(g) = &gpu_pgo {
        sdk_key += &format!(" {}", sha1_file(g)?);
    }
    if stamps.done("sdk", &sdk_key) {
        r.log("ReXGlue SDK already built - skipping.");
        return Ok(sdk_key);
    }
    prepare_sdk_source(r, tc, sdk_src, &commit, &series)?;
    r.status("Building the ReXGlue SDK (about 5-20 minutes)");
    let bdir = sdk_src.join("out").join("build").join("saintsreborn");
    let mut c = tc.env.command(&tc.cmake);
    c.arg("-S")
        .arg(sdk_src)
        .arg("-B")
        .arg(&bdir)
        .args(["-G", "Ninja Multi-Config"]);
    c.args(common_cmake_args(tc));
    c.args([
        "-DCMAKE_C_FLAGS=-march=x86-64-v2",
        "-DCMAKE_CXX_FLAGS=-march=x86-64-v2",
        "-DCMAKE_CXX_STANDARD=23",
        "-DCMAKE_CONFIGURATION_TYPES=Debug;Release;RelWithDebInfo",
        "-DCMAKE_DEFAULT_BUILD_TYPE=Release",
    ]);
    c.arg(format!("-DCMAKE_INSTALL_PREFIX={}", cm(sdk_install)));
    c.arg(python_arg(tc));
    if let Some(g) = &gpu_pgo {
        c.arg("-DREX_GPU_PGO=use")
            .arg(format!("-DREX_GPU_PGO_PROFILE={}", cm(g)));
    }
    run(r, c, "Configuring the ReXGlue SDK", |_| {})?;
    let mut c = tc.env.command(&tc.cmake);
    c.arg("--build")
        .arg(&bdir)
        .args(["--target", "install", "--config", "Release", "-j", jobs]);
    run(r, c, "Building the ReXGlue SDK", |l| progress_line(r, l))?;
    stamps.mark("sdk", &sdk_key)?;
    Ok(sdk_key)
}

/// The SDK patch series of the source: (topic folder, its patches), both in
/// name order, which is the order they are applied in.
fn sdk_patch_series(root: &Path) -> Result<Vec<(String, Vec<PathBuf>)>> {
    let dir = root.join("patches").join("rexglue-sdk");
    let mut series = Vec::new();
    for topic in sorted_entries(&dir)? {
        if !topic.is_dir() {
            continue;
        }
        let patches: Vec<PathBuf> = sorted_entries(&topic)?
            .into_iter()
            .filter(|p| {
                p.extension()
                    .is_some_and(|x| x.eq_ignore_ascii_case("patch"))
            })
            .collect();
        let name = topic.file_name().unwrap_or_default().to_string_lossy();
        series.push((name.into_owned(), patches));
    }
    Ok(series)
}

/// The entries of a folder in name order.
fn sorted_entries(dir: &Path) -> Result<Vec<PathBuf>> {
    let rd = fs::read_dir(dir).with_context(|| format!("could not read {}", dir.display()))?;
    let mut v: Vec<PathBuf> = rd.flatten().map(|e| e.path()).collect();
    v.sort();
    Ok(v)
}

/// The profiles in pgo\ fit only the clang that recorded them, which
/// pgo\llvm_version.txt names; with any other one the build goes without PGO.
fn pgo_matches(root: &Path) -> bool {
    let recorded = fsx::read_text(&root.join("pgo").join("llvm_version.txt")).unwrap_or_default();
    // A file saved by Notepad starts with a byte order mark.
    recorded.trim_start_matches('\u{feff}').trim() == config::LLVM_VERSION
}

fn progress_line(r: &Reporter, line: &str) {
    if let Some((a, b)) = ninja_progress(line)
        && b > 0
    {
        r.progress(Some(a as f32 / b as f32));
    }
}

/// CMake path: forward slashes.
fn cm(p: &Path) -> String {
    p.to_string_lossy().replace('\\', "/")
}

/// Compiler settings every Windows-target configure gets.
fn common_cmake_args(tc: &Toolchain) -> Vec<String> {
    let mut v = Vec::new();
    match &tc.cross_file {
        Some(f) => v.push(format!("-DCMAKE_TOOLCHAIN_FILE={}", cm(f))),
        None => {
            v.push(format!("-DCMAKE_C_COMPILER={}", cm(&tc.clang())));
            v.push(format!("-DCMAKE_CXX_COMPILER={}", cm(&tc.clangxx())));
            v.push(format!(
                "-DCMAKE_RC_COMPILER={}",
                cm(&tc.llvm_bin.join(format!("llvm-rc{EXE}")))
            ));
            v.push("-DCMAKE_LINKER_TYPE=LLD".into());
        }
    }
    v.push(format!("-DCMAKE_MAKE_PROGRAM={}", cm(&ninja_path(tc))));
    // Only the release C runtime is downloaded: CMake's compiler checks must not
    // link a Debug program (msvcrtd.lib). Without Visual Studio on the PC the
    // first configure failed with "could not open 'msvcrtd.lib'".
    v.push("-DCMAKE_TRY_COMPILE_CONFIGURATION=Release".into());
    v
}

/// The Python glslang's CMake files use. SDK v0.15 always builds glslang (v0.10
/// did only for Vulkan), so its configure stops on a PC without Python. Passed
/// every time: it also replaces one an earlier configure found that is gone.
fn python_arg(tc: &Toolchain) -> String {
    format!("-DPYTHON_EXECUTABLE={}", cm(&tc.python))
}

fn ninja_path(tc: &Toolchain) -> PathBuf {
    tc.env.path_prefix[2].join(format!("ninja{EXE}"))
}

fn prepare_sdk_source(
    r: &Reporter,
    tc: &Toolchain,
    sdk_src: &Path,
    commit: &str,
    series: &[(String, Vec<PathBuf>)],
) -> Result<()> {
    let git = |args: &[&str]| {
        let mut c = tc.env.command(&tc.git);
        c.arg("-C").arg(sdk_src).args(args);
        c
    };
    // A clone made for another SDK version is made again: checkout leaves the
    // submodule folders the old version had (v0.15 dropped eight and renamed
    // thirdparty/vulkan-headers to Vulkan-Headers), and the SDK's configure
    // stops on any thirdparty folder it does not know.
    if sdk_src.join(".git").is_dir() {
        clear_git_locks(r, sdk_src);
        if sdk_clone_is_stale(tc, sdk_src, commit) {
            r.status("Removing the ReXGlue SDK download of another SDK version");
            fsx::remove_dir(sdk_src)?;
        }
    }
    if !sdk_src.join(".git").is_dir() {
        r.status("Downloading the ReXGlue SDK");
        let clone = || {
            let mut c = tc.env.command(&tc.git);
            c.args(["clone", "-c", "core.autocrlf=false", config::SDK_REPO])
                .arg(sdk_src);
            c
        };
        fsx::remove_dir(sdk_src)?;
        // A second try when the connection drops during the long download.
        if run(r, clone(), "Downloading the ReXGlue SDK", |_| {}).is_err() {
            r.check()?;
            fsx::remove_dir(sdk_src)?;
            r.log("The download stopped; trying once more.");
            run(r, clone(), "Downloading the ReXGlue SDK", |_| {})
                .context("Check your internet connection.")?;
        }
    }
    clear_git_locks(r, sdk_src);
    // A patch series an earlier run stopped in the middle of.
    stop_am(tc, sdk_src);
    r.status(format!(
        "Checking out ReXGlue SDK {} and its dependencies",
        short(commit)
    ));
    let checkout = [
        "-c",
        "advice.detachedHead=false",
        "checkout",
        "--force",
        "-B",
        "saints-reborn/sdk",
        commit,
    ];
    if run(r, git(&checkout), "git checkout", |_| {}).is_err() {
        // A clone made for an older SDK version does not have the commit yet.
        run(
            r,
            git(&["fetch", "--tags", "origin"]),
            "Downloading the ReXGlue SDK update",
            |_| {},
        )?;
        run(r, git(&checkout), "git checkout", |_| {})?;
    }
    // Files an older version of the patches added (checkout --force leaves them).
    let _ = capture(&mut git(&[
        "clean",
        "-fdq",
        "--",
        "include",
        "src",
        "resources",
        "cmake",
        "tools",
        "tests",
        "docs",
    ]));
    if run(
        r,
        git(&[
            "submodule",
            "update",
            "--init",
            "--recursive",
            "--force",
            "--depth",
            "1",
        ]),
        "git submodule",
        |_| {},
    )
    .is_err()
    {
        run(
            r,
            git(&["submodule", "update", "--init", "--recursive", "--force"]),
            "Downloading the SDK dependencies",
            |_| {},
        )?;
    }
    #[cfg(windows)]
    fix_mspack_links(sdk_src);

    // One commit per patch, made with the patch's own date, so the SDK commit
    // is the same on every PC: no signing, no hooks, Setup's own committer
    // whatever the PC's git settings are.
    let no_hooks = sdk_src.with_file_name("git-no-hooks");
    fs::create_dir_all(&no_hooks)?;
    let hooks = format!("core.hooksPath={}", no_hooks.display());
    for (topic, patches) in series {
        if patches.is_empty() {
            continue;
        }
        r.status(format!(
            "Applying the Saints Row SDK patches: {topic} ({})",
            patches.len()
        ));
        let mut c = git(&[
            "-c",
            "commit.gpgSign=false",
            "-c",
            &hooks,
            "-c",
            "user.name=Saints Reborn setup",
            "-c",
            "user.email=setup@saintsreborn.invalid",
            "am",
            "--keep-cr",
            "--whitespace=nowarn",
            "--committer-date-is-author-date",
        ]);
        c.args(patches)
            .env("GIT_COMMITTER_NAME", "Saints Reborn setup")
            .env("GIT_COMMITTER_EMAIL", "setup@saintsreborn.invalid")
            .env_remove("GIT_COMMITTER_DATE");
        if run(r, c, "Applying the SDK patches", |_| {}).is_err() {
            stop_am(tc, sdk_src);
            bail!(
                "The SDK patches in {topic} do not apply. Delete the build folder and press Install again."
            );
        }
    }
    Ok(())
}

/// True when the SDK clone lacks `commit`, or has a thirdparty folder that
/// `commit` does not have (a submodule of another SDK version).
fn sdk_clone_is_stale(tc: &Toolchain, sdk_src: &Path, commit: &str) -> bool {
    let mut c = tc.env.command(&tc.git);
    c.arg("-C").arg(sdk_src);
    c.args(["ls-tree", "--name-only", commit, "--", "thirdparty/"]);
    let Some(known) = capture(&mut c) else {
        return true;
    };
    let known: Vec<&str> = known.lines().collect();
    let Ok(rd) = fs::read_dir(sdk_src.join("thirdparty")) else {
        return false;
    };
    for e in rd.flatten() {
        let name = format!("thirdparty/{}", e.file_name().to_string_lossy());
        if e.path().is_dir() && !known.contains(&name.as_str()) {
            return true;
        }
    }
    false
}

/// Ends a `git am` that stopped half way (an earlier run, or one that just
/// failed), so the next run starts clean.
fn stop_am(tc: &Toolchain, sdk_src: &Path) {
    let rebase = sdk_src.join(".git").join("rebase-apply");
    if !rebase.exists() {
        return;
    }
    let am = |arg: &str| {
        let mut c = tc.env.command(&tc.git);
        c.arg("-C").arg(sdk_src).args(["am", arg]);
        c
    };
    if capture(&mut am("--abort")).is_none() {
        let _ = capture(&mut am("--quit"));
    }
    let _ = fsx::remove_dir(&rebase);
}

/// Clears locks a killed or crashed git run left in `repo` (see
/// fsx::remove_git_locks) and says so in the log.
fn clear_git_locks(r: &Reporter, repo: &Path) {
    for p in fsx::remove_git_locks(repo) {
        r.log(format!("Removed a leftover git lock: {}", p.display()));
    }
}

/// Git on Windows checks libmspack's symlinked sources out as small text
/// files containing the link target; replace them with the real files.
#[cfg(windows)]
fn fix_mspack_links(sdk_src: &Path) {
    let dir = sdk_src
        .join("thirdparty")
        .join("libmspack")
        .join("cabextract")
        .join("mspack");
    let Ok(rd) = fs::read_dir(&dir) else { return };
    for e in rd.flatten() {
        let p = e.path();
        if e.metadata()
            .map(|m| m.is_file() && m.len() < 300)
            .unwrap_or(false)
            && let Ok(t) = fs::read_to_string(&p)
        {
            let t = t.trim();
            if t.starts_with("../") && !t.contains('\n') {
                let target = dir.join(t);
                if target.is_file() {
                    let _ = fs::copy(&target, &p);
                }
            }
        }
    }
}

/// The recompiler has to run on this PC: on Windows the SDK build installs
/// it; on Linux a native copy is built once.
fn host_rexglue(
    r: &Reporter,
    tc: &Toolchain,
    sdk_src: &Path,
    sdk_install: &Path,
    build: &Path,
    jobs: &str,
) -> Result<PathBuf> {
    if cfg!(windows) {
        let p = sdk_install.join("bin").join("rexglue.exe");
        fsx::require(&p, "The recompiler (rexglue.exe)")?;
        return Ok(p);
    }
    let host = build.join("host").join("sdk");
    r.status("Building the recompiler for this PC");
    let mut c = tc.env.command(&tc.cmake);
    c.arg("-S").arg(sdk_src).arg("-B").arg(&host).args([
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
    ]);
    c.arg(format!("-DCMAKE_C_COMPILER={}", cm(&tc.clang())));
    c.arg(format!("-DCMAKE_CXX_COMPILER={}", cm(&tc.clangxx())));
    c.args([
        "-DCMAKE_C_FLAGS=-march=x86-64-v2",
        "-DCMAKE_CXX_FLAGS=-march=x86-64-v2",
        "-DCMAKE_CXX_STANDARD=23",
    ]);
    c.arg("-DCMAKE_LINKER_TYPE=LLD");
    c.arg(format!("-DCMAKE_MAKE_PROGRAM={}", cm(&ninja_path(tc))));
    c.arg(python_arg(tc));
    // Only the recompiler is built here: SDL needs no window or sound
    // system, so no X11 / Wayland / ALSA development packages are needed.
    c.args([
        "-DSDL_UNIX_CONSOLE_BUILD=ON",
        "-DSDL_X11=OFF",
        "-DSDL_WAYLAND=OFF",
        "-DSDL_KMSDRM=OFF",
        "-DSDL_OPENGL=OFF",
        "-DSDL_OPENGLES=OFF",
        "-DSDL_ALSA=OFF",
        "-DSDL_JACK=OFF",
        "-DSDL_PIPEWIRE=OFF",
        "-DSDL_PULSEAUDIO=OFF",
        "-DSDL_SNDIO=OFF",
        "-DSDL_DBUS=OFF",
        "-DSDL_IBUS=OFF",
        "-DSDL_HIDAPI_LIBUSB=OFF",
    ]);
    run(r, c, "Configuring the recompiler", |_| {})?;
    let mut c = tc.env.command(&tc.cmake);
    c.arg("--build")
        .arg(&host)
        .args(["--target", "rexglue", "-j", jobs]);
    run(r, c, "Building the recompiler", |l| progress_line(r, l)).context(LINUX_DEPS)?;
    find_file(&host, "rexglue").context("The recompiler was built but not found")
}

const LINUX_DEPS: &str = "Building programs for this PC needs the C++ standard library headers of GCC 13 or \
    newer. Install them (Debian/Ubuntu: sudo apt install build-essential, on Ubuntu 22.04 also g++-13; Fedora: \
    sudo dnf install gcc-c++; Arch: sudo pacman -S base-devel) and press Install again";

fn find_file(dir: &Path, name: &str) -> Option<PathBuf> {
    for e in fs::read_dir(dir).ok()?.flatten() {
        let p = e.path();
        if p.is_dir() {
            if let Some(f) = find_file(&p, name) {
                return Some(f);
            }
        } else if p.file_name().map(|n| n == name).unwrap_or(false) {
            return Some(p);
        }
    }
    None
}

/// Compiles a small helper program for this PC (not for the game).
fn host_tool(
    r: &Reporter,
    tc: &Toolchain,
    out: &Path,
    sources: &[PathBuf],
    c_sources: &[PathBuf],
    includes: &[PathBuf],
) -> Result<()> {
    fs::create_dir_all(out.parent().unwrap())?;
    let objdir = out.with_extension("obj.d");
    fs::create_dir_all(&objdir)?;
    let mut objs = Vec::new();
    for (i, s) in c_sources.iter().enumerate() {
        let o = objdir.join(format!("c{i}.o"));
        let mut c = tc.env.command(tc.clang());
        c.args([
            "-O2",
            "-c",
            "-D_CRT_SECURE_NO_WARNINGS",
            "-D_CRT_NONSTDC_NO_DEPRECATE",
        ]);
        for inc in includes {
            c.arg("-I").arg(inc);
        }
        c.arg(s).arg("-o").arg(&o);
        run(r, c, "Compiling a helper", |_| {})?;
        objs.push(o);
    }
    let mut c = tc.env.command(tc.clangxx());
    c.args([
        "-std=c++20",
        "-O2",
        "-fuse-ld=lld",
        "-D_CRT_SECURE_NO_WARNINGS",
    ]);
    for inc in includes {
        c.arg("-I").arg(inc);
    }
    c.args(sources).args(&objs).arg("-o").arg(out);
    let res = run(r, c, "Compiling a helper", |_| {});
    if cfg!(windows) {
        res
    } else {
        res.context(LINUX_DEPS)
    }
}

/// The players' saves live inside dist/game: `545107D1/profile/<name>` (the
/// multiplayer character with its cash, profile settings) and the content
/// folders named by a 16-digit profile id (single-player saves). Replacing the
/// game files (a disc image or game folder chosen during an update) used to
/// delete them with the rest of dist/game. They are moved aside first and put
/// back afterwards, also when copying or extracting fails.
struct KeptSaves {
    game_dir: PathBuf,
    keep: PathBuf,
    names: Vec<std::ffi::OsString>,
}

impl KeptSaves {
    fn take(r: &Reporter, game_dir: &Path) -> Result<Self> {
        let keep = game_dir.with_file_name("game_saves_kept");
        let mut names = Vec::new();
        if let Ok(rd) = fs::read_dir(game_dir) {
            for e in rd.flatten() {
                let name = e.file_name();
                let n = name.to_string_lossy();
                let save_dir =
                    (n.len() == 8 || n.len() == 16) && n.chars().all(|c| c.is_ascii_hexdigit());
                if !save_dir || !e.path().is_dir() {
                    continue;
                }
                fs::create_dir_all(&keep)?;
                let to = keep.join(&name);
                if to.exists() {
                    // Left over from an earlier run that stopped: that copy is the player's.
                    fsx::remove_dir(&e.path())?;
                } else {
                    fs::rename(e.path(), &to).with_context(|| {
                        format!("could not keep your saves ({})", e.path().display())
                    })?;
                }
                names.push(name);
            }
        }
        if let Ok(rd) = fs::read_dir(&keep) {
            for e in rd.flatten() {
                if !names.contains(&e.file_name()) {
                    names.push(e.file_name());
                }
            }
        }
        if !names.is_empty() {
            r.log("Keeping your saves (online character and money, profile, story saves).");
        }
        Ok(Self {
            game_dir: game_dir.to_path_buf(),
            keep,
            names,
        })
    }

    fn put_back(&self, r: &Reporter) -> Result<()> {
        if self.names.is_empty() {
            return Ok(());
        }
        fs::create_dir_all(&self.game_dir)?;
        for name in &self.names {
            let from = self.keep.join(name);
            if !from.exists() {
                continue;
            }
            let to = self.game_dir.join(name);
            if to.exists() {
                fsx::remove_dir(&to)?;
            }
            fs::rename(&from, &to).with_context(|| {
                format!(
                    "your saves are in {} - copy them back to {}",
                    from.display(),
                    to.display()
                )
            })?;
        }
        let _ = fs::remove_dir(&self.keep);
        r.log("Saves put back.");
        Ok(())
    }
}

fn get_game_files(
    r: &Reporter,
    tc: &Toolchain,
    o: &Options,
    root: &Path,
    game_dir: &Path,
) -> Result<()> {
    let replacing = match &o.game {
        GameSource::None => false,
        GameSource::Folder(src) => !same_dir(src, game_dir),
        GameSource::Iso(_) => !game_dir.join("default.xex").is_file(),
    };
    if !replacing {
        return replace_game_files(r, tc, o, root, game_dir);
    }
    let kept = KeptSaves::take(r, game_dir)?;
    let result = replace_game_files(r, tc, o, root, game_dir);
    let back = kept.put_back(r);
    result?;
    back
}

fn replace_game_files(
    r: &Reporter,
    tc: &Toolchain,
    o: &Options,
    root: &Path,
    game_dir: &Path,
) -> Result<()> {
    let have = game_dir.join("default.xex").is_file();
    match &o.game {
        GameSource::None => {
            if !have {
                bail!("The game files are missing. Choose your disc image (.iso) or game folder.");
            }
            r.log("Game files already in dist/game - skipping.");
        }
        GameSource::Folder(src) => {
            if have && same_dir(src, game_dir) {
                return Ok(());
            }
            r.status(format!("Copying the game files from {}", src.display()));
            fsx::remove_dir(game_dir)?;
            let mut n = 0u64;
            fsx::copy_tree(
                r,
                src,
                game_dir,
                &|name, _| name.eq_ignore_ascii_case("$SystemUpdate"),
                &mut n,
            )?;
            r.log(format!("Copied {n} files."));
        }
        GameSource::Iso(iso) => {
            if have {
                r.log("Game files already in dist/game - the disc image is not needed.");
                return Ok(());
            }
            let extractor = root
                .join("build")
                .join("host")
                .join(format!("xiso_extract{EXE}"));
            r.status("Building the disc image extractor");
            host_tool(
                r,
                tc,
                &extractor,
                &[root
                    .join("tools")
                    .join("xiso_extract")
                    .join("xiso_extract.cpp")],
                &[],
                &[],
            )?;
            r.status(format!(
                "Extracting the game from {} (about 6 GB)",
                iso.display()
            ));
            fsx::remove_dir(game_dir)?;
            let mut c = tc.env.command(&extractor);
            c.arg(iso).arg(game_dir);
            for s in ["$SystemUpdate", "layer1filler.bin", "layer2filler.bin"] {
                c.arg("--skip-name").arg(s);
            }
            run(r, c, "Extracting the disc image", |_| {})?;
        }
    }
    if !game_dir.join("default.xex").is_file() {
        bail!("The game files have no default.xex - is this an Xbox 360 Saints Row disc?");
    }
    Ok(())
}

fn same_dir(a: &Path, b: &Path) -> bool {
    match (fs::canonicalize(a), fs::canonicalize(b)) {
        (Ok(x), Ok(y)) => x == y,
        _ => false,
    }
}

/// The first update from the ReXGlue SDK v0.10 build keeps that game in
/// dist-v0.10, so a player whose PC has trouble with the new build can still
/// play the old one. Its programs, core parts, mods and settings are copied;
/// the game files and map packs are hard links to dist's (no second 6 GB, and
/// deleting dist-v0.10 never touches dist). v0.10 keeps its saves in
/// dist\game, and small files such as those are copies, so the two games'
/// saves stay apart (the new build copies them into dist\user once).
fn keep_v010(r: &Reporter, root: &Path, dist: &Path) {
    let keep = root.join("dist-v0.10");
    let v010 = dist.join("rexruntime.dll").exists() && !dist.join("rexkernel.dll").exists();
    if !v010 || keep.exists() {
        return;
    }
    r.status("Keeping the v0.10 game in dist-v0.10");
    let linked =
        |name: &str| name.eq_ignore_ascii_case("game") || name.eq_ignore_ascii_case("maps");
    let skipped = |name: &str, dir: bool| {
        let n = name.to_lowercase();
        (dir && (n == "user" || n == "logs")) || (!dir && n.ends_with(".log"))
    };
    let result = (|| -> Result<u64> {
        let mut copied = 0;
        let mut files = 0;
        fs::create_dir_all(&keep)?;
        for e in fs::read_dir(dist)? {
            let e = e?;
            let name = e.file_name().to_string_lossy().into_owned();
            let ty = e.file_type()?;
            if ty.is_symlink() || skipped(&name, ty.is_dir()) {
                continue;
            }
            let dest = keep.join(&name);
            if ty.is_dir() && linked(&name) {
                copied += fsx::link_tree(r, &e.path(), &dest, 4 << 20)?;
            } else if ty.is_dir() {
                fsx::copy_tree(r, &e.path(), &dest, &|n, d| skipped(n, d), &mut files)?;
            } else {
                copied += fs::copy(e.path(), &dest)?;
            }
        }
        Ok(copied)
    })();
    match result {
        Ok(_) => {
            let _ = fsx::write_text(
                &keep.join("README-v0.10.txt"),
                "Saints Reborn as it was before the update to ReXGlue SDK v0.15, kept by Setup.\n\
                 Play it with WhompaysModLoader.exe (or saintsrow.exe) in this folder if the new \
                 build has trouble on your PC. It uses its own saves (game\\B13EBABEBABEBABE here).\n\
                 Delete this folder when you no longer need it: the game files in it are links \
                 to dist\\game, so deleting it frees about 1 GB and leaves dist as it is.\n",
            );
            r.log(format!(
                "The v0.10 game is kept in {} (Start menu: Saints Reborn (v0.10)); \
                 delete that folder when you no longer need it.",
                keep.display()
            ));
        }
        Err(e) => {
            r.log(format!(
                "Could not keep the v0.10 game ({e:#}); the update goes on without it."
            ));
            let _ = fsx::remove_dir(&keep);
        }
    }
}

fn copy_to_dist(
    r: &Reporter,
    root: &Path,
    game_build: &Path,
    sdk_install: &Path,
    dist: &Path,
    eos: Option<&Path>,
) -> Result<()> {
    // The online pack files describe the runtime in dist, which changes now:
    // gone until the online step (the build's own runtime and co-op DLL are
    // Epic-less).
    for f in ["online_pack.txt", "online_pack_wanted.txt"] {
        let _ = fs::remove_file(dist.join(f));
    }
    // The mod loader first: it is the program most often still open.
    fs::copy(
        game_build.join("WhompaysModLoader.exe"),
        dist.join("WhompaysModLoader.exe"),
    )?;
    fs::copy(game_build.join("saintsrow.exe"), dist.join("saintsrow.exe"))?;
    // The SDK's modules (rexkernel.dll, rexgpu-xenos-d3d12.dll, SDL3.dll, ...),
    // which the game build also put next to saintsrow.exe. rexruntime.dll and
    // rexgpu-xenos.dll were the runtime of SDK v0.10 and are not used any more.
    for old in ["rexruntime.dll", "rexgpu-xenos.dll"] {
        let _ = fs::remove_file(dist.join(old));
    }
    for e in fs::read_dir(sdk_install.join("bin"))? {
        let p = e?.path();
        if p.extension()
            .map(|x| x.eq_ignore_ascii_case("dll"))
            .unwrap_or(false)
        {
            fs::copy(&p, dist.join(p.file_name().unwrap()))?;
        }
    }

    // Whompay's Mod Loader: the mods folder, bundled mods and examples (off by default).
    let mods = dist.join("mods");
    fs::create_dir_all(&mods)?;
    let mod_skip = |name: &str, is_dir: bool| {
        !is_dir
            && ["*.c", "*.cpp", "*.ps1"]
                .iter()
                .any(|p| fsx::glob_match(name, p))
    };
    let mut n = 0;
    for parent in [
        root.join("modding").join("examples"),
        root.join("modding").join("mods"),
    ] {
        let Ok(rd) = fs::read_dir(&parent) else {
            continue;
        };
        for e in rd.flatten() {
            if e.file_type()?.is_dir() {
                fsx::copy_tree(r, &e.path(), &mods.join(e.file_name()), &mod_skip, &mut n)?;
            }
        }
    }
    fs::create_dir_all(mods.join("ExampleNative"))?;
    fs::copy(
        game_build.join("ExampleNative.dll"),
        mods.join("ExampleNative").join("ExampleNative.dll"),
    )?;
    fs::create_dir_all(mods.join("WhompaysTrainer"))?;
    fs::copy(
        game_build.join("WhompaysTrainer.dll"),
        mods.join("WhompaysTrainer").join("WhompaysTrainer.dll"),
    )?;

    // Built-in parts: always on, not in the mod list.
    let core = dist.join("core");
    let core_skip = |name: &str, is_dir: bool| {
        !is_dir
            && (["*.png", "*.py", "*.c", "*.cpp", "*.h", "*.ps1", "*.bak*"]
                .iter()
                .any(|p| fsx::glob_match(name, p))
                || name.eq_ignore_ascii_case("join_ip.txt"))
    };
    for e in fs::read_dir(root.join("core"))?.flatten() {
        if e.file_type()?.is_dir() {
            fsx::copy_tree(r, &e.path(), &core.join(e.file_name()), &core_skip, &mut n)?;
        }
    }
    let coop = core.join("WhompaysCoop");
    fs::create_dir_all(&coop)?;
    fs::copy(
        game_build.join("WhompaysCoop.dll"),
        coop.join("WhompaysCoop.dll"),
    )?;
    let join = coop.join("join_ip.txt");
    if !join.exists() {
        // Co-op was a mod before it was built in: keep an older install's join code / IP.
        let old = mods.join("WhompaysCoop").join("join_ip.txt");
        let src = if old.exists() {
            old
        } else {
            root.join("core").join("WhompaysCoop").join("join_ip.txt")
        };
        if src.exists() {
            fs::copy(src, &join)?;
        }
    }
    if let Some(e) = eos {
        fs::create_dir_all(coop.join("eos"))?;
        fs::copy(
            e.join("SDK").join("Bin").join("EOSSDK-Win64-Shipping.dll"),
            coop.join("eos").join("EOSSDK-Win64-Shipping.dll"),
        )?;
        if e.join("eos.ini").exists() {
            fs::copy(e.join("eos.ini"), coop.join("eos.ini"))?;
        }
        // The Epic part of the online layer, which saintsrow.exe loads from
        // its own folder (the online pack's copy for other builds).
        fs::copy(
            game_build.join("SaintsRebornOnline.dll"),
            dist.join("SaintsRebornOnline.dll"),
        )?;
    }
    Ok(())
}

/// Builds a tool that reads the player's own packfiles (tools/<name>/<name>.cpp),
/// or finds the one the game build made.
fn packfile_tool(
    r: &Reporter,
    tc: &Toolchain,
    root: &Path,
    game_build: &Path,
    name: &str,
) -> Result<PathBuf> {
    if cfg!(windows) {
        return Ok(game_build.join(format!("{name}.exe")));
    }
    // The game build made a Windows program; build one for this PC.
    let out = root.join("build").join("host").join(name);
    let zlib = game_build.join("_deps").join("zlib-src");
    let zc: Vec<PathBuf> = [
        "adler32", "compress", "crc32", "deflate", "inffast", "inflate", "inftrees", "trees",
        "uncompr", "zutil",
    ]
    .iter()
    .map(|n| zlib.join(format!("{n}.c")))
    .collect();
    let wml = root.join("project").join("src").join("wml");
    host_tool(
        r,
        tc,
        &out,
        &[
            root.join("tools").join(name).join(format!("{name}.cpp")),
            wml.join("packfile.cpp"),
        ],
        &zc,
        &[wml, zlib],
    )?;
    Ok(out)
}

/// Keyboard/mouse button pictures, made from the player's own game files
/// (they contain parts of the game's textures, so they are not downloaded).
fn make_glyphs(
    r: &Reporter,
    tc: &Toolchain,
    root: &Path,
    game_build: &Path,
    game_dir: &Path,
    dist: &Path,
) -> Result<()> {
    let mut c = tc
        .env
        .command(&packfile_tool(r, tc, root, game_build, "glyphgen")?);
    c.arg(game_dir.join("packfiles"))
        .arg(root.join("tools").join("glyphgen").join("art.txt"))
        .arg(dist.join("kbm_ui.bin"));
    run(r, c, "glyphgen", |_| {})
}

/// Clothes fix: new bone weights for a few models, worked out from the
/// player's own game files.
fn make_clothes(
    r: &Reporter,
    tc: &Toolchain,
    root: &Path,
    game_build: &Path,
    game_dir: &Path,
    dist: &Path,
) -> Result<()> {
    let mut c = tc
        .env
        .command(&packfile_tool(r, tc, root, game_build, "clothesfix")?);
    c.arg(game_dir.join("packfiles")).arg(
        dist.join("core")
            .join("ClothesFix")
            .join("clothes.bin"),
    );
    run(r, c, "clothesfix", |_| {})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_downloaded_but_unbuilt_update_is_not_current() {
        let root = std::env::temp_dir().join(format!("sr-setup-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let dist = root.join("dist");
        let stamps = Stamps(root.join("build").join("stamps"));
        fs::create_dir_all(&dist).unwrap();
        fs::create_dir_all(&stamps.0).unwrap();
        fs::write(dist.join("saintsrow.exe"), "x").unwrap();
        fs::write(dist.join("WhompaysModLoader.exe"), "x").unwrap();
        stamps.mark("toolchain", config::TOOLCHAIN_ID).unwrap();
        // An install from before the stamp, then a finished build.
        assert!(!game_is_current(&dist, &stamps, "aaa"));
        stamps.mark("built", "aaa").unwrap();
        assert!(game_is_current(&dist, &stamps, "aaa"));
        // The source moved on, the game did not.
        assert!(!game_is_current(&dist, &stamps, "bbb"));
        assert!(!game_is_current(&dist, &stamps, ""));
        fs::remove_file(dist.join("saintsrow.exe")).unwrap();
        assert!(!game_is_current(&dist, &stamps, "aaa"));
        let _ = fs::remove_dir_all(&root);
    }
}
