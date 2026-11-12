// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

use std::ffi::OsStr;
use std::fs;
use std::path::PathBuf;

/// Emits all cmake flags from Monado's *_build.h files as Rust cfg's
///
/// # Panics
/// - Calling crate does not depend on monado-sys
/// - A required directory is not readable
pub fn emit_cfgs() {
    let dir = std::env::var_os("DEP_MONADO_CONFIG_DIR")
        .expect("monado_build::emit_cfgs() needs a dependency on monado-sys");
    let headers = fs::read_dir(&dir)
        .unwrap_or_else(|e| panic!("could not list {}: {e}", PathBuf::from(&dir).display()))
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| {
            p.file_prefix()
                .and_then(OsStr::to_str)
                .is_some_and(|s| s.starts_with("xrt_config_"))
                && p.extension().is_some_and(|s| s == "h")
        });

    for header in headers {
        println!("cargo::rerun-if-changed={}", header.display());
        let text = fs::read_to_string(&header)
            .unwrap_or_else(|e| panic!("could not read {}: {e}", header.display()));
        for line in text.lines().map(str::trim) {
            if let Some(name) = line.strip_prefix("#define ").map(str::trim) {
                println!("cargo::rustc-check-cfg=cfg({name})");
                println!("cargo::rustc-cfg={name}");
            } else if let Some(name) = line.strip_circumfix("/* #undef ", " */").map(str::trim) {
                println!("cargo::rustc-check-cfg=cfg({name})");
            }
        }
    }
}
