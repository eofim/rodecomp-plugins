//! The English fan translation of llchrisll (ROenglishRE, Renewal) synced into a client: what its
//! Tools/ClientGenerator.bat builds for a Renewal client, downloaded from GitHub as a zip of one commit, plus the plugin
//! settings that make the client read it (the equivalent of its WARP session).
//!
//! The overlay, later layers winning:
//! 1. `Translation/Renewal/**`;
//! 2. every `Translation/Compatibility/<date>/` up to the client's compatibility date, ascending (its `Renewal/`
//!    subfolder when it has one);
//! 3. minus the files ClientGenerator.bat deletes for newer clients ([`DELETED_SINCE`]);
//! 4. `Additions/SystemEN/**` as `SystemEN/**` and `Additions/data/luafiles514/**` (AdditionsGenerator.bat's "all in
//!    one" for this client, dated variants left out), minus [`ADDITIONS_SKIPPED`];
//! 5. `Addons/Custom Lua Support/**`: the `cls\` files LuaOverrides' default settings load;
//!
//! never the files of [`EXCLUDED`]. `plugins/translation.state` records what was written (size and SHA-256 of each
//! file) and which of the user's files were backed up before being overwritten, so an update writes only what changed
//! and deletes only what it wrote, and `remove` puts everything back.
//!
//! The repository stores Korean names as CP949 bytes read as Windows-1252 (`À¯ÀúÀÎÅÍÆäÀÌ½º` is `유저인터페이스`). The
//! client asks for those CP949 bytes through the ANSI file API (`CreateFileA`, `FindFirstFileA`), which Windows turns
//! into a Unicode name with the process's ANSI code page; so each file is written under the name that conversion
//! gives on this machine ([`disk_name`]): Korean under code page 949, the repository's spelling under 1252, and
//! U+FFFD runs under 65001 (UTF-8), where some distinct Korean names become the same name.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use sha2::{Digest, Sha256};
use toml_edit::{DocumentMut, InlineTable, Item, Table};

use crate::manifest::{self, is_disabled};
use crate::ops::{Client, EXIT_OK, Outcome, Refused};
use crate::resolve;
use crate::settings::Value;
use crate::setup::{Staging, io_refused};
use crate::status::Processes;

/// Where the translation comes from, laid out like ROenglishRE (`Translation/Renewal/`,
/// `Translation/Compatibility/<date>/`, `Additions/`, `Addons/Custom Lua Support/`): a GitHub repository
/// (llchrisll's, a fork or another translation) or a local folder (a clone or an unzipped copy, read as it is).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Repository {
    GitHub { owner: String, name: String },
    Folder(PathBuf),
}

impl Default for Repository {
    fn default() -> Repository {
        Repository::GitHub { owner: "llchrisll".to_owned(), name: "ROenglishRE".to_owned() }
    }
}

impl Repository {
    /// A GitHub git URL (`https://github.com/owner/name.git`; `.git`, a trailing `/` and `http://` accepted), or the
    /// path of an existing local folder.
    pub fn parse(text: &str) -> Result<Repository, String> {
        let text = text.trim().trim_matches('"');
        let invalid = || {
            format!("'{text}' is neither a GitHub git URL (like {}) nor an existing folder", Repository::default().git_url())
        };
        let Some(path) = ["https://github.com/", "http://github.com/"].iter().find_map(|prefix| text.strip_prefix(prefix)) else {
            let folder = Path::new(text);
            return if !text.is_empty() && folder.is_dir() { Ok(Repository::Folder(folder.to_owned())) } else { Err(invalid()) };
        };
        let path = path.trim_end_matches('/');
        let path = path.strip_suffix(".git").unwrap_or(path);
        let (owner, name) = path.split_once('/').ok_or_else(invalid)?;
        // GitHub's own characters; `.` and `..` would make the API URL point elsewhere.
        let valid = |part: &str| {
            !part.is_empty() && part != "." && part != ".." && part.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_.".contains(&b))
        };
        if !valid(owner) || !valid(name) {
            return Err(invalid());
        }
        Ok(Repository::GitHub { owner: owner.to_owned(), name: name.to_owned() })
    }

    /// `owner/name` or the folder, for messages.
    pub fn slug(&self) -> String {
        match self {
            Repository::GitHub { owner, name } => format!("{owner}/{name}"),
            Repository::Folder(path) => path.display().to_string(),
        }
    }

    /// What the user types and [`Repository::parse`] reads back: `https://github.com/owner/name.git` or the folder.
    pub fn git_url(&self) -> String {
        match self {
            Repository::GitHub { .. } => format!("https://github.com/{}.git", self.slug()),
            Repository::Folder(path) => path.display().to_string(),
        }
    }

    /// The repository's web page, or the folder.
    pub fn url(&self) -> String {
        match self {
            Repository::GitHub { .. } => format!("https://github.com/{}", self.slug()),
            Repository::Folder(path) => path.display().to_string(),
        }
    }

    /// The GitHub API root; a folder has none.
    fn api(&self) -> Result<String, String> {
        match self {
            Repository::GitHub { .. } => Ok(format!("https://api.github.com/repos/{}", self.slug())),
            Repository::Folder(path) => Err(format!("{} is a local folder: it has no versions", path.display())),
        }
    }

    /// Whether [`RECOMMENDED`] applies: it is a commit of llchrisll's repository.
    pub fn is_default(&self) -> bool {
        *self == Repository::default()
    }

    pub fn is_folder(&self) -> bool {
        matches!(self, Repository::Folder(_))
    }
}

/// The commit of the default repository tested with this client: it starts with no Lua error (2026-11-07, "Quick fix
/// - 7th November 2026"). Older ones break it: the client's own GRF tables are from 2026-02 and older commits lack the
/// ids they use (957b0f2 and 3411b37 fail on SkillInfoList, StateIconImgInfo, PetInfo). It names one world map image
/// the client lacks (Muspelheim), a harmless line in the chat.
pub const RECOMMENDED: &str = "0684eddba47f87f6c77a14c25416e86a35d30461";

/// Which commit `install`/`update` use: the newest one on master, or a fixed one.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub enum Version {
    #[default]
    Latest,
    Pinned(String),
}

impl Version {
    /// `latest`, `recommended`, or a commit sha (7 to 40 hex digits).
    pub fn parse(text: &str) -> Result<Version, String> {
        let text = text.trim();
        match text {
            "latest" => Ok(Version::Latest),
            "recommended" => Ok(Version::Pinned(RECOMMENDED.to_owned())),
            _ if (7..=40).contains(&text.len()) && text.bytes().all(|byte| byte.is_ascii_hexdigit()) => {
                Ok(Version::Pinned(text.to_ascii_lowercase()))
            }
            _ => Err(format!("'{text}' is not latest, recommended or a commit sha")),
        }
    }

    /// What [`Version::parse`] reads back: `latest`, `recommended` or the sha.
    pub fn as_setting(&self) -> &str {
        match self {
            Version::Latest => "latest",
            Version::Pinned(sha) if sha == RECOMMENDED => "recommended",
            Version::Pinned(sha) => sha,
        }
    }
}

/// One commit of the repository, for the version list.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Commit {
    pub sha: String,
    /// `YYYY-MM-DD`.
    pub date: String,
    /// The first line of the message.
    pub title: String,
}

/// The size of the repository zip in 2026, for the confirmation; the download reports the real size.
pub const APPROXIMATE_DOWNLOAD_MB: u64 = 75;

/// The date of the Ragexe rodecomp decompiles: the compatibility date is the newest one of the repository not after it.
pub const EXE_DATE: &str = "2026-02-19";
/// A Compatibility folder with Pre-Renewal files only.
const PRE_RENEWAL_ONLY: &str = "2012-04-10";

/// `<client>/plugins/translation.state`: TOML, but not named `*.toml`, which `plugins\` keeps for plugin manifests.
pub const MANIFEST_FILE: &str = "translation.state";
/// Where the manifest was first written; read once and renamed to [`MANIFEST_FILE`].
const OLD_MANIFEST_FILE: &str = "translation.toml";
/// `<client>/plugins/translation-backup/<path>`: the user's files the translation replaced.
pub const BACKUP_DIR: &str = "translation-backup";

/// Never copied (lowercase, client-relative): GrfsEmbedded owns the archive list (their DATA.ini lists their GRFs),
/// ClientInfo owns the server (their clientinfo files point at a server of their choice), and cps.dll is the game's.
pub const EXCLUDED: &[&str] = &["data.ini", "cps.dll", "data/clientinfo.xml", "data/sclientinfo.xml"];

/// Deleted by ClientGenerator.bat after the overlay from a compatibility date on (lowercase; a trailing `/` is a
/// folder).
const DELETED_SINCE: &[(&str, &str)] = &[
    ("data/luafiles514/lua files/hateffectinfo/", "2023-09-20"),
    ("data/luafiles514/lua files/selectpackage/selectpackageitem.lub", "2025-06-18"),
];

/// The plugins the translation needs turned on.
pub const PLUGINS: &[&str] = &["ReadDataFolderFirst", "CustomPaths", "LuaOverrides"];

