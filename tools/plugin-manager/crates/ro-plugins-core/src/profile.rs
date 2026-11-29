//! A settings file to back up and share a setup: which installed plugins are on, and every setting changed from its
//! default. Importing merges it into the installed plugins: plugins and settings the file does not mention stay as
//! they are.
//!
//! ```toml
//! # RO Plugins settings
//! [plugins.LiveResolution]
//! enabled = true
//! DragResize = true
//! DragShape = "Corners"
//! ```

use std::fs;
use std::path::Path;

use toml_edit::{DocumentMut, Item, Table};

use crate::manifest::{self, is_disabled};
use crate::ops::{Client, EXIT_OK, Outcome, Refused};
use crate::settings::{Kind, Value};
use crate::status::Processes;

/// The key of a plugin's on/off state; a setting with this key could not be told apart, so it is refused.
const ENABLED: &str = "enabled";

/// The settings file for the installed plugins of `client`.
pub fn export(client: &Client) -> String {
    let (found, _) = client.manifests();
    let disabled = manifest::read_disabled(&client.plugins);
    let mut document = DocumentMut::new();
    document.decor_mut().set_prefix(
        "# RO Plugins settings: which plugins are on and the settings changed from their defaults.\n\
         # Import it in RO Plugins (settings menu > Import settings) or with `ro-plugins import <file>`.\n\n",
    );
    let mut plugins = Table::new();
    plugins.set_implicit(true);
    for (name, manifest) in &found {
        let mut table = Table::new();
        table.insert(ENABLED, toml_edit::value(!is_disabled(&disabled, name)));
        for setting in &manifest.settings {
            if setting.key != ENABLED && setting.value.is_some() && setting.current() != &setting.default {
                table.insert(&setting.key, Item::Value(setting.current().to_toml()));
            }
        }
        plugins.insert(name, Item::Table(table));
    }
    document.insert("plugins", Item::Table(plugins));
    document.to_string()
}

/// One setting the import changes.
#[derive(Debug, Clone, PartialEq)]
pub struct Change {
    pub plugin: String,
    pub key: String,
    /// The setting's label, for the preview.
    pub label: String,
    pub from: Value,
    pub to: Value,
    /// A path that does not exist on this PC (relative paths are inside the game folder): kept, but worth a look.
    pub missing_path: bool,
}

/// What importing a settings file does here.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct ImportPlan {
    pub turn_on: Vec<String>,
    pub turn_off: Vec<String>,
    pub changes: Vec<Change>,
    /// What is left out, with why: plugins not installed here, settings that no longer exist or are invalid.
    pub skipped: Vec<String>,
}

impl ImportPlan {
    pub fn is_empty(&self) -> bool {
        self.turn_on.is_empty() && self.turn_off.is_empty() && self.changes.is_empty()
    }
}

/// Reads a settings file and compares it with the installed plugins of `client`.
pub fn plan_import(client: &Client, text: &str) -> Result<ImportPlan, String> {
    let document: DocumentMut = text.parse().map_err(|error: toml_edit::TomlError| format!("not a settings file: {}", error.message()))?;
    let plugins = document
        .get("plugins")
        .and_then(Item::as_table_like)
        .ok_or("not a settings file: it has no [plugins] section")?;
    let (found, _) = client.manifests();
    let disabled = manifest::read_disabled(&client.plugins);
    let mut plan = ImportPlan::default();
    for (name, item) in plugins.iter() {
        let Some(name) = manifest::canonical(&found, name).map(str::to_owned) else {
            plan.skipped.push(format!("{name}: not installed here"));
            continue;
        };
        let Some(table) = item.as_table_like() else {
            plan.skipped.push(format!("{name}: not a table"));
            continue;
        };
        let manifest = &found[&name];
        for (key, value) in table.iter() {
            if key == ENABLED {
                match value.as_bool() {
                    Some(true) if is_disabled(&disabled, &name) => plan.turn_on.push(name.clone()),
                    Some(false) if !is_disabled(&disabled, &name) => plan.turn_off.push(name.clone()),
                    Some(_) => {}
                    None => plan.skipped.push(format!("{name}: enabled must be true or false")),
                }
                continue;
            }
            let Some(setting) = manifest.setting(key) else {
                plan.skipped.push(format!("{name} {key}: no longer a setting"));
                continue;
            };
            match setting.kind.check(value) {
                Ok(to) if &to != setting.current() => {
                    let missing_path = matches!(setting.kind, Kind::Path(_))
                        && to.as_str().is_some_and(|path| !path.is_empty() && !client.dir.join(path).exists());
                    plan.changes.push(Change {
                        plugin: name.clone(),
                        key: setting.key.clone(),
                        label: setting.label.clone(),
                        from: setting.current().clone(),
                        to,
                        missing_path,
                    });
                }
                Ok(_) => {}
                Err(why) => plan.skipped.push(format!("{name} {}: {why}", setting.key)),
            }
        }
    }
    Ok(plan)
}

