use std::{env, path::PathBuf, process::Command};

fn main() {
    println!("cargo:rerun-if-changed=desktop/settings.cpp");
    println!("cargo:rerun-if-changed=desktop/permissions.h");
    let mut cpp = cc::Build::new();
    for module in ["Qt6Widgets", "Qt6DBus"] {
        let qt = pkg_config::probe_library(module)
            .unwrap_or_else(|e| panic!("Install the {module} development package: {e}"));
        cpp.includes(qt.include_paths);
    }

    let out_dir = PathBuf::from(env::var_os("OUT_DIR").expect("Cargo sets OUT_DIR"));
    let moc = pkg_config::get_variable("Qt6Core", "libexecdir")
        .map(|dir| PathBuf::from(dir).join("moc"))
        .unwrap_or_else(|_| PathBuf::from("moc6"));
    let status = Command::new(&moc)
        .args(["desktop/settings.cpp", "-o"])
        .arg(out_dir.join("settings.moc"))
        .status()
        .unwrap_or_else(|e| panic!("Could not run {}: {e}", moc.display()));
    assert!(status.success(), "Qt moc failed");

    let version = format!("\"{}\"", env!("CARGO_PKG_VERSION"));
    cpp.cpp(true)
        .define("INPUTETCH_VERSION", version.as_str())
        .std("c++17")
        .flag_if_supported("-fPIC")
        .include(out_dir)
        .file("desktop/settings.cpp")
        .compile("inputetch_qt");
    // The static bridge references Qt. Emit the native libraries after it as well.
    for module in ["Qt6Widgets", "Qt6DBus"] {
        pkg_config::probe_library(module).expect("Qt libraries already discovered");
    }
}