/// CustomPaths settings and their values (client-relative; a value without extension is a LuaScript name, the file
/// being `<value>.lub`). Each is set only when its file exists after the sync. The client opens these with `looseOnly`
/// (or by plain path), so the files are read from the client folder, not under LuaFiles514\.
const CUSTOM_PATHS: &[(&str, &str)] = &[
    ("ItemInfo", r"SystemEN\itemInfo.lua"),
    ("AchievementList", r"SystemEN\achievements.lub"),
    ("TownInfo", r"SystemEN\Towninfo.lub"),
    // mapInfo.lub is the full table; mapinfo_C.lub only holds custom entries that mapInfo.lub merges in.
    ("MapInfo", r"SystemEN\mapInfo.lub"),
    ("Tipbox", r"SystemEN\tipbox.lub"),
    ("Spopup", r"SystemEN\spopup.lub"),
    ("CheckAttendance", r"SystemEN\CheckAttendance.lub"),
    ("PrivateAirplane", r"SystemEN\PrivateAirplane.lub"),
    ("PetEvolution", r"SystemEN\PetEvolution.lub"),
    ("ChangeMaterial", r"SystemEN\ChangeMaterial.lub"),
    ("QuestClassificationInfo", r"SystemEN\QuestClassificationInfo.lub"),
    ("MonsterSizeEffect", r"SystemEN\monster_size_effect.lub"),
    ("RuneDesc", r"SystemEN\Rune\desc.lub"),
    ("RuneSetDesc", r"SystemEN\Rune\set_desc.lub"),
    ("ItemDecom", r"SystemEN\Rune\itemDecom.lub"),
    ("RuneInfo", r"SystemEN\Rune\info.lub"),
    ("RuneSetInfo", r"SystemEN\Rune\set_info.lub"),
    ("RuneSystemTable", r"SystemEN\Rune\System_table.lub"),
    ("RuneSystemId", r"SystemEN\Rune\systemid.lub"),
    ("RuneSetReward", r"SystemEN\Rune\set_reward.lub"),
    ("RuneSystemInfo", r"SystemEN\Rune\systemInfo"),
    ("OngoingQuestInfoList", r"SystemEN\OngoingQuests"),
    ("RecommendedQuestInfoList", r"SystemEN\RecommendedQuests"),
];

/// How far a sync is.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Progress {
    pub downloaded: u64,
    /// The download size when the server says it (GitHub's generated zips have none).
    pub total: Option<u64>,
    pub extracted: usize,
    pub to_extract: usize,
}

/// One file the translation wrote.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileRecord {
    pub size: u64,
    pub sha256: String,
}

/// `plugins/translation.state`: what is installed. File paths are client-relative with `/`, as written on disk.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Installed {
    pub repository: Repository,
    pub commit: String,
    /// The version asked for; `update` follows it.
    pub version: Version,
    /// [`RULES`] when it was applied: a newer one re-applies the same commit.
    pub rules: u32,
    pub compatibility: String,
    /// UTC, RFC 3339.
    pub installed: String,
    pub files: BTreeMap<String, FileRecord>,
    /// Paths whose original the user had is in [`BACKUP_DIR`].
    pub backups: BTreeSet<String>,
}

impl Installed {
    /// None when the translation is not installed.
    pub fn read(plugins: &Path) -> Result<Option<Installed>, String> {
        let path = plugins.join(MANIFEST_FILE);
        let old = plugins.join(OLD_MANIFEST_FILE);
        if !path.exists() && old.is_file() {
            fs::rename(&old, &path).map_err(|error| format!("renaming {} to {MANIFEST_FILE}: {error}", old.display()))?;
        }
        let text = match fs::read_to_string(&path) {
            Ok(text) => text,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(error) => return Err(format!("{}: {error}", path.display())),
        };
        Installed::parse(&text).map(Some).map_err(|why| format!("{}: {why}", path.display()))
    }

    fn parse(text: &str) -> Result<Installed, String> {
        let document: DocumentMut = text.parse().map_err(|error: toml_edit::TomlError| error.message().to_owned())?;
        let string = |key: &str| document.get(key).and_then(Item::as_str).map(str::to_owned).ok_or_else(|| format!("no {key}"));
        let mut installed = Installed {
            repository: match document.get("repository").and_then(Item::as_str) {
                Some(text) if text.contains("://") => Repository::parse(text)?,
                // `owner/name`: how the first version with repositories stored it.
                Some(text) if text.matches('/').count() == 1 && !text.contains(['\\', ':']) && !text.starts_with(['/', '.']) => {
                    Repository::parse(&format!("https://github.com/{text}"))?
                }
                // A local folder, kept even if it is gone since (the next update then says so).
                Some(text) => Repository::Folder(PathBuf::from(text)),
                None => Repository::default(),
            },
            commit: string("commit")?,
            version: match document.get("version").and_then(Item::as_str) {
                Some(text) => Version::parse(text)?,
                None => Version::Latest,
            },
            rules: document.get("rules").and_then(Item::as_integer).unwrap_or(0) as u32,
            compatibility: string("compatibility")?,
            installed: string("installed")?,
            ..Installed::default()
        };
        if let Some(backups) = document.get("backups").and_then(Item::as_array) {
            installed.backups = backups.iter().filter_map(|value| value.as_str().map(str::to_owned)).collect();
        }
        if let Some(files) = document.get("files").and_then(Item::as_table_like) {
            for (path, item) in files.iter() {
                let table = item.as_table_like().ok_or_else(|| format!("files.{path}: not a table"))?;
                let size = table.get("size").and_then(Item::as_integer).ok_or_else(|| format!("files.{path}: no size"))?;
                let sha256 = table.get("sha256").and_then(Item::as_str).ok_or_else(|| format!("files.{path}: no sha256"))?;
                installed.files.insert(path.to_owned(), FileRecord { size: size as u64, sha256: sha256.to_owned() });
            }
        }
        Ok(installed)
    }

    fn to_toml(&self) -> String {
        let mut document = DocumentMut::new();
        document["repository"] = toml_edit::value(self.repository.git_url());
        document["commit"] = toml_edit::value(&self.commit);
        document["version"] = toml_edit::value(self.version.as_setting());
        document["rules"] = toml_edit::value(i64::from(self.rules));
        document["compatibility"] = toml_edit::value(&self.compatibility);
        document["installed"] = toml_edit::value(&self.installed);
        document["backups"] = toml_edit::value(self.backups.iter().map(String::as_str).collect::<toml_edit::Array>());
        let mut files = Table::new();
        for (path, record) in &self.files {
            let mut entry = InlineTable::new();
            entry.insert("size", (record.size as i64).into());
            entry.insert("sha256", record.sha256.as_str().into());
            files.insert(path, Item::Value(entry.into()));
        }
        document["files"] = Item::Table(files);
        let mut text = String::from(
            "# Written by ro-plugins: the English translation (ROenglishRE) installed in this client. Do not edit; use\n\
             # ro-plugins translation update/remove.\n",
        );
        text.push_str(&document.to_string());
        text
    }

    pub fn short_commit(&self) -> &str {
        &self.commit[..self.commit.len().min(7)]
    }

    /// The day it was installed, `YYYY-MM-DD`.
    pub fn date(&self) -> &str {
        &self.installed[..self.installed.len().min(10)]
    }
}

// ---- overlay -----------------------------------------------------------------------------------------------------

/// The `YYYY-MM-DD` folders of `Translation/Compatibility/` among repository paths, ascending, without the Pre-Renewal
/// one.
pub fn compatibility_dates<'a>(paths: impl IntoIterator<Item = &'a str>) -> Vec<String> {
    let dates: BTreeSet<&str> = paths
        .into_iter()
        .filter_map(|path| path.strip_prefix("Translation/Compatibility/")?.split('/').next())
        .filter(|date| is_date(date) && *date != PRE_RENEWAL_ONLY)
        .collect();
    dates.into_iter().map(str::to_owned).collect()
}

fn is_date(text: &str) -> bool {
    let bytes = text.as_bytes();
    bytes.len() == 10
        && bytes.iter().enumerate().all(|(index, byte)| if index == 4 || index == 7 { *byte == b'-' } else { byte.is_ascii_digit() })
}

/// The newest date of `dates` not after `exe_date` (ISO dates order as strings).
pub fn compatibility_for(dates: &[String], exe_date: &str) -> Option<String> {
    dates.iter().filter(|date| date.as_str() <= exe_date).max().cloned()
}

/// One file of the overlay: its repository path and its client-relative path in the repository's spelling.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Source {
    pub repo: String,
    pub target: String,
}

