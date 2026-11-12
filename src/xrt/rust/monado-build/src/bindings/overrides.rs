// Copyright 2026, UltraDev.
// SPDX-License-Identifier: BSL-1.0

use bindgen::Builder;

const BITFIELD_ENUM: &[&str] = &["xrt_space_relation_flags", "xrt_blend_mode"];
const NO_DEFAULT: &[&str] = &["xrt_quat", "xrt_pose"];

pub trait ApplyMonadoOverrides {
    fn apply_monado_overrides(self) -> Self;
}

impl ApplyMonadoOverrides for Builder {
    fn apply_monado_overrides(self) -> Self {
        let mut builder = self;
        for bitfield_enum in BITFIELD_ENUM {
            builder = builder.bitfield_enum(bitfield_enum);
        }
        for no_default in NO_DEFAULT {
            builder = builder.no_default(*no_default);
        }
        builder
    }
}
