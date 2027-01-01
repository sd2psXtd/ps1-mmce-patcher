use serde_json::Value;
use std::sync::LazyLock;

static DATA: LazyLock<Value> = LazyLock::new(|| {
    serde_json::from_slice(include_bytes!("../../companion/compatibility.json")).unwrap()
});

pub fn notes(serial: &str) -> (&'static str, bool) {
    let code = serial.replace('-', "");
    DATA["notes"]
        .as_array()
        .unwrap()
        .iter()
        .find(|row| row[2].as_array().unwrap().iter().any(|id| id == &code))
        .map_or(("", true), |row| {
            (row[0].as_str().unwrap(), row[1].as_bool().unwrap())
        })
}

fn listed(key: &str, serial: &str) -> bool {
    let code = serial.replace('-', "");
    DATA[key].as_array().unwrap().iter().any(|id| id == &code)
}

/// Whether a game that needs more than `PEXE` has an image without it.
pub fn missing(serial: &str, has: impl Fn(&str) -> bool) -> bool {
    listed("bpe", serial) && !has("UEXE") || outdated(serial, has)
}

/// As `missing`, but only where "Bring older images up to date" of this app adds what is missing.
pub fn outdated(serial: &str, has: impl Fn(&str) -> bool) -> bool {
    listed("exec", serial) && !["UEXE", "EEXE", "REXE"].into_iter().any(has)
}