/// The overlay for `compatibility` from repository paths (directories end with `/` and are skipped), by lowercase
/// target, in the order of the module comment.
pub fn overlay<'a>(paths: impl IntoIterator<Item = &'a str> + Clone, compatibility: &str) -> BTreeMap<String, Source> {
    // (prefix, a folder under it that is not part of the layer)
    let mut layers: Vec<(String, Option<String>)> = vec![("Translation/Renewal/".into(), None)];
    for date in compatibility_dates(paths.clone()).into_iter().filter(|date| date.as_str() <= compatibility) {
        let root = format!("Translation/Compatibility/{date}/");
        let renewal = format!("{root}Renewal/");
        if paths.clone().into_iter().any(|path| path.starts_with(&renewal)) {
            layers.push((renewal, None));
        } else {
            let pre_renewal = format!("{root}Pre-Renewal/");
            layers.push((root, Some(pre_renewal)));
        }
    }
    let add = |files: &mut BTreeMap<String, Source>, prefix: &str, into: &str, skip: Option<&str>, accept: &dyn Fn(&str) -> bool| {
        for path in paths.clone() {
            let Some(rest) = path.strip_prefix(prefix) else { continue };
            if rest.is_empty() || path.ends_with('/') || skip.is_some_and(|skip| path.starts_with(skip)) || !accept(rest) {
                continue;
            }
            let target = format!("{into}{rest}");
            let key = target.to_lowercase();
            if !EXCLUDED.contains(&key.as_str()) {
                files.insert(key, Source { repo: path.to_owned(), target });
            }
        }
    };
    let mut files = BTreeMap::new();
    for (prefix, skip) in &layers {
        add(&mut files, prefix, "", skip.as_deref(), &|_| true);
    }
    for (deleted, since) in DELETED_SINCE {
        if compatibility >= *since {
            files.retain(|key, _| if deleted.ends_with('/') { !key.starts_with(deleted) } else { key != deleted });
        }
    }
    // Additions: the undated folders, then the dated ones (`Rune 20250802/`, `lua files 20250802/`) not after the
    // client, oldest first, each over its undated folder, as AdditionsGenerator.bat does. Newer commits merged them.
    let is_day = |text: &str| text.len() == 8 && text.bytes().all(|b| b.is_ascii_digit());
    let exe_day = EXE_DATE.replace('-', "");
    let mut dated: Vec<(String, String, String)> = Vec::new();
    for path in paths.clone() {
        if !path.starts_with("Additions/") {
            continue;
        }
        // The first folder named `<name> <yyyymmdd>`: e.g. `Additions/data/luafiles514/lua files 20250802/`.
        let mut prefix = String::new();
        for part in path.split('/').collect::<Vec<_>>().split_last().map_or(&[][..], |(_, folders)| folders) {
            if let Some((name, day)) = part.rsplit_once(' ').filter(|(_, day)| is_day(day)) {
                if day <= exe_day.as_str() {
                    dated.push((day.to_owned(), format!("{prefix}{part}/"), format!("{prefix}{name}/")));
                }
                break;
            }
            prefix.push_str(part);
            prefix.push('/');
        }
    }
    dated.sort();
    dated.dedup();
    let in_dated_folder =
        |path: &str| path.split('/').rev().skip(1).any(|part| part.rsplit_once(' ').is_some_and(|(_, day)| is_day(day)));
    let additions = |files: &mut BTreeMap<String, Source>, from: &str, undated: &str| {
        let nested = from == undated;
        if let Some(rest) = undated.strip_prefix("Additions/SystemEN/") {
            add(files, from, &format!("SystemEN/{rest}"), None, &|path| {
                !is_dated_variant(path) && !(nested && in_dated_folder(path))
            });
        } else if let Some(rest) = undated.strip_prefix("Additions/data/luafiles514/") {
            let rest = rest.to_owned();
            add(files, from, &format!("data/luafiles514/{rest}"), None, &|path| {
                !is_dated_variant(path)
                    && !(nested && in_dated_folder(path))
                    && !ADDITIONS_SKIPPED.contains(&format!("{rest}{path}").to_lowercase().as_str())
            });
        }
    };
    additions(&mut files, "Additions/SystemEN/", "Additions/SystemEN/");
    additions(&mut files, "Additions/data/luafiles514/", "Additions/data/luafiles514/");
    for (_, from, undated) in &dated {
        additions(&mut files, from, undated);
    }
    add(&mut files, "Addons/Custom Lua Support/", "", None, &|_| true);
    files
}

/// Files of `Additions/data/luafiles514/` (lowercase) left out. The rest are copied (dated variants aside): the
/// translation's own tables name ids, items and tables only they define (petinfo.lub needs npcidentity.lub,
/// stateiconinfo.lub efstids.lub, worldviewdata_list.lub worldviewdata_table.lub, EnchantList.lub ItemDBNameTbl.lub),
/// and with the client's older copies those fail to load. Two are broken in the project itself: jobinheritlist.lub
/// uses JOBID.JT_DRUID without defining it, and stateiconimginfo.lub has a stray `y` after an entry (a syntax error).
const ADDITIONS_SKIPPED: &[&str] = &["lua files/skillinfoz/jobinheritlist.lub", "lua files/stateicon/stateiconimginfo.lub"];

/// Version of the overlay rules above: bump it when they change what a commit installs, so `update` re-applies.
pub const RULES: u32 = 10;

/// `PrivateAirplane 20260520.lub`: a variant AdditionsGenerator.bat copies over the undated file for other client
/// dates (2026-05-20 on, 2017-06-14 and before, 2026-07-15 on); the undated files are the ones for this client.
fn is_dated_variant(path: &str) -> bool {
    let name = path.rsplit('/').next().unwrap_or(path);
    let stem = name.rsplit_once('.').map_or(name, |(stem, _)| stem);
    stem.rsplit_once(' ').is_some_and(|(_, date)| date.len() == 8 && date.bytes().all(|b| b.is_ascii_digit()))
}

// ---- names -------------------------------------------------------------------------------------------------------

#[cfg(windows)]
const CP_UTF8: u32 = 65001;
const CP_KOREAN: u32 = 949;

/// The process's ANSI code page: the one `CreateFileA` converts names with.
#[cfg(windows)]
pub fn ansi_code_page() -> u32 {
    // SAFETY: no arguments.
    unsafe { windows_sys::Win32::Globalization::GetACP() }
}

#[cfg(not(windows))]
pub fn ansi_code_page() -> u32 {
    65001
}

/// The bytes a name of the repository stands for: each character of a CP949-read-as-Windows-1252 name back to its
/// byte, when the name is that (non-ASCII, every character a Windows-1252 byte, the bytes valid CP949). Other names
/// are what they say.
pub fn original_bytes(name: &str) -> Option<Vec<u8>> {
    if name.is_ascii() {
        return None;
    }
    let bytes = name.chars().map(windows_1252_byte).collect::<Option<Vec<u8>>>()?;
    decode(&bytes, CP_KOREAN, true).map(|_| bytes)
}

/// The byte Windows-1252 decodes to `c` (its 0x80-0x9F range has typographic characters; the other bytes are
/// Latin-1).
fn windows_1252_byte(c: char) -> Option<u8> {
    const HIGH: [u16; 32] = [
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D,
        0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,
        0x017E, 0x0178,
    ];
    let code = c as u32;
    if code < 0x80 || (0xA0..=0xFF).contains(&code) {
        return Some(code as u8);
    }
    HIGH.iter().position(|&high| u32::from(high) == code).map(|index| 0x80 + index as u8)
}

/// The on-disk name of a repository path under `code_page`: each component with a CP949 name becomes what the ANSI
/// file API turns its bytes into.
pub fn disk_name(path: &str, code_page: u32) -> String {
    path.split('/')
        .map(|part| original_bytes(part).and_then(|bytes| decode(&bytes, code_page, false)).unwrap_or_else(|| part.to_owned()))
        .collect::<Vec<_>>()
        .join("/")
}

/// `bytes` in `code_page` as Unicode, as MultiByteToWideChar converts them (`strict`: None on an invalid sequence).
#[cfg(windows)]
fn decode(bytes: &[u8], code_page: u32, strict: bool) -> Option<String> {
    use windows_sys::Win32::Globalization::{MB_ERR_INVALID_CHARS, MultiByteToWideChar};
    let flags = if strict && code_page != CP_UTF8 { MB_ERR_INVALID_CHARS } else { 0 };
    let length = i32::try_from(bytes.len()).ok()?;
    // SAFETY: the input is valid for `length` bytes; a null output asks for the size.
    let needed = unsafe { MultiByteToWideChar(code_page, flags, bytes.as_ptr(), length, std::ptr::null_mut(), 0) };
    if needed <= 0 {
        return None;
    }
    let mut wide = vec![0u16; needed as usize];
    // SAFETY: the output holds `needed` units.
    let written = unsafe { MultiByteToWideChar(code_page, flags, bytes.as_ptr(), length, wide.as_mut_ptr(), needed) };
    (written > 0).then(|| String::from_utf16_lossy(&wide[..written as usize]))
}

/// Without Windows' code page tables only UTF-8 is known, and a name can't be checked as CP949: names stay as the
/// repository spells them.
#[cfg(not(windows))]
fn decode(bytes: &[u8], code_page: u32, strict: bool) -> Option<String> {
    (code_page == 65001 && !strict).then(|| String::from_utf8_lossy(bytes).into_owned())
}

// ---- update plan -------------------------------------------------------------------------------------------------

/// What happens to one file of the new overlay.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FileAction {
    /// Written before with the same contents and still there.
    Keep,
    Write,
    /// A file of the user's: copied to the backup folder first.
    BackupAndWrite,
}

/// The action for `path` (on disk with `disk_size`, None when absent) whose new contents are `record`.
pub fn decide(previous: Option<&Installed>, path: &str, record: &FileRecord, disk_size: Option<u64>) -> FileAction {
    let ours = previous.and_then(|installed| find(&installed.files, path));
    match ours {
        Some(old) if old == record && disk_size == Some(record.size) => FileAction::Keep,
        Some(_) => FileAction::Write,
        None if disk_size.is_some() && !previous.is_some_and(|installed| installed.backups.iter().any(|b| same_path(b, path))) => {
            FileAction::BackupAndWrite
        }
        None => FileAction::Write,
    }
}

/// The files written before that the new overlay (`new`, client-relative paths) no longer has.
pub fn removed<'a>(previous: &'a Installed, new: &BTreeSet<String>) -> Vec<&'a String> {
    let new: BTreeSet<String> = new.iter().map(|path| path.to_lowercase()).collect();
    previous.files.keys().filter(|path| !new.contains(&path.to_lowercase())).collect()
}

fn same_path(a: &str, b: &str) -> bool {
    a.to_lowercase() == b.to_lowercase()
}

fn find<'a>(files: &'a BTreeMap<String, FileRecord>, path: &str) -> Option<&'a FileRecord> {
    files.get(path).or_else(|| files.iter().find(|(key, _)| same_path(key, path)).map(|(_, record)| record))
}

/// The CustomPaths values to set, by key: those whose file exists in `client`.
pub fn custom_paths_values(client: &Path) -> Vec<(&'static str, &'static str)> {
    CUSTOM_PATHS
        .iter()
        .filter(|(_, value)| {
            let file = if value.rsplit('\\').next().is_some_and(|name| name.contains('.')) { value.to_string() } else { format!("{value}.lub") };
            client_path(client, &file.replace('\\', "/")).is_file()
        })
        .copied()
        .collect()
}

fn client_path(client: &Path, relative: &str) -> PathBuf {
    let mut path = client.to_owned();
    path.extend(relative.split('/'));
    path
}

// ---- network -----------------------------------------------------------------------------------------------------

