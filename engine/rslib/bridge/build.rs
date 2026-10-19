// Builds the SQLite VFS (csrc/sqlite_vfs.c) for the Vita, or on the host with the `vfs` feature.
// sqlite3.h comes from libsqlite3-sys's bundled copy (its `links = "sqlite3"` gives
// DEP_SQLITE3_INCLUDE), so the VFS is compiled against the SQLite it is linked with.
use std::env;

fn main() {
    println!("cargo:rerun-if-changed=csrc/sqlite_vfs.c");
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    let vfs = target_os == "vita" || env::var_os("CARGO_FEATURE_VFS").is_some();
    if !vfs {
        return;
    }
    let include = env::var("DEP_SQLITE3_INCLUDE").expect("libsqlite3-sys bundled include dir");
    // AGENTS.md: C99, no warnings (-Wall -Wextra, as errors here)
    let mut b = cc::Build::new();
    b.file("csrc/sqlite_vfs.c")
        .include(&include)
        .std("c99")
        .warnings(true)
        .extra_warnings(true)
        .warnings_into_errors(true);
    // host tests under ASan and UBSan (engine/rslib/build.sh host-asan): AFV_SANITIZE names them
    println!("cargo:rerun-if-env-changed=AFV_SANITIZE");
    if let Ok(s) = env::var("AFV_SANITIZE") {
        if !s.is_empty() && target_os != "vita" {
            b.flag(format!("-fsanitize={s}"))
                .flag("-fno-omit-frame-pointer")
                .flag("-fno-sanitize-recover=all");
        }
    }
    b.compile("afv_sqlite_vfs");
}
