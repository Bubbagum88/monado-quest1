// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

use std::cell::OnceCell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

/// Remembers where clang found Monado's generated config headers.
#[derive(Debug, Default, Clone)]
pub struct ConfigDir(Rc<OnceCell<PathBuf>>);
impl ConfigDir {
    /// Needed by monado-build to generate Rust cfg's for Monado's CMake flags
    pub fn finish(&self) {
        let config_dir = self.0.get().expect("wrapper.h includes xrt_config_build.h");
        println!("cargo::metadata=config_dir={}", config_dir.display());
    }
}

impl bindgen::callbacks::ParseCallbacks for ConfigDir {
    fn include_file(&self, filename: &str) {
        let path = Path::new(filename);
        if path.file_name().is_some_and(|n| n == "xrt_config_build.h") {
            let _ = self.0.set(path.parent().unwrap().to_owned());
        }
    }
}