fn agent() -> ureq::Agent {
    let config = ureq::Agent::config_builder()
        .user_agent("ro-plugins")
        .timeout_connect(Some(Duration::from_secs(20)))
        .timeout_recv_response(Some(Duration::from_secs(60)))
        .build();
    ureq::Agent::new_with_config(config)
}

/// GET `url` from GitHub's API as text.
fn api_get(url: &str, accept: &str, what: &str) -> Result<String, String> {
    let mut response =
        agent().get(url).header("Accept", accept).call().map_err(|error| format!("asking GitHub for {what}: {error}"))?;
    response.body_mut().read_to_string().map_err(|error| format!("reading GitHub's answer: {error}"))
}

/// The full sha of `reference` (`HEAD` for the default branch, a branch, or a sha prefix): one GitHub API call.
pub fn resolve(repository: &Repository, reference: &str) -> Result<String, String> {
    let what = format!("{} commit {reference}", repository.slug());
    let text = api_get(&format!("{}/commits/{reference}", repository.api()?), "application/vnd.github.sha", &what)?;
    let sha = text.trim();
    if sha.len() == 40 && sha.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        Ok(sha.to_owned())
    } else {
        Err(format!("GitHub has no commit {reference} in {}", repository.slug()))
    }
}

/// The commit `version` stands for in `repository`; `latest` is its default branch's newest. `recommended` is
/// llchrisll's tested commit, so only that repository has it. A folder's "commit" is a fingerprint of its files
/// (paths, sizes, modification times), so an update notices when it changed.
pub fn commit_for(repository: &Repository, version: &Version) -> Result<String, String> {
    match (repository, version) {
        (Repository::Folder(path), _) => folder_fingerprint(path),
        (_, Version::Latest) => resolve(repository, "HEAD"),
        (_, Version::Pinned(sha)) if sha == RECOMMENDED && !repository.is_default() => {
            Err(format!("'recommended' is a commit of {}; for {} choose latest or a commit", Repository::default().slug(), repository.slug()))
        }
        (_, Version::Pinned(sha)) if sha.len() == 40 => Ok(sha.clone()),
        (_, Version::Pinned(prefix)) => resolve(repository, prefix),
    }
}

/// SHA-256 (hex, 40 characters like a commit) of every file's path, size and modification time under `root`.
fn folder_fingerprint(root: &Path) -> Result<String, String> {
    let mut files = folder_files(root)?;
    files.sort();
    let mut hash = Sha256::new();
    for path in &files {
        let meta = fs::metadata(root.join(path)).map_err(|error| format!("{}: {error}", root.join(path).display()))?;
        let modified = meta.modified().ok().and_then(|time| time.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |time| time.as_nanos());
        hash.update(format!("{path}\0{}\0{modified}\n", meta.len()).as_bytes());
    }
    Ok(hex(&hash.finalize())[..40].to_owned())
}

/// The files under `root`, as `/`-separated relative paths, skipping `.git`.
fn folder_files(root: &Path) -> Result<Vec<String>, String> {
    if !root.is_dir() {
        return Err(format!("{} is not a folder", root.display()));
    }
    let mut files = Vec::new();
    let mut pending = vec![root.to_owned()];
    while let Some(dir) = pending.pop() {
        for entry in fs::read_dir(&dir).map_err(|error| format!("{}: {error}", dir.display()))? {
            let entry = entry.map_err(|error| format!("{}: {error}", dir.display()))?;
            let path = entry.path();
            let kind = entry.file_type().map_err(|error| format!("{}: {error}", path.display()))?;
            if kind.is_dir() && entry.file_name() != ".git" {
                pending.push(path);
            } else if kind.is_file() {
                let relative = path.strip_prefix(root).map_err(|error| error.to_string())?;
                let parts: Vec<String> = relative.components().map(|part| part.as_os_str().to_string_lossy().into_owned()).collect();
                files.push(parts.join("/"));
            }
        }
    }
    Ok(files)
}

/// The newest `count` commits of `repository`'s default branch (at most 100): one GitHub API call.
pub fn recent_commits(repository: &Repository, count: u32) -> Result<Vec<Commit>, String> {
    let url = format!("{}/commits?per_page={}", repository.api()?, count.min(100));
    let text = api_get(&url, "application/vnd.github+json", &format!("the versions of {}", repository.slug()))?;
    let commits = parse_commits(&text);
    if commits.is_empty() { Err(format!("GitHub returned no commits for {}", repository.slug())) } else { Ok(commits) }
}

/// The commits of GitHub's `/commits` answer. Each entry starts with its `"sha"`; the first `"date"` after it is the
/// author's and the first `"message"` the commit's (both nested in `"commit"`, before any parent or file).
fn parse_commits(json: &str) -> Vec<Commit> {
    let string_after = |text: &str, key: &str| -> Option<String> {
        let start = text.find(&format!("\"{key}\":"))? + key.len() + 3;
        let rest = text[start..].trim_start().strip_prefix('"')?;
        let mut value = String::new();
        let mut chars = rest.chars();
        while let Some(c) = chars.next() {
            match c {
                '"' => return Some(value),
                '\\' => match chars.next()? {
                    'n' => value.push('\n'),
                    't' => value.push('\t'),
                    'u' => {
                        let code: String = chars.by_ref().take(4).collect();
                        value.push(u32::from_str_radix(&code, 16).ok().and_then(char::from_u32).unwrap_or('?'));
                    }
                    other => value.push(other),
                },
                c => value.push(c),
            }
        }
        None
    };
    json.split("{\"sha\":")
        .skip(1)
        .filter_map(|entry| {
            let entry = format!("\"sha\":{entry}");
            let sha = string_after(&entry, "sha")?;
            let date = string_after(&entry, "date")?;
            let message = string_after(&entry, "message")?;
            (sha.len() == 40).then(|| Commit {
                sha,
                date: date.chars().take(10).collect(),
                title: message.lines().next().unwrap_or_default().to_owned(),
            })
        })
        .collect()
}

/// Streams the zip of `commit` of `repository` to `to`; returns its size.
fn download(repository: &Repository, commit: &str, to: &Path, progress: &mut dyn FnMut(Progress)) -> Result<u64, String> {
    let url = format!("https://codeload.github.com/{}/zip/{commit}", repository.slug());
    let response = agent().get(url).call().map_err(|error| format!("downloading {}: {error}", repository.slug()))?;
    let total = response.body().content_length();
    let mut reader = response.into_body().into_reader();
    let mut file = fs::File::create(to).map_err(|error| format!("creating {}: {error}", to.display()))?;
    let mut buffer = vec![0u8; 1 << 16];
    let mut state = Progress { total, ..Progress::default() };
    let mut reported = 0;
    loop {
        let read = reader.read(&mut buffer).map_err(|error| format!("downloading the translation: {error}"))?;
        if read == 0 {
            break;
        }
        file.write_all(&buffer[..read]).map_err(|error| format!("writing {}: {error}", to.display()))?;
        state.downloaded += read as u64;
        if state.downloaded - reported >= 1 << 20 {
            reported = state.downloaded;
            progress(state);
        }
    }
    file.sync_all().map_err(|error| format!("writing {}: {error}", to.display()))?;
    progress(state);
    Ok(state.downloaded)
}

// ---- operations --------------------------------------------------------------------------------------------------

/// Install (or update an installed translation) or update only.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    Install,
    Update,
}

/// Downloads the commit of `version` from `repository` (each `None`: what the installed translation follows; for a new
/// install the default repository's recommended commit) when it differs from the installed one, applies it, then
/// turns on and configures the plugins. `out` gets the report: what was downloaded and written, and every setting
/// changed.
#[allow(clippy::too_many_arguments)]
pub fn sync(
    client: &Client,
    mode: Mode,
    repository: Option<Repository>,
    version: Option<Version>,
    processes: &Processes,
    progress: &mut dyn FnMut(Progress),
    out: &mut Vec<String>,
) -> Outcome {
    client.refuse_while_running(processes, "change the translation")?;
    let previous = Installed::read(&client.plugins).map_err(Refused::new)?;
    if mode == Mode::Update && previous.is_none() {
        return Err(Refused::new("refused: the translation is not installed; use translation install"));
    }
    let repository = repository.or_else(|| previous.as_ref().map(|installed| installed.repository.clone())).unwrap_or_default();
    // Another repository has no "recommended": its newest commit unless one was asked for.
    let same_repository = previous.as_ref().is_some_and(|installed| installed.repository == repository);
    let version = version
        .or_else(|| previous.as_ref().filter(|_| same_repository).map(|installed| installed.version.clone()))
        .unwrap_or_else(|| if repository.is_default() { Version::Pinned(RECOMMENDED.to_owned()) } else { Version::Latest });
    let commit = commit_for(&repository, &version).map_err(Refused::new)?;
    match &previous {
        Some(installed)
            if same_repository && installed.commit == commit && installed.rules == RULES && installed.version == version =>
        {
            out.push(format!("translation already up to date: {} {} ({})", repository.slug(), installed.short_commit(), installed.compatibility));
        }
        _ if repository.is_folder() => {
            let Repository::Folder(folder) = &repository else { unreachable!() };
            out.push(format!("reading {}", folder.display()));
            apply_zip(client, folder, &repository, &commit, &version, previous.as_ref(), processes, progress, out)?;
        }
        _ => {
            fs::create_dir_all(&client.plugins).map_err(|error| io_refused("creating", &client.plugins, error))?;
            let zip = client.plugins.join(format!("translation-{}.zip.part", &commit[..7]));
            let downloaded = download(&repository, &commit, &zip, progress);
            let applied = downloaded.map_err(Refused::new).and_then(|bytes| {
                out.push(format!("downloaded {} ({bytes} bytes) from {}", mb(bytes), repository.url()));
                apply_zip(client, &zip, &repository, &commit, &version, previous.as_ref(), processes, progress, out)
            });
            let _ = fs::remove_file(&zip);
            applied?;
        }
    }
    configure(client, processes, out)?;
    Ok(EXIT_OK)
}

