// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

/// Structs that get serde (de)serializers when the feature is used
const SERDE_TYPES: &[&str] = &["xrt_vec3", "xrt_quat", "xrt_pose"];

#[derive(Debug)]
pub struct SerdeDerives;

impl bindgen::callbacks::ParseCallbacks for SerdeDerives {
    fn add_derives(&self, info: &bindgen::callbacks::DeriveInfo<'_>) -> Vec<String> {
        if SERDE_TYPES.contains(&info.name) {
            vec!["serde::Serialize".into(), "serde::Deserialize".into()]
        } else {
            vec![]
        }
    }
}
