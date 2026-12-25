//! The player's own key bindings, read from PengVIn's `config.toml`, for the keys that turn the
//! character on the wardrobe page. Mods are not told the active profile, so it is worked out the
//! way PengVIn does: `--profile` on the process that started the title, else the launcher's last pick.

use std::fs;
use std::path::{Path, PathBuf};

use toml::{Table, Value};

/// `--profile NAME` (or `-p NAME`) / `--config PATH` as given to a process of PengVIn.
#[derive(Debug, Default, PartialEq)]
struct Flags {
    profile: Option<String>,
    config: Option<String>,
}

fn flags(cmdline: &[u8]) -> Flags {
    // Every argument ends in a NUL. After `--` come the title's own arguments.
    let args: Vec<String> = cmdline
        .strip_suffix(&[0])
        .unwrap_or(cmdline)
        .split(|&b| b == 0)
        .take_while(|&a| a != b"--")
        .map(|a| String::from_utf8_lossy(a).into_owned())
        .collect();
    let value = |name: &str| {
        args.iter().enumerate().find_map(|(i, arg)| {
            let rest = arg.strip_prefix(name)?;
            match rest.strip_prefix('=') {
                Some(v) => Some(v.to_owned()),
                None if rest.is_empty() => args.get(i + 1).cloned(),
                None => None,
            }
        })
    };
    // The short form is `-p NAME`, `-pNAME` or `-p=NAME`.
    let short = args.iter().enumerate().find_map(|(i, arg)| {
        let rest = arg.strip_prefix("-p")?;
        let name = rest.strip_prefix('=').unwrap_or(rest);
        if rest.is_empty() {
            args.get(i + 1).cloned()
        } else {
            Some(name.to_owned())
        }
    });
    Flags {
        profile: value("--profile").or(short),
        config: value("--config"),
    }
}

/// The file name of the program in a command line.
fn program(cmdline: &[u8]) -> &[u8] {
    let path = cmdline.split(|&b| b == 0).next().unwrap_or_default();
    path.rsplit(|&b| b == b'/').next().unwrap_or_default()
}

/// The nearest of this process and its parents that names a profile or a config file. Only PengVIn's
/// own processes count: `-p` means something else to `cargo run`, `systemd-run` and others. They are
/// told by name, as the title runs in its own user namespace and may not read a parent's `exe`.
fn running_flags() -> Flags {
    let mut own = None;
    let mut pid = std::process::id();
    for _ in 0..4 {
        let dir = PathBuf::from(format!("/proc/{pid}"));
        let Ok(cmdline) = fs::read(dir.join("cmdline")) else {
            break;
        };
        let name = program(&cmdline);
        if own.get_or_insert_with(|| name.to_vec()) == name {
            let found = flags(&cmdline);
            if found != Flags::default() {
                return found;
            }
        }
        // "pid (name) state ppid ...": the name may hold spaces and brackets.
        let parent = fs::read_to_string(dir.join("stat")).ok().and_then(|s| {
            s.rsplit_once(')')?
                .1
                .split_whitespace()
                .nth(1)?
                .parse()
                .ok()
        });
        match parent {
            Some(p) if p > 1 => pid = p,
            _ => break,
        }
    }
    Flags::default()
}

/// The value of `[input] key` for `profile`, which falls back to the top of the file.
fn input<'a>(config: &'a Table, profile: Option<&str>, key: &str) -> Option<&'a Value> {
    let at = |t: &'a Table| t.get("input")?.as_table()?.get(key);
    profile
        .and_then(|name| at(config.get("profile")?.as_table()?.get(name)?.as_table()?))
        .or_else(|| at(config))
}

enum Binds {
    BuiltIn,
    File(String),
    Lines(String),
}

fn binds(config: &Table, profile: Option<&str>) -> Binds {
    // Only used while the title plays with keyboard and mouse.
    if input(config, profile, "keyboard_mouse").and_then(Value::as_bool) == Some(false) {
        return Binds::BuiltIn;
    }
    match input(config, profile, "key_binds") {
        Some(Value::String(s)) if s != "built-in" => Binds::File(s.clone()),
        Some(Value::Table(t)) => Binds::Lines(
            t.get("keys")
                .and_then(Value::as_str)
                .map(lines)
                .unwrap_or_default(),
        ),
        _ => Binds::BuiltIn,
    }
}

/// `"Q=MOVE_LEFT;D=MOVE_RIGHT"` as the `ACTION = Key` lines of a bindings file.
fn lines(spec: &str) -> String {
    let mut text = String::new();
    for (key, actions) in spec.split(';').filter_map(|e| e.split_once('=')) {
        for action in actions.split(',').map(str::trim).filter(|a| !a.is_empty()) {
            text.push_str(&format!("{action} = {}\n", key.trim()));
        }
    }
    text
}

fn expand(path: &str, home: &Path) -> PathBuf {
    match Path::new(path).strip_prefix("~") {
        Ok(rest) => home.join(rest),
        Err(_) => PathBuf::from(path),
    }
}

