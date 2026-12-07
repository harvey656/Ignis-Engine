// Links against the C++ `ignis` static library built by CMake.
// Set IGNIS_LIB_DIR to the CMake build dir containing libignis.a (default: ../../../build).
use std::{env, path::PathBuf};

fn main() {
    if env::var_os("CARGO_FEATURE_PLUGIN").is_some() { return; } // plugin mode links nothing
    println!("cargo:rerun-if-env-changed=IGNIS_LIB_DIR");
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest.join("../../..");
    let build = env::var("IGNIS_LIB_DIR").map(PathBuf::from).unwrap_or_else(|_| root.join("build"));
    println!("cargo:rustc-link-search=native={}", build.display());
    // Static libs: order matters (dependents first).
    for l in ["ignis", "ignis_render", "ignis_core"] {
        println!("cargo:rustc-link-lib=static={l}");
    }
    println!("cargo:rustc-link-lib=dylib=stdc++");
}