fn mb(bytes: u64) -> String {
    format!("{:.1} MB", bytes as f64 / (1024.0 * 1024.0))
}

/// The repository's paths in `zip` without the `ROenglishRE-<sha>/` folder, with their entry index.
fn entries(archive: &mut zip::ZipArchive<fs::File>) -> Result<Vec<(String, usize)>, String> {
    let mut paths = Vec::with_capacity(archive.len());
    for index in 0..archive.len() {
        let name = archive.name_for_index(index).ok_or("a zip entry without a name")?;
        let Some((_, rest)) = name.split_once('/') else { continue };
        if rest.split('/').any(|part| part == ".." || part.contains(['\\', ':'])) {
            return Err(format!("unsafe path in the zip: {name}"));
        }
        if !rest.is_empty() {
            paths.push((rest.to_owned(), index));
        }
    }
    Ok(paths)
}

/// The repository's files: a downloaded zip (paths without its top folder, with their entry index) or a local folder.
enum Files {
    Zip(zip::ZipArchive<fs::File>, HashMap<String, usize>),
    Folder(PathBuf, Vec<String>),
}

impl Files {
    fn open(source: &Path) -> Result<Files, Refused> {
        if source.is_dir() {
            let files = folder_files(source).map_err(Refused::new)?;
            return Ok(Files::Folder(source.to_owned(), files));
        }
        let file = fs::File::open(source).map_err(|error| io_refused("opening", source, error))?;
        let mut archive = zip::ZipArchive::new(file).map_err(|error| Refused::new(format!("{}: {error}", source.display())))?;
        let paths = entries(&mut archive).map_err(Refused::new)?;
        Ok(Files::Zip(archive, paths.into_iter().collect()))
    }

    fn paths(&self) -> Vec<String> {
        match self {
            Files::Zip(_, paths) => paths.keys().cloned().collect(),
            Files::Folder(_, paths) => paths.clone(),
        }
    }

    fn read(&mut self, path: &str) -> Result<Vec<u8>, Refused> {
        let failed = |error: &dyn std::fmt::Display| Refused::new(format!("{path}: {error}"));
        match self {
            Files::Zip(archive, paths) => {
                let index = *paths.get(path).ok_or_else(|| failed(&"missing"))?;
                let mut entry = archive.by_index(index).map_err(|error| failed(&error))?;
                let mut bytes = Vec::with_capacity(entry.size() as usize);
                entry.read_to_end(&mut bytes).map_err(|error| failed(&error))?;
                Ok(bytes)
            }
            Files::Folder(root, _) => fs::read(root.join(path)).map_err(|error| failed(&error)),
        }
    }
}

/// Applies the repository at `source` (its downloaded zip, or a local folder): stages every new or changed file next
/// to its target, backs up the user's files it replaces, renames everything into place, deletes what the old overlay
/// had and the new one doesn't, and writes translation.state.
#[allow(clippy::too_many_arguments)]
pub fn apply_zip(
    client: &Client,
    source: &Path,
    repository: &Repository,
    commit: &str,
    version: &Version,
    previous: Option<&Installed>,
    processes: &Processes,
    progress: &mut dyn FnMut(Progress),
    out: &mut Vec<String>,
) -> Result<(), Refused> {
    let mut files = Files::open(source)?;
    let paths = files.paths();
    if !paths.iter().any(|path| path.starts_with("Translation/Renewal/")) {
        return Err(Refused::new(format!(
            "refused: {} has no Translation/Renewal/ folder: it is not laid out like {} (nothing was changed)",
            repository.slug(),
            Repository::default().slug()
        )));
    }
    let names = paths.iter().map(String::as_str);
    let dates = compatibility_dates(names.clone());
    let compatibility = compatibility_for(&dates, EXE_DATE)
        .ok_or_else(|| Refused::new(format!("{} has no compatibility folder for a {EXE_DATE} client", repository.slug())))?;
    let sources = overlay(names, &compatibility);
    let message_source = repository.is_folder() && paths.iter().any(|path| path == MESSAGE_SOURCE);
    if message_source && !sources.contains_key(MESSAGE_TABLE) {
        out.push(format!("warning: {MESSAGE_SOURCE} not used: the overlay has no {MESSAGE_TABLE} to replace"));
    }

    // Names as the client opens them on this machine; two repository names may become one.
    let code_page = ansi_code_page();
    let mut planned: BTreeMap<String, (String, &Source)> = BTreeMap::new();
    let mut korean = 0;
    for source in sources.values() {
        let disk = disk_name(&source.target, code_page);
        if disk != source.target {
            korean += 1;
        }
        if let Some((_, other)) = planned.insert(disk.to_lowercase(), (disk.clone(), source)) {
            out.push(format!("warning: {} and {} have the same name {disk} under code page {code_page}; the client gets the second", other.target, source.target));
        }
    }
    if korean > 0 {
        let example = sources.values().find(|source| source.target.starts_with("data/texture/") && disk_name(&source.target, code_page) != source.target);
        let shown = example.map(|source| format!(": e.g. {} -> {}", source.target, disk_name(&source.target, code_page))).unwrap_or_default();
        out.push(format!("{korean} files have Korean names, written as the client opens them under code page {code_page}{shown}"));
    }

    let mut state = Progress { to_extract: planned.len(), ..Progress::default() };
    let mut staging = Staging::default();
    let mut records: BTreeMap<String, FileRecord> = BTreeMap::new();
    let mut to_back_up: Vec<String> = Vec::new();
    let (mut new, mut changed, mut kept) = (0, 0, 0);
    // A folder's edited message source wins over the shipped, encoded csv (ROenglishRE's Tools/msgstringtable/encode.py,
    // done here so neither Python nor the folder's code runs).
    let built_messages = if message_source && sources.contains_key(MESSAGE_TABLE) {
        let text = files.read(MESSAGE_SOURCE)?;
        let csv = encode_message_table(&String::from_utf8_lossy(&text)).map_err(|why| Refused::new(format!("{MESSAGE_SOURCE}: {why}")))?;
        out.push(format!("{MESSAGE_TABLE} built from {MESSAGE_SOURCE}"));
        Some(csv.into_bytes())
    } else {
        None
    };
    for (disk, source) in planned.values() {
        let bytes = match &built_messages {
            Some(csv) if source.target.eq_ignore_ascii_case(MESSAGE_TABLE) => csv.clone(),
            _ => files.read(&source.repo)?,
        };
        let record = FileRecord { size: bytes.len() as u64, sha256: hex(&Sha256::digest(&bytes)) };
        let target = client_path(&client.dir, disk);
        let disk_size = fs::metadata(&target).ok().filter(|meta| meta.is_file()).map(|meta| meta.len());
        match decide(previous, disk, &record, disk_size) {
            FileAction::Keep => kept += 1,
            action => {
                if action == FileAction::BackupAndWrite {
                    to_back_up.push(disk.clone());
                }
                if previous.and_then(|installed| find(&installed.files, disk)).is_some() { changed += 1 } else { new += 1 }
                if let Some(parent) = target.parent() {
                    fs::create_dir_all(parent).map_err(|error| io_refused("creating", parent, error))?;
                }
                staging.write(&target, &bytes)?;
            }
        }
        records.insert(disk.clone(), record);
        state.extracted += 1;
        if state.extracted % 50 == 0 || state.extracted == state.to_extract {
            progress(state);
        }
    }
    let new_paths: BTreeSet<String> = records.keys().cloned().collect();
    let gone: Vec<String> = previous.map(|installed| removed(installed, &new_paths).into_iter().cloned().collect()).unwrap_or_default();

    // Everything is extracted; from here on only copies of the user's files and renames.
    client.refuse_while_running(processes, "change the translation")?;
    let backup_root = client.plugins.join(BACKUP_DIR);
    let mut backups: BTreeSet<String> = previous.map(|installed| installed.backups.clone()).unwrap_or_default();
    for path in &to_back_up {
        let backup = client_path(&backup_root, path);
        if let Some(parent) = backup.parent() {
            fs::create_dir_all(parent).map_err(|error| io_refused("creating", parent, error))?;
        }
        fs::copy(client_path(&client.dir, path), &backup).map_err(|error| io_refused("backing up", &backup, error))?;
        backups.insert(path.clone());
    }
    let wrote = !staging.is_empty();
    staging.commit_all()?;
    for path in &gone {
        let target = client_path(&client.dir, path);
        if let Err(error) = fs::remove_file(&target)
            && error.kind() != std::io::ErrorKind::NotFound
        {
            return Err(io_refused("removing", &target, error));
        }
        restore_backup(client, &mut backups, path)?;
        remove_empty_parents(&client.dir, &target);
    }
    let installed = Installed {
        repository: repository.clone(),
        commit: commit.to_owned(),
        version: version.clone(),
        rules: RULES,
        compatibility: compatibility.clone(),
        installed: utc_now(),
        files: records,
        backups,
    };
    let manifest = client.plugins.join(MANIFEST_FILE);
    write_atomically(&manifest, &installed.to_toml())?;

    out.push(format!(
        "translation {} (compatibility {compatibility}, client {EXE_DATE}): {} files written ({new} new, {changed} changed), {kept} unchanged, {} removed",
        installed.short_commit(),
        new + changed,
        gone.len()
    ));
    if !to_back_up.is_empty() {
        out.push(format!("backed up {} of your files to {} before replacing them: {}", to_back_up.len(), backup_root.display(), to_back_up.join(", ")));
    }
    if !wrote && gone.is_empty() {
        out.push("no file changed".to_owned());
    }
    Ok(())
}

