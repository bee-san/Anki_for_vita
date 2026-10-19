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
    let mut b = cc::Build::new();
    b.file("csrc/sqlite_vfs.c").include(&include).warnings(true);
    b.compile("afv_sqlite_vfs");
}
