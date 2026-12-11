// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

use std::fs;
use std::path::{Path, PathBuf};

const HEADERS: &[(&str, &str)] = &[
    ("include/xrt", "*.h"),
    ("auxiliary/util", "*.h"),
    ("auxiliary/math", "*.h"),
    ("auxiliary/os", "*.h"),
    ("auxiliary/tracking", "*.h"),
];
const SKIP_HEADERS: &[&str] = &[
    // fatal error: 'glad/gl.h' file not found
    "include/xrt/xrt_gfx_win32.h",
    // error: unknown type name 'DWORD'
    "auxiliary/util/u_windows.h",
    // fatal error: 'openxr/XR_MNDX_ball_on_a_stick_controller.h' file not found
    "include/xrt/xrt_openxr_includes.h",
    // fatal error: 'vit/vit_interface.h' file not found
    "auxiliary/tracking/t_vit_loader.h",
];

pub fn umbrella_header(src_xrt: &Path, manifest: &Path, out: &Path) -> PathBuf {
    let mut headers = Vec::new();
    for (dir, name) in HEADERS {
        let pattern = src_xrt.join(dir).join(name);
        println!("cargo::rerun-if-changed={}", src_xrt.join(dir).display());
        for header in glob::glob(pattern.to_str().unwrap())
            .unwrap()
            .map(Result::unwrap)
        {
            let rel = header.strip_prefix(src_xrt).unwrap();
            if !SKIP_HEADERS.iter().any(|s| rel == Path::new(s)) {
                headers.push(header);
            }
        }
    }
    headers.sort();

    let mut text = String::from("#include \"xrt/xrt_config_build.h\"\n");
    for header in &headers {
        text += &format!("#include \"{}\"\n", header.display());
    }
    text += &format!("#include \"{}\"\n", manifest.join("wrapper.h").display());
    let path = out.join("monado-rust.h");
    fs::write(&path, text).unwrap();
    path
}