/// The bindings in use as `ACTION = Key` lines; empty for PengVIn's built-in keys, or when they
/// cannot be read.
pub fn active() -> String {
    let home = PathBuf::from(std::env::var_os("HOME").unwrap_or_default());
    let dir = std::env::var_os("XDG_CONFIG_HOME")
        .filter(|v| !v.is_empty())
        .map_or_else(|| home.join(".config"), PathBuf::from)
        .join("PengVIn");
    let run = running_flags();
    let own_config = run.config.is_some();
    let file = run
        .config
        .map_or_else(|| dir.join("config.toml"), |p| expand(&p, &home));
    let profile = match run.profile {
        Some(name) => Some(name),
        None if own_config => None,
        None => fs::read_to_string(dir.join("gui.json"))
            .ok()
            .and_then(|s| serde_json::from_str::<serde_json::Value>(&s).ok())
            .and_then(|v| v.get("profile")?.as_str().map(str::to_owned)),
    }
    .filter(|name| name != "default" && !name.is_empty());
    let Some(config) = fs::read_to_string(file)
        .ok()
        .and_then(|s| s.parse::<Table>().ok())
    else {
        return String::new();
    };
    match binds(&config, profile.as_deref()) {
        Binds::BuiltIn => String::new(),
        Binds::File(path) => fs::read_to_string(expand(&path, &home)).unwrap_or_default(),
        Binds::Lines(text) => text,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn said(config: &str, profile: Option<&str>) -> String {
        match binds(&config.parse().expect("toml"), profile) {
            Binds::BuiltIn => "built-in".to_owned(),
            Binds::File(p) => format!("file {p}"),
            Binds::Lines(t) => t,
        }
    }

    #[test]
    fn reads_every_form_of_key_binds() {
        assert_eq!(said("", None), "built-in");
        assert_eq!(said("[input]\nkey_binds = \"built-in\"", None), "built-in");
        assert_eq!(said("[input]\nkey_binds = '/a b/k.txt'", None), "file /a b/k.txt");
        assert_eq!(said("input.key_binds = \"/k.txt\"", None), "file /k.txt");
        let want = "MOVE_LEFT = Q\nINPUT_JUMP = Q\nMOVE_RIGHT = D\n";
        let spec = "\"Q=MOVE_LEFT,INPUT_JUMP;D=MOVE_RIGHT\"";
        assert_eq!(said(&format!("[input]\nkey_binds = {{ keys = {spec} }}"), None), want);
        assert_eq!(said(&format!("[input.key_binds]\nkeys = {spec}"), None), want);
    }

    #[test]
    fn a_profile_goes_before_the_top_of_the_file() {
        let config = "[input]\nkeyboard_mouse = false\nkey_binds = \"/top.txt\"\n\
                      [profile.a.input]\nkeyboard_mouse = true\n\
                      [profile.b.input]\nkeyboard_mouse = true\nkey_binds = \"/b.txt\"";
        assert_eq!(said(config, None), "built-in");
        assert_eq!(said(config, Some("a")), "file /top.txt");
        assert_eq!(said(config, Some("b")), "file /b.txt");
        assert_eq!(said(config, Some("gone")), "built-in");
    }

    #[test]
    fn finds_the_flags_of_a_run() {
        let f = flags(b"pengvin\0run\0--profile=visuals\0");
        assert_eq!((f.profile.as_deref(), f.config), (Some("visuals"), None));
        let f = flags(b"pengvin\0run\0--config\0/c.toml\0--profile\0x\0");
        assert_eq!((f.profile.as_deref(), f.config.as_deref()), (Some("x"), Some("/c.toml")));
        assert_eq!(flags(b"pengvin\0--profiles\0a\0"), Flags::default());
        for short in [&b"pengvin\0run\0-p\0x\0"[..], b"pengvin\0run\0-px\0", b"pengvin\0run\0-p=x\0"] {
            assert_eq!(flags(short).profile.as_deref(), Some("x"));
        }
        assert_eq!(flags(b"pengvin\0run\0--precompile\0off\0"), Flags::default());
    }

    #[test]
    fn leaves_the_titles_own_arguments_alone() {
        for title in [&b"-preset"[..], b"-p\0foo", b"--profile\0foo", b"--config=/c.toml"] {
            let own = [b"pengvin\0title\0--channel-fd\09\0--\0", title, b"\0"].concat();
            assert_eq!(flags(&own), Flags::default());
            let run = [b"pengvin\0run\0-p\0x\0--\0", title, b"\0"].concat();
            assert_eq!(flags(&run), Flags { profile: Some("x".to_owned()), config: None });
        }
    }

    #[test]
    fn tells_a_program_by_its_file_name() {
        assert_eq!(program(b"/opt/versions/1/pengvin\0title\0"), b"pengvin");
        assert_eq!(program(b"pengvin\0run\0-p\0/a/b\0"), b"pengvin");
        assert_eq!(program(b"/usr/bin/cargo\0run\0-p\0pengvin\0"), b"cargo");
        assert_eq!(program(b""), b"");
    }

    #[test]
    fn a_flag_without_a_value_is_no_flag() {
        for cut in [&b"pengvin\0run\0-p\0"[..], b"pengvin\0run\0--profile\0", b"pengvin\0run\0-p\0--\0x\0", b""] {
            assert_eq!(flags(cut), Flags::default());
        }
        // An empty value is one: PengVIn takes it as given.
        for empty in [&b"pengvin\0run\0-p\0\0"[..], b"pengvin\0run\0-p=\0"] {
            assert_eq!(flags(empty).profile.as_deref(), Some(""));
        }
    }
}
