# ro-plugins

The plugin manager for a rodecomp game folder: turn plugins on and off, change their settings, set up the game,
and install an English translation. One program, with a window and a command line.

```sh
cargo run --release -p ro-plugins                  # open the window
cargo run --release -p ro-plugins -- list          # use the command line
cargo test
```

The program is built to `target/release/ro-plugins.exe`.

## Getting started

1. Open the manager and pick your game's `.exe` with the game button at the top left.
2. If it says **Plugins off**, click it and choose **Turn on plugins**. This keeps a copy of your original game
   (`<Name>.original.exe`), so you can go back at any time from the gear menu.
3. Pick a plugin on the left, switch it on, and adjust its settings on the right.
4. Click **Run**. Changes apply the next time the game starts.

The essential plugins (marked with a star) are turned on for you: they let the game connect to a private server.

## Plugin statuses

| Status | Meaning |
| --- | --- |
| Active | Loaded the last time the game ran. |
| Ready | Will load the next time the game starts. |
| Off | Turned off. |
| Blocked | A plugin it needs is missing, off, or the wrong version. |
| Failed to start / Failed to load | It failed the last time the game ran. |
| Can't load | Its files are missing or invalid. |

## Translation

Click **EN** in the top bar to install a fan translation, by default llchrisll's
[ROenglishRE](https://github.com/llchrisll/ROenglishRE) (about 70 MB). Close the game first.

- **Update** replaces only what changed. **Remove** deletes the translation and puts back any of your files it
  replaced. Your server settings (`clientinfo.xml`, `DATA.INI`) are never touched.
- Under **Advanced** you can use another source laid out like ROenglishRE:
  - a GitHub repository, as `https://github.com/owner/name.git`, at any version;
  - a folder on your PC (e.g. `D:\ROenglishRE`), handy to test your own edits. Edit the files, then click
    **Update**. Game messages come from `Tools/msgstringtable/msgstringtable.txt`.

## Backing up and sharing your setup

In the settings menu, **Export settings…** saves which plugins are on and the settings you changed to a small text
file. **Import settings…** applies such a file: it shows what will change first, and leaves plugins and settings the
file doesn't mention as they are. Plugins not installed here and settings that no longer exist are skipped.

## Command line

```
ro-plugins list | info NAME | enable NAME | disable NAME
           install [NAME...] | uninstall NAME | set NAME KEY VALUE | reset NAME KEY | export FILE | import FILE
           setup | update | restore
           translation install|update|remove|status|versions [--repo URL_OR_FOLDER] [--version recommended|latest|SHA]
           [--exe FILE | --client DIR] [--build DIR] [--force]
```

- `--exe` points at the game, `--client` at its folder (default `C:/Games/Ragnarok`).
- `--build` is where new plugins come from (default: the `build/` folder of this repository).
- `set` takes a TOML value: `true`, `3`, `0.5`, `'"text"'`, `'["a.grf", "b.grf"]'`. `reset` restores the default.
- `setup` turns plugins on for a game, `update` installs a newer build, `restore` puts the original game back.
- Exit codes: `0` ok, `1` refused or failed, `2` bad usage, `3` the game is running.

Nothing changes while the game is running from that folder. If the folder needs administrator rights, the manager
asks for them once.

## Code layout

| Path | What |
| --- | --- |
| `crates/ro-plugins-core/` | Everything except the UI: plugin files, settings, dependency checks, game setup, translation. |
| `crates/ro-plugins/` | The program: `cli.rs` (command line) and `gui/` (window, egui). |