/// Applies `plan` (from [`plan_import`]): on/off first, then each setting. Refused while the game runs.
pub fn apply_import(client: &Client, plan: &ImportPlan, processes: &Processes, out: &mut Vec<String>) -> Outcome {
    client.refuse_while_running(processes, "import settings")?;
    if !plan.turn_on.is_empty() || !plan.turn_off.is_empty() {
        let mut disabled = manifest::read_disabled(&client.plugins);
        disabled.retain(|name| !plan.turn_on.iter().any(|on| on.eq_ignore_ascii_case(name)));
        disabled.extend(plan.turn_off.iter().cloned());
        manifest::write_disabled(&client.plugins, &disabled)
            .map_err(|error| Refused::new(format!("writing {}: {error}", client.plugins.join(manifest::DISABLED_FILE).display())))?;
        for name in &plan.turn_on {
            out.push(format!("{name} turned on"));
        }
        for name in &plan.turn_off {
            out.push(format!("{name} turned off"));
        }
    }
    let (found, _) = client.manifests();
    for change in &plan.changes {
        let manifest = found.get(&change.plugin).ok_or_else(|| Refused::new(format!("{}: not installed", change.plugin)))?;
        manifest.write_value(&change.key, Some(&Item::Value(change.to.to_toml()))).map_err(Refused::new)?;
        out.push(format!("{} {} = {}", change.plugin, change.key, change.to));
    }
    if plan.is_empty() {
        out.push("nothing to change: this game already has these settings".to_owned());
    } else {
        out.push("takes effect at the next game start".to_owned());
    }
    Ok(EXIT_OK)
}

/// Writes the settings file of `client` to `path`.
pub fn export_to(client: &Client, path: &Path) -> Result<(), Refused> {
    fs::write(path, export(client)).map_err(|error| Refused::new(format!("writing {}: {error}", path.display())))
}

/// Reads and plans the settings file at `path`.
pub fn plan_import_from(client: &Client, path: &Path) -> Result<ImportPlan, Refused> {
    let text = fs::read_to_string(path).map_err(|error| Refused::new(format!("reading {}: {error}", path.display())))?;
    plan_import(client, &text).map_err(|why| Refused::new(format!("{}: {why}", path.display())))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::TempDir;

    const ZOOM: &str = "name = \"Zoom\"\ncategory = \"Camera\"\nversion = \"1.0.0\"\n\n\
        [settings.Max]\ntype = \"int\"\ndefault = 10\nmin = 1\nmax = 100\n\n\
        [settings.Mode]\ntype = \"enum\"\nvalues = [\"A\", \"B\"]\ndefault = \"A\"\n";
    const FPS: &str = "name = \"Fps\"\ncategory = \"System\"\nversion = \"1.0.0\"\n\n\
        [settings.Limit]\ntype = \"int\"\ndefault = 60\n";

    fn client(dir: &TempDir) -> Client {
        dir.write("game/plugins/Zoom.toml", ZOOM);
        dir.write("game/plugins/Fps.toml", FPS);
        Client::new(dir.path().join("game"))
    }

    #[test]
    fn export_then_import_restores_on_off_and_changed_settings() {
        let dir = TempDir::new();
        let game = client(&dir);
        let processes = Processes::new();
        let mut out = Vec::new();
        game.set_value("Zoom", "Max", Some(&Item::Value(50.into())), &processes, &mut out).unwrap();
        game.disable("Fps", &processes, &mut out).unwrap();
        let exported = export(&game);
        assert!(exported.contains("[plugins.Zoom]") && exported.contains("Max = 50") && !exported.contains("Mode"), "{exported}");

        // Another game: same plugins, defaults, everything on, plus a value the file does not mention.
        let dir2 = TempDir::new();
        let other = client(&dir2);
        other.set_value("Fps", "Limit", Some(&Item::Value(144.into())), &processes, &mut out).unwrap();
        let plan = plan_import(&other, &exported).unwrap();
        assert_eq!(plan.turn_off, vec!["Fps".to_owned()]);
        assert!(plan.turn_on.is_empty());
        assert_eq!(plan.changes.len(), 1);
        assert_eq!((plan.changes[0].plugin.as_str(), plan.changes[0].key.as_str(), &plan.changes[0].to), ("Zoom", "Max", &Value::Int(50)));
        apply_import(&other, &plan, &processes, &mut out).unwrap();

        let (found, _) = other.manifests();
        assert_eq!(found["Zoom"].setting("Max").unwrap().current(), &Value::Int(50));
        assert_eq!(found["Fps"].setting("Limit").unwrap().current(), &Value::Int(144), "a setting not in the file is kept");
        assert!(is_disabled(&manifest::read_disabled(&other.plugins), "Fps"));
        assert!(plan_import(&other, &exported).unwrap().is_empty(), "importing again changes nothing");
    }

    #[test]
    fn import_skips_what_does_not_fit_here() {
        let dir = TempDir::new();
        let game = client(&dir);
        let text = "[plugins.Zoom]\nMax = 1000\nGone = 1\nMode = \"B\"\n[plugins.Missing]\nenabled = true\n[plugins.Fps]\nenabled = \"yes\"\n";
        let plan = plan_import(&game, text).unwrap();
        assert_eq!(plan.changes.iter().map(|c| c.key.as_str()).collect::<Vec<_>>(), ["Mode"]);
        let skipped = plan.skipped.join("\n");
        for expected in ["Zoom Max", "Zoom Gone: no longer a setting", "Missing: not installed here", "Fps: enabled must be true or false"] {
            assert!(skipped.contains(expected), "{expected} in:\n{skipped}");
        }
        assert!(plan_import(&game, "just text").is_err());
        assert!(plan_import(&game, "[other]\n").unwrap_err().contains("[plugins]"));
    }
}
