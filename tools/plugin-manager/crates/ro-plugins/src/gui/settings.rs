//! Generic plugin settings: reads and writes a plugin's `<Name>.ini` from the schema its plugin.json declares, so the
//! manager renders an editor for any plugin with settings and has no per-plugin knowledge. The plugin reads the same
//! ini at run time.

use std::path::Path;

use ro_plugins_core::manifest::{FieldKind, Settings};

fn normalize(name: &str) -> String {
    name.chars().map(|c| if c == '/' { '\\' } else { c.to_ascii_lowercase() }).collect()
}

/// One field's live editor state, carrying its schema so rendering needs only this.
pub struct FieldState {
    pub group: String,
    pub label: String,
    pub kind: FieldKind,
    pub id: String,
    pub default: String,
    /// For OptionalText/Toggle, whether the key is written at all. Text is always written.
    pub enabled: bool,
    pub value: String,
    /// For List: the column headers and the `(key, value)` rows the user edits.
    pub key_label: String,
    pub value_label: String,
    pub rows: Vec<(String, String)>,
}

/// Editor for one plugin's ini: a flat field list (each tagged with its group) plus any keys the file held that the
/// schema does not know about, preserved so a save never drops a hand-written entry.
pub struct Editor {
    section: String,
    pub fields: Vec<FieldState>,
    extra: Vec<(String, String)>,
}

impl Editor {
    /// Build the editor from the schema, prefilling values from the ini if it exists.
    pub fn load(settings: &Settings, path: &Path) -> Self {
        let mapped = read_section(path, &settings.section);
        let find = |id: &str| mapped.iter().find(|(k, _)| normalize(k) == normalize(id)).map(|(_, v)| v.clone());

        // Keys claimed by non-list fields; a List field takes every remaining key in the section.
        let claimed: Vec<String> = settings
            .groups
            .iter()
            .flat_map(|g| &g.fields)
            .filter(|f| f.kind != FieldKind::List)
            .map(|f| normalize(&f.id))
            .collect();
        let list_rows: Vec<(String, String)> =
            mapped.iter().filter(|(k, _)| !claimed.contains(&normalize(k))).cloned().collect();
        let has_list = settings.groups.iter().flat_map(|g| &g.fields).any(|f| f.kind == FieldKind::List);

        let mut fields = Vec::new();
        for group in &settings.groups {
            for field in &group.fields {
                let found = find(&field.id);
                let (enabled, value) = match field.kind {
                    FieldKind::Text => (true, found.unwrap_or_else(|| field.default.clone())),
                    FieldKind::Toggle => (found.map(|v| is_truthy(&v)).unwrap_or(false), String::new()),
                    FieldKind::List => (false, String::new()),
                    FieldKind::OptionalText => match found {
                        Some(value) => (true, value),
                        None => (false, field.default.clone()),
                    },
                };
                fields.push(FieldState {
                    group: group.name.clone(),
                    label: field.label.clone(),
                    kind: field.kind,
                    id: field.id.clone(),
                    default: field.default.clone(),
                    enabled,
                    value,
                    key_label: field.key_label.clone(),
                    value_label: field.value_label.clone(),
                    rows: if field.kind == FieldKind::List { list_rows.clone() } else { Vec::new() },
                });
            }
        }

        // Keys not shown in any field are preserved verbatim — unless a List field already owns the leftovers.
        let known: Vec<String> = claimed;
        let extra = if has_list {
            Vec::new()
        } else {
            mapped.into_iter().filter(|(k, _)| !known.contains(&normalize(k))).collect()
        };

        Self { section: settings.section.clone(), fields, extra }
    }

    /// Whether the current fields differ from what is on disk.
    pub fn differs_from(&self, path: &Path) -> bool {
        self.serialize() != std::fs::read_to_string(path).unwrap_or_default()
    }

    /// The full ini text for the current state.
    pub fn serialize(&self) -> String {
        let mut out = format!("; {0} settings — managed by ro-plugins.\n\n[{0}]\n", self.section);
        for field in &self.fields {
            match field.kind {
                FieldKind::Toggle if field.enabled => out.push_str(&format!("{} = 1\n", field.id)),
                FieldKind::Toggle => {}
                FieldKind::List => {
                    for (key, value) in &field.rows {
                        if !key.trim().is_empty() {
                            out.push_str(&format!("{} = {}\n", key.trim(), value.trim()));
                        }
                    }
                }
                _ if field.enabled && !field.value.trim().is_empty() => {
                    out.push_str(&format!("{} = {}\n", field.id, field.value.trim()));
                }
                _ => {}
            }
        }
        for (key, value) in &self.extra {
            out.push_str(&format!("{key} = {value}\n"));
        }
        out
    }
}

fn is_truthy(value: &str) -> bool {
    !matches!(value.trim(), "" | "0" | "false" | "no" | "off")
}

/// Read `key = value` pairs from the named section of an ini file (missing file or section yields nothing).
fn read_section(path: &Path, section: &str) -> Vec<(String, String)> {
    let Ok(text) = std::fs::read_to_string(path) else { return Vec::new() };
    let mut pairs = Vec::new();
    let mut in_section = false;
    for line in text.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with(';') || trimmed.starts_with('#') {
            continue;
        }
        if let Some(header) = trimmed.strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
            in_section = header.trim().eq_ignore_ascii_case(section);
            continue;
        }
        if in_section {
            if let Some((key, value)) = trimmed.split_once('=') {
                let (key, value) = (key.trim(), value.trim());
                if !key.is_empty() && !value.is_empty() {
                    pairs.push((key.to_owned(), value.to_owned()));
                }
            }
        }
    }
    pairs
}