/// Puts the user's original of `path` back from the backup folder, if there is one.
fn restore_backup(client: &Client, backups: &mut BTreeSet<String>, path: &str) -> Result<(), Refused> {
    let Some(recorded) = backups.iter().find(|backup| same_path(backup, path)).cloned() else { return Ok(()) };
    let backup_root = client.plugins.join(BACKUP_DIR);
    let backup = client_path(&backup_root, &recorded);
    let target = client_path(&client.dir, path);
    if backup.is_file() {
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent).map_err(|error| io_refused("creating", parent, error))?;
        }
        fs::rename(&backup, &target).map_err(|error| io_refused("restoring", &target, error))?;
        remove_empty_parents(&backup_root, &backup);
    }
    backups.remove(&recorded);
    Ok(())
}

/// Removes the now empty folders between `path` and `root` (exclusive).
fn remove_empty_parents(root: &Path, path: &Path) {
    let mut current = path.parent();
    while let Some(dir) = current {
        if dir == root || !dir.starts_with(root) || fs::remove_dir(dir).is_err() {
            break;
        }
        current = dir.parent();
    }
}

fn write_atomically(path: &Path, text: &str) -> Result<(), Refused> {
    let temporary = crate::setup::staged(path);
    fs::write(&temporary, text).map_err(|error| io_refused("writing", &temporary, error))?;
    fs::rename(&temporary, path).map_err(|error| io_refused("writing", path, error))
}

/// Deletes the translation's files, puts the user's backed-up files back and removes translation.state. Plugin
/// settings stay.
pub fn remove(client: &Client, processes: &Processes, out: &mut Vec<String>) -> Outcome {
    client.refuse_while_running(processes, "change the translation")?;
    let Some(installed) = Installed::read(&client.plugins).map_err(Refused::new)? else {
        return Err(Refused::new("refused: the translation is not installed"));
    };
    let mut backups = installed.backups.clone();
    for path in installed.files.keys() {
        let target = client_path(&client.dir, path);
        if let Err(error) = fs::remove_file(&target)
            && error.kind() != std::io::ErrorKind::NotFound
        {
            return Err(io_refused("removing", &target, error));
        }
        restore_backup(client, &mut backups, path)?;
        remove_empty_parents(&client.dir, &target);
    }
    let manifest = client.plugins.join(MANIFEST_FILE);
    fs::remove_file(&manifest).map_err(|error| io_refused("removing", &manifest, error))?;
    let _ = fs::remove_dir(client.plugins.join(BACKUP_DIR));
    out.push(format!(
        "removed the translation {}: {} files deleted, {} of your files restored",
        installed.short_commit(),
        installed.files.len(),
        installed.backups.len() - backups.len()
    ));
    out.push(format!("plugin settings stay as they are: {} on, CustomPaths paths set", PLUGINS.join(", ")));
    Ok(EXIT_OK)
}

/// Turns on [`PLUGINS`] (with their dependencies) and sets the CustomPaths values whose files exist; reports each
/// change. A plugin missing from the client is reported and skipped.
fn configure(client: &Client, processes: &Processes, out: &mut Vec<String>) -> Result<(), Refused> {
    let (found, _) = client.manifests();
    let mut changed = false;
    for name in PLUGINS {
        if !found.contains_key(*name) {
            out.push(format!("warning: {name} is not installed in this client; install it for the translation to work fully"));
            continue;
        }
        let disabled = manifest::read_disabled(&client.plugins);
        if resolve::requirements(&found, name).iter().any(|needed| is_disabled(&disabled, needed)) {
            client.enable(name, processes, out)?;
            changed = true;
        }
    }
    if let Some(paths) = found.get("CustomPaths") {
        for (key, value) in custom_paths_values(&client.dir) {
            let Some(setting) = paths.setting(key) else {
                out.push(format!("warning: CustomPaths has no setting {key}; update the plugins"));
                continue;
            };
            if setting.current() == &Value::Str(value.to_owned()) {
                continue;
            }
            client.set_value("CustomPaths", key, Some(&Item::Value(value.into())), processes, out)?;
            changed = true;
        }
    }
    if !changed {
        out.push("plugin settings already set".to_owned());
    }
    Ok(())
}

/// The message table the client reads (`ImportMessageTable`), and the plain source ROenglishRE builds it from.
const MESSAGE_TABLE: &str = "data/msgstringtable.csv";
const MESSAGE_SOURCE: &str = "Tools/msgstringtable/msgstringtable.txt";

/// What `encode.py` writes for `text`: per CSV row (Python's `csv` dialect: `,`, `"` quoting with `""`), the first two
/// fields as Base64 of their UTF-8, `id,message\n`. Blank lines are skipped; a row with one field is an error.
fn encode_message_table(text: &str) -> Result<String, String> {
    let mut out = String::with_capacity(text.len() * 4 / 3 + 64);
    let mut chars = text.chars().peekable();
    let mut line = 1;
    while chars.peek().is_some() {
        let start = line;
        let mut fields = vec![String::new()];
        let (mut quoted, mut was_quoted) = (false, false);
        while let Some(c) = chars.next() {
            let field = fields.last_mut().unwrap();
            match c {
                '"' if quoted => {
                    if chars.peek() == Some(&'"') {
                        chars.next();
                        field.push('"');
                    } else {
                        quoted = false;
                    }
                }
                '"' if field.is_empty() && !was_quoted => (quoted, was_quoted) = (true, true),
                '\n' if quoted => {
                    line += 1;
                    field.push('\n');
                }
                ',' if !quoted => {
                    fields.push(String::new());
                    was_quoted = false;
                }
                '\r' if !quoted && chars.peek() == Some(&'\n') => {}
                '\r' | '\n' if !quoted => {
                    line += 1;
                    break;
                }
                _ => field.push(c),
            }
        }
        if fields.len() == 1 && fields[0].is_empty() && !was_quoted {
            continue;
        }
        let [id, message, ..] = fields.as_slice() else { return Err(format!("line {start}: no message after the name")) };
        out.push_str(&base64(id.as_bytes()));
        out.push(',');
        out.push_str(&base64(message.as_bytes()));
        out.push('\n');
    }
    Ok(out)
}

fn base64(bytes: &[u8]) -> String {
    const ALPHABET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let n = (chunk[0] as u32) << 16 | (*chunk.get(1).unwrap_or(&0) as u32) << 8 | *chunk.get(2).unwrap_or(&0) as u32;
        for index in 0..4 {
            out.push(if index <= chunk.len() { ALPHABET[(n >> (18 - 6 * index) & 63) as usize] as char } else { '=' });
        }
    }
    out
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

