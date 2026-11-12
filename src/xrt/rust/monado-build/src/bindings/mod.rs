// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

mod config_dir;
mod overrides;
mod serde;
mod umbrella_header;

use crate::bindings::overrides::ApplyMonadoOverrides;
use config_dir::ConfigDir;
use std::path::{Path, PathBuf};
use std::{env, fs};

fn args_file() -> PathBuf {
    env::var_os("MONADO_BINDGEN_ARGS").map_or_else(
        || {
            panic!(
                "MONADO_BINDGEN_ARGS is not set, a CMake build must be run before Cargo can be used"
            )
        },
        PathBuf::from,
    )
}

fn read_args(path: &Path) -> Vec<String> {
    let text = fs::read_to_string(path)
        .unwrap_or_else(|e| panic!("could not read MONADO_BINDGEN_ARGS={}: {e}", path.display()));
    text.lines()
        .map(str::trim)
        .filter(|l| !l.is_empty())
        .map(String::from)
        .collect()
}

#[allow(clippy::missing_panics_doc)]
pub fn generate_bindings() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let args_file = args_file();
    let mut args: Vec<String> = read_args(&args_file);
    args.push(format!("-I{}", manifest.display()));

    let src_xrt = manifest.ancestors().nth(2).unwrap().canonicalize().unwrap();

    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    let static_fns = out.join("static_fns.c");

    let header = umbrella_header::umbrella_header(&src_xrt, &manifest, &out);

    let config_dir = ConfigDir::default();
    let found_config_dir = config_dir.clone();

    let mut builder = bindgen::Builder::default();
    if env::var_os("CARGO_FEATURE_SERDE").is_some() {
        builder = builder.parse_callbacks(Box::new(serde::SerdeDerives));
    }

    builder = builder
        .header(header.to_str().unwrap())
        .clang_args(&args)
        // Monado headers
        .allowlist_file(format!("{}/.*", regex::escape(src_xrt.to_str().unwrap())))
        .parse_callbacks(Box::new(bindgen::CargoCallbacks::new()))
        .parse_callbacks(Box::new(config_dir))
        // Configure bindgen
        .derive_default(true)
        .derive_debug(true)
        .layout_tests(true)
        .wrap_static_fns(true)
        .wrap_static_fns_path(&static_fns)
        .default_enum_style(bindgen::EnumVariation::NewType {
            is_bitfield: false,
            is_global: false,
        })
        // third-party headers we use
        .allowlist_function("cJSON_(Parse|Delete)")
        // Apply overrides for types such as bitfield enums
        .apply_monado_overrides();

    let bindings = builder.generate().expect("bindgen failed");
    bindings
        .write_to_file(out.join("bindings.rs"))
        .expect("could not write bindings");

    found_config_dir.finish();

    let mut shims = cc::Build::new();
    shims.file(&static_fns).warnings(false);
    for arg in &args {
        shims.flag(arg);
    }
    shims.compile("monado_sys_static_fns");

    println!("cargo:rerun-if-changed=wrapper.h");
    println!("cargo:rerun-if-env-changed=MONADO_BINDGEN_ARGS");
    println!("cargo:rerun-if-changed={}", args_file.display());
}