/// Now in UTC, RFC 3339 (seconds).
fn utc_now() -> String {
    let seconds = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |since| since.as_secs());
    let (days, rest) = (seconds / 86_400, seconds % 86_400);
    // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
    let z = days as i64 + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = yoe + era * 400 + i64::from(month <= 2);
    format!("{year:04}-{month:02}-{day:02}T{:02}:{:02}:{:02}Z", rest / 3600, rest % 3600 / 60, rest % 60)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::TempDir;

    const UI: &str = "data/texture/À¯ÀúÀÎÅÍÆäÀÌ½º";

    fn repo_paths() -> Vec<String> {
        [
            "Translation/Renewal/DATA.ini",
            "Translation/Renewal/cps.dll",
            "Translation/Renewal/tipoftheday.txt",
            "Translation/Renewal/data/",
            "Translation/Renewal/data/clientinfo.xml",
            "Translation/Renewal/data/sclientinfo.xml",
            "Translation/Renewal/data/msgstringtable.txt",
            "Translation/Renewal/data/luafiles514/lua files/hateffectinfo/hateffectinfo.lub",
            "Translation/Renewal/data/luafiles514/lua files/selectpackage/selectpackageitem.lub",
            "Translation/Renewal/SystemEN/Towninfo.lub",
            "Translation/Pre-Renewal/data/msgstringtable.txt",
            "Translation/Compatibility/2012-04-10/Pre-Renewal/data/x.txt",
            "Translation/Compatibility/2019-06-05/SystemEN/mapInfo.lub",
            "Translation/Compatibility/2022-06-02/Pre-Renewal/data/msgstringtable.txt",
            "Translation/Compatibility/2022-06-02/Renewal/data/msgstringtable.txt",
            "Translation/Compatibility/2023-08-02/data/luafiles514/lua files/hateffectinfo/hateffectinfo.lub",
            "Translation/Compatibility/2025-12-17/Renewal/data/luafiles514/lua files/datainfo/pcjobname.lub",
            "Translation/Compatibility/2026-04-01/data/msgstringtable.txt",
            "Additions/SystemEN/PrivateAirplane.lub",
            "Additions/SystemEN/PrivateAirplane 20260520.lub",
            "Additions/SystemEN/Rune/info.lub",
            "Additions/SystemEN/Rune/desc.lub",
            "Additions/SystemEN/Rune 20250802/desc.lub",
            "Additions/SystemEN/Rune 20260520/desc.lub",
            "Additions/data/texture/x.bmp",
            "Additions/data/luafiles514/lua files/datainfo/NPCIdentity.lub",
            "Additions/data/luafiles514/lua files 20250802/datainfo/petinfo.lub",
            "Addons/Custom Lua Support/data/luafiles514/lua files/cls/accname.lub",
            "Addons/Official Fonts/System/Font/a.eot",
        ]
        .iter()
        .map(|path| path.to_string())
        .chain([format!("Translation/Renewal/{UI}/basic_interface/¹öÇÁa.bmp")])
        .collect()
    }

    #[test]
    fn compatibility_dates_and_choice() {
        let paths = repo_paths();
        let dates = compatibility_dates(paths.iter().map(String::as_str));
        assert_eq!(dates, ["2019-06-05", "2022-06-02", "2023-08-02", "2025-12-17", "2026-04-01"]);
        assert_eq!(compatibility_for(&dates, EXE_DATE).as_deref(), Some("2025-12-17"));
        assert_eq!(compatibility_for(&dates, "2010-01-01"), None);
    }

    #[test]
    fn overlay_layers_exclusions_and_deletions() {
        let paths = repo_paths();
        let files = overlay(paths.iter().map(String::as_str), "2025-12-17");
        let targets: BTreeMap<&str, &str> = files.values().map(|s| (s.target.as_str(), s.repo.as_str())).collect();
        let expected_repo = [
            ("tipoftheday.txt", "Translation/Renewal/tipoftheday.txt"),
            // The Renewal subfolder of a date that has one, never its Pre-Renewal files; later dates win.
            ("data/msgstringtable.txt", "Translation/Compatibility/2022-06-02/Renewal/data/msgstringtable.txt"),
            ("SystemEN/Towninfo.lub", "Translation/Renewal/SystemEN/Towninfo.lub"),
            ("SystemEN/mapInfo.lub", "Translation/Compatibility/2019-06-05/SystemEN/mapInfo.lub"),
            ("data/luafiles514/lua files/datainfo/pcjobname.lub", "Translation/Compatibility/2025-12-17/Renewal/data/luafiles514/lua files/datainfo/pcjobname.lub"),
            ("SystemEN/PrivateAirplane.lub", "Additions/SystemEN/PrivateAirplane.lub"),
            ("SystemEN/Rune/info.lub", "Additions/SystemEN/Rune/info.lub"),
            // A dated Additions folder not after the client replaces its undated one; a later one is ignored.
            ("SystemEN/Rune/desc.lub", "Additions/SystemEN/Rune 20250802/desc.lub"),
            ("data/luafiles514/lua files/cls/accname.lub", "Addons/Custom Lua Support/data/luafiles514/lua files/cls/accname.lub"),
            ("data/luafiles514/lua files/datainfo/NPCIdentity.lub", "Additions/data/luafiles514/lua files/datainfo/NPCIdentity.lub"),
            // Also for a dated folder deeper down.
            ("data/luafiles514/lua files/datainfo/petinfo.lub", "Additions/data/luafiles514/lua files 20250802/datainfo/petinfo.lub"),
        ];
        for (target, repo) in expected_repo {
            assert_eq!(targets.get(target), Some(&repo), "{target}: {targets:#?}");
        }
        let korean = format!("{UI}/basic_interface/¹öÇÁa.bmp");
        assert!(targets.contains_key(korean.as_str()));
        assert_eq!(targets.len(), expected_repo.len() + 1, "{targets:#?}");
        // Excluded, deleted for 2023-09-20+ / 2025-06-18+, other folders and later dates: absent.
        for absent in ["DATA.ini", "cps.dll", "data/clientinfo.xml", "data/sclientinfo.xml", "SystemEN/PrivateAirplane 20260520.lub"] {
            assert!(!targets.contains_key(absent), "{absent}");
        }

        let older = overlay(paths.iter().map(String::as_str), "2023-08-02");
        let older: BTreeSet<&str> = older.values().map(|s| s.target.as_str()).collect();
        assert!(older.contains("data/luafiles514/lua files/hateffectinfo/hateffectinfo.lub"));
        assert!(older.contains("data/luafiles514/lua files/selectpackage/selectpackageitem.lub"));
        assert!(!older.contains("data/luafiles514/lua files/datainfo/pcjobname.lub"));
    }

    #[test]
    fn korean_names_recovered_per_code_page() {
        assert_eq!(original_bytes("À¯ÀúÀÎÅÍÆäÀÌ½º").unwrap(), [0xC0, 0xAF, 0xC0, 0xFA, 0xC0, 0xCE, 0xC5, 0xCD, 0xC6, 0xE4, 0xC0, 0xCC, 0xBD, 0xBA]);
        assert_eq!(original_bytes("plain.txt"), None);
        // Not a Windows-1252 character: a real Unicode name, kept.
        assert_eq!(original_bytes("유저.bmp"), None);
        assert_eq!(disk_name("data/msgstringtable.txt", 65001), "data/msgstringtable.txt");
        #[cfg(windows)]
        {
            assert_eq!(disk_name(&format!("{UI}/¹«°Ô50ÀÌ»ó.tga"), 949), "data/texture/유저인터페이스/무게50이상.tga");
            assert_eq!(disk_name(UI, 1252), UI);
            let utf8 = disk_name(UI, 65001);
            assert!(utf8.starts_with("data/texture/\u{FFFD}") && !utf8.contains('À'), "{utf8}");
            // Under UTF-8 two Korean names can become one.
            assert_eq!(disk_name("¹öÇÁa.bmp", 65001), disk_name("ÇÑÁ¤a.bmp", 65001));
            assert_ne!(disk_name("¹öÇÁa.bmp", 949), disk_name("ÇÑÁ¤a.bmp", 949));
        }
    }

    fn record(size: u64, sha: &str) -> FileRecord {
        FileRecord { size, sha256: sha.to_owned() }
    }

    #[test]
    fn update_diff() {
        let previous = Installed {
            files: BTreeMap::from([
                ("data/a.txt".to_owned(), record(1, "aa")),
                ("data/b.txt".to_owned(), record(2, "bb")),
                ("data/Gone.txt".to_owned(), record(3, "cc")),
            ]),
            backups: BTreeSet::from(["tipoftheday.txt".to_owned()]),
            ..Installed::default()
        };
        let previous = Some(&previous);
        assert_eq!(decide(previous, "data/a.txt", &record(1, "aa"), Some(1)), FileAction::Keep);
        assert_eq!(decide(previous, "DATA/A.TXT", &record(1, "aa"), Some(1)), FileAction::Keep);
        assert_eq!(decide(previous, "data/a.txt", &record(1, "aa"), None), FileAction::Write, "deleted by the user");
        assert_eq!(decide(previous, "data/b.txt", &record(2, "b2"), Some(2)), FileAction::Write, "changed");
        assert_eq!(decide(previous, "data/new.txt", &record(1, "nn"), None), FileAction::Write, "new");
        assert_eq!(decide(previous, "data/user.txt", &record(1, "uu"), Some(9)), FileAction::BackupAndWrite, "the user's");
        assert_eq!(decide(previous, "tipOfTheDay.txt", &record(1, "tt"), Some(9)), FileAction::Write, "backed up once");
        assert_eq!(decide(None, "data/user.txt", &record(1, "uu"), Some(9)), FileAction::BackupAndWrite);
        let new = BTreeSet::from(["data/a.txt".to_owned(), "data/B.txt".to_owned()]);
        assert_eq!(removed(previous.unwrap(), &new), ["data/Gone.txt"]);
    }

    #[test]
    fn custom_paths_only_for_existing_files() {
        let dir = TempDir::new();
        for file in ["SystemEN/Towninfo.lub", "SystemEN/mapinfo_C.lub", "SystemEN/Rune/systemInfo.lub", "SystemEN/OngoingQuests.lub"] {
            dir.write(file, "--");
        }
        let values = custom_paths_values(dir.path());
        assert_eq!(
            values,
            [("TownInfo", r"SystemEN\Towninfo.lub"), ("RuneSystemInfo", r"SystemEN\Rune\systemInfo"), ("OngoingQuestInfoList", r"SystemEN\OngoingQuests")]
        );
        dir.write("SystemEN/mapInfo.lub", "--");
        assert!(custom_paths_values(dir.path()).contains(&("MapInfo", r"SystemEN\mapInfo.lub")));
        dir.write("SystemEN/itemInfo.lua", "--");
        assert_eq!(custom_paths_values(dir.path())[0], ("ItemInfo", r"SystemEN\itemInfo.lua"));
    }

    #[test]
    fn version_parse_and_setting() {
        assert_eq!(Version::parse("latest"), Ok(Version::Latest));
        assert_eq!(Version::parse("recommended"), Ok(Version::Pinned(RECOMMENDED.to_owned())));
        assert_eq!(Version::parse("957B0F2"), Ok(Version::Pinned("957b0f2".to_owned())));
        assert!(Version::parse("master").is_err());
        assert!(Version::parse("957b0").is_err());
        for text in ["latest", "recommended", "957b0f2c57ca36cf7780d8b36da7af75d476aa32"] {
            assert_eq!(Version::parse(text).unwrap().as_setting(), text);
        }
    }

    #[test]
    fn commit_list_from_github_json() {
        // The shape of GitHub's /commits answer: the author date comes before the committer's, a parent has a sha too.
        let json = r#"[{"sha":"957b0f2c57ca36cf7780d8b36da7af75d476aa32","node_id":"C_1","commit":{"author":{"name":"a","date":"2026-02-16T20:42:27Z"},"committer":{"date":"2026-02-17T01:00:00Z"},"message":"Follow up to ee3a1e8\n\n- \"quoted\" \u00e9"},"parents":[{"sha":"ee3a1e8"}]},{"sha":"0684eddba47f87f6c77a14c25416e86a35d30461","commit":{"author":{"date":"2026-11-07T15:04:41Z"},"message":"Minor Update"}}]"#;
        let commits = parse_commits(json);
        assert_eq!(
            commits,
            [
                Commit { sha: "957b0f2c57ca36cf7780d8b36da7af75d476aa32".into(), date: "2026-02-16".into(), title: "Follow up to ee3a1e8".into() },
                Commit { sha: RECOMMENDED.to_owned(), date: "2026-11-07".into(), title: "Minor Update".into() },
            ]
        );
    }

    #[test]
    fn repository_parse() {
        let fork = Repository::GitHub { owner: "someone".into(), name: "RO-fr.trans".into() };
        for text in ["https://github.com/someone/RO-fr.trans.git", "https://github.com/someone/RO-fr.trans", " http://github.com/someone/RO-fr.trans/ "] {
            assert_eq!(Repository::parse(text), Ok(fork.clone()), "{text}");
        }
        assert_eq!(fork.git_url(), "https://github.com/someone/RO-fr.trans.git");
        assert_eq!(Repository::parse(&fork.git_url()), Ok(fork.clone()));
        assert!(Repository::default().is_default() && !fork.is_default());
        for bad in ["", "someone/RO-fr.trans", "github.com/a/b", "https://gitlab.com/a/b.git", "https://github.com/a", "https://github.com/a/b c.git", "https://github.com/../b.git", "https://github.com/a/b/tree/main"] {
            assert!(Repository::parse(bad).is_err(), "{bad}");
        }
        // recommended is llchrisll's commit: refused for another repository, before any network call.
        assert!(commit_for(&fork, &Version::Pinned(RECOMMENDED.to_owned())).unwrap_err().contains("recommended"));
    }

    #[test]
    fn folder_source() {
        let dir = TempDir::new();
        dir.write("client/data/clientinfo.xml", "server");
        dir.write("client/plugins/disabled.txt", "");
        dir.write("repo/Translation/Renewal/data/a.txt", "a1");
        dir.write("repo/Translation/Compatibility/2025-12-17/SystemEN/spopup.lub", "s");
        dir.write("repo/Translation/Compatibility/2023-08-02/data/msgstringtable.csv", "shipped");
        dir.write("repo/Tools/msgstringtable/msgstringtable.txt", "MSI_DO_YOU_AGREE,\"RODECOMP TEST!\"\r\n");
        dir.write("repo/.git/HEAD", "ref");
        let client = Client::new(dir.path().join("client"));
        let folder = dir.path().join("repo");
        let repository = Repository::parse(&folder.display().to_string()).unwrap();
        assert_eq!(repository, Repository::Folder(folder.clone()));
        assert!(Repository::parse(&dir.path().join("missing").display().to_string()).is_err());
        let first = commit_for(&repository, &Version::Latest).unwrap();
        assert_eq!(first.len(), 40);
        let mut out = Vec::new();
        apply_zip(&client, &folder, &repository, &first, &Version::Latest, None, &Processes::new(), &mut |_| {}, &mut out).unwrap();
        assert_eq!(fs::read_to_string(dir.path().join("client/data/a.txt")).unwrap(), "a1");
        let installed = Installed::read(&client.plugins).unwrap().unwrap();
        assert_eq!(installed.repository, repository);
        assert!(!dir.path().join("client/HEAD").exists() && !dir.path().join("client/.git").exists());
        // The edited source replaces the shipped csv, encoded as encode.py does.
        assert_eq!(fs::read_to_string(dir.path().join("client/data/msgstringtable.csv")).unwrap(), "TVNJX0RPX1lPVV9BR1JFRQ==,Uk9ERUNPTVAgVEVTVCE=\n");
        // Editing a file changes the fingerprint, so an update re-reads the folder.
        dir.write("repo/Translation/Renewal/data/a.txt", "a22");
        assert_ne!(commit_for(&repository, &Version::Latest).unwrap(), first);
    }

    #[test]
    fn message_table_encoding() {
        // Expected lines from ROenglishRE's Tools/msgstringtable/encode.py on the same rows (it stops at a blank line,
        // which is skipped here).
        let text = "A,\"x, \"\"y\"\"\"\r\n\r\nB,é\nC,\"two\nlines\"\nD,1,extra\n";
        assert_eq!(
            encode_message_table(text).unwrap(),
            "QQ==,eCwgInki\nQg==,w6k=\nQw==,dHdvCmxpbmVz\nRA==,MQ==\n"
        );
        assert!(encode_message_table("A,ok\nlonely\n").unwrap_err().contains("line 2"));
    }

    #[test]
    fn manifest_round_trip() {
        let installed = Installed {
            repository: Repository::GitHub { owner: "someone".into(), name: "fork".into() },
            commit: "0684eddba47f87f6c77a14c25416e86a35d30461".into(),
            version: Version::Pinned(RECOMMENDED.to_owned()),
            rules: RULES,
            compatibility: "2025-12-17".into(),
            installed: utc_now(),
            files: BTreeMap::from([("data/texture/\u{FFFD}\u{FFFD}/a \"b\".bmp".to_owned(), record(5, "ff"))]),
            backups: BTreeSet::from(["tipoftheday.txt".to_owned()]),
        };
        let text = installed.to_toml();
        assert!(text.contains("repository = \"https://github.com/someone/fork.git\""), "{text}");
        assert_eq!(Installed::parse(&text).unwrap(), installed);
        // `owner/name`, as the first version with repositories wrote it, still reads.
        assert_eq!(Installed::parse(&text.replace("https://github.com/someone/fork.git", "someone/fork")).unwrap(), installed);
        assert_eq!(installed.short_commit(), "0684edd");
        assert!(is_date(installed.date()), "{}", installed.installed);

        // A manifest written as translation.toml (which the plugin list read as a broken plugin) is moved.
        let dir = TempDir::new();
        dir.write(&format!("plugins/{OLD_MANIFEST_FILE}"), &installed.to_toml());
        let plugins = dir.path().join("plugins");
        assert_eq!(Installed::read(&plugins).unwrap(), Some(installed));
        assert!(plugins.join(MANIFEST_FILE).is_file() && !plugins.join(OLD_MANIFEST_FILE).exists());
    }

    /// A repository zip like GitHub's: a `ROenglishRE-<sha>/` folder, UTF-8 names.
    fn write_zip(path: &Path, files: &[(&str, &str)]) {
        let mut writer = zip::ZipWriter::new(fs::File::create(path).unwrap());
        let options = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
        writer.add_directory("ROenglishRE-abc/", options).unwrap();
        for (name, text) in files {
            writer.start_file(format!("ROenglishRE-abc/{name}"), options).unwrap();
            writer.write_all(text.as_bytes()).unwrap();
        }
        writer.finish().unwrap();
    }

    #[test]
    fn install_update_remove_from_zips() {
        let dir = TempDir::new();
        dir.write("client/tipOfTheDay.txt", "mine");
        dir.write("client/data/clientinfo.xml", "server");
        dir.write("client/plugins/disabled.txt", "");
        let client = Client::new(dir.path().join("client"));
        let processes = Processes::new();
        let first = dir.path().join("first.zip");
        write_zip(
            &first,
            &[
                ("Translation/Renewal/tipoftheday.txt", "tips"),
                ("Translation/Renewal/data/clientinfo.xml", "theirs"),
                ("Translation/Renewal/data/a.txt", "a1"),
                ("Translation/Renewal/data/old.txt", "old"),
                ("Translation/Compatibility/2025-12-17/SystemEN/spopup.lub", "s"),
            ],
        );
        let mut out = Vec::new();
        let repository = Repository::default();
        // A repository in another layout is refused before anything is written.
        let other = dir.path().join("other.zip");
        write_zip(&other, &[("README.md", "not a translation"), ("data/a.txt", "x")]);
        let refused = apply_zip(&client, &other, &repository, "c0", &Version::Latest, None, &processes, &mut |_| {}, &mut out);
        assert!(refused.unwrap_err().message.contains("Translation/Renewal/"));
        assert!(!dir.path().join("client/data/a.txt").exists() && Installed::read(&client.plugins).unwrap().is_none());
        apply_zip(&client, &first, &repository, "c1", &Version::Latest, None, &processes, &mut |_| {}, &mut out).unwrap();
        let read = |path: &str| fs::read_to_string(dir.path().join("client").join(path)).unwrap();
        assert_eq!(read("tipOfTheDay.txt"), "tips");
        assert_eq!(read("data/clientinfo.xml"), "server", "never copied");
        assert_eq!(read("SystemEN/spopup.lub"), "s");
        assert_eq!(read("plugins/translation-backup/tipoftheday.txt"), "mine");
        let installed = Installed::read(&client.plugins).unwrap().unwrap();
        assert_eq!((installed.commit.as_str(), installed.compatibility.as_str(), installed.files.len()), ("c1", "2025-12-17", 4));
        assert!(out.iter().any(|line| line.contains("4 files written (4 new, 0 changed), 0 unchanged, 0 removed")), "{out:#?}");

        let second = dir.path().join("second.zip");
        write_zip(
            &second,
            &[
                ("Translation/Renewal/tipoftheday.txt", "tips"),
                ("Translation/Renewal/data/a.txt", "a2"),
                ("Translation/Renewal/data/new.txt", "n"),
                ("Translation/Compatibility/2025-12-17/SystemEN/spopup.lub", "s"),
            ],
        );
        out.clear();
        apply_zip(&client, &second, &repository, "c2", &Version::Latest, Some(&installed), &processes, &mut |_| {}, &mut out).unwrap();
        assert_eq!(read("data/a.txt"), "a2");
        assert!(!dir.path().join("client/data/old.txt").exists());
        assert!(out.iter().any(|line| line.contains("2 files written (1 new, 1 changed), 2 unchanged, 1 removed")), "{out:#?}");
        let leftovers: Vec<_> = fs::read_dir(dir.path().join("client/data")).unwrap().flatten().filter(|e| e.file_name().to_string_lossy().ends_with("ro-plugins-new")).collect();
        assert!(leftovers.is_empty());

        out.clear();
        assert_eq!(remove(&client, &processes, &mut out), Ok(EXIT_OK));
        assert_eq!(read("tipOfTheDay.txt"), "mine", "restored");
        assert_eq!(read("data/clientinfo.xml"), "server");
        assert!(!dir.path().join("client/SystemEN").exists(), "emptied folders go");
        assert!(!dir.path().join("client/data/a.txt").exists());
        assert!(!client.plugins.join(MANIFEST_FILE).exists() && !client.plugins.join(BACKUP_DIR).exists());
    }
}
